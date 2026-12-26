#include "text/glyphs.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <utility>

#include <dlfcn.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_COLOR_H
#include FT_MODULE_H
#include FT_MULTIPLE_MASTERS_H
#include FT_OUTLINE_H
#include <hb-ot.h>
#include <hb-raster.h>
#include <malloc.h>
#include <sys/mman.h>

namespace minnow::text {

namespace {

// FreeType needs up to 1 MiB for a font with so many glyphs. Color fonts keep
// their last picture, which can be large.
constexpr FT_Long many_glyphs = 20'000;
constexpr std::size_t most_faces = 3;

constexpr int largest_bitmap = 4096; // each side of the pictures in a font

// Whether a glyph of so many pixels makes sense. The widest letters take about 10
// times their size, more comes from broken fonts and would only waste memory.
bool fits(const Font &font, float width, float height) {
    constexpr float most_area = 4 << 20;
    const float most = largest_glyph(font);
    return width <= most && height <= most && width * height <= most_area;
}

// The same for where it is. Drawing leaves out glyphs whose place is far from what is
// visible.
bool is_near(const Font &font, const Glyph &glyph) {
    const float most = largest_glyph(font);
    return std::abs(static_cast<float>(glyph.left)) <= most &&
           std::abs(static_cast<float>(glyph.top)) <= most &&
           static_cast<float>(glyph.left + glyph.image.width) <= most &&
           static_cast<float>(glyph.image.height - glyph.top) <= most;
}

std::size_t cost(const Glyph &glyph) {
    // The entry in the map and its share of the table.
    constexpr std::size_t entry = sizeof(Glyph) + 48;
    return entry + static_cast<std::size_t>(glyph.image.stride) *
                       static_cast<std::size_t>(glyph.image.height);
}

// Pixels with one byte for each channel.
struct Pixels {
    const std::uint8_t *data;
    int width, height, stride;
    int channels;
};

// Shrinks by averaging all the pixels that a new pixel covers, which keeps
// large emoji smooth at text size. Enlarges with straight steps in between.
void resize(const Pixels &from, std::uint8_t *to, int width, int height) {
    struct Part {
        int first, count;
    };
    const auto weights = [](int before, int after, std::vector<Part> &parts,
                            std::vector<float> &factors) {
        const float ratio = static_cast<float>(before) / static_cast<float>(after);
        const float reach = std::max(ratio, 1.0F);
        for (int i = 0; i < after; ++i) {
            const float center = (static_cast<float>(i) + 0.5F) * ratio;
            const float low = center - reach / 2, high = center + reach / 2;
            const int first = std::clamp(static_cast<int>(std::floor(low)), 0, before - 1);
            const int last = std::clamp(static_cast<int>(std::ceil(high)), first + 1, before);
            float sum = 0;
            const auto start = factors.size();
            for (int j = first; j < last; ++j) {
                const float overlap = std::min(high, static_cast<float>(j + 1)) -
                                      std::max(low, static_cast<float>(j));
                factors.push_back(std::max(overlap, 0.0F));
                sum += factors.back();
            }
            for (auto k = start; k < factors.size(); ++k)
                factors[k] = sum > 0 ? factors[k] / sum : 1.0F / static_cast<float>(last - first);
            parts.push_back({first, last - first});
        }
    };
    std::vector<Part> columns, rows;
    std::vector<float> column_factors, row_factors;
    weights(from.width, width, columns, column_factors);
    weights(from.height, height, rows, row_factors);

    const auto channels = static_cast<std::size_t>(from.channels);
    const auto row_size = static_cast<std::size_t>(width) * channels;
    std::vector<float> row(row_size);
    std::size_t row_factor = 0;
    for (int y = 0; y < height; ++y) {
        std::ranges::fill(row, 0.0F);
        const auto [first_row, row_count] = rows[static_cast<std::size_t>(y)];
        for (int j = 0; j < row_count; ++j) {
            const float vertical = row_factors[row_factor++];
            const auto *source =
                from.data + static_cast<std::ptrdiff_t>(first_row + j) * from.stride;
            std::size_t column_factor = 0;
            for (std::size_t x = 0; x < columns.size(); ++x)
                for (int i = 0; i < columns[x].count; ++i) {
                    const float factor = vertical * column_factors[column_factor++];
                    const auto *pixel =
                        source + static_cast<std::size_t>(columns[x].first + i) * channels;
                    for (std::size_t c = 0; c < channels; ++c)
                        row[x * channels + c] += factor * static_cast<float>(pixel[c]);
                }
        }
        for (std::size_t i = 0; i < row_size; ++i)
            *to++ = static_cast<std::uint8_t>(std::clamp(row[i] + 0.5F, 0.0F, 255.0F));
    }
}

void allocate(Glyph &glyph, int width, int height, bool colored) {
    const int stride = width * (colored ? 4 : 1);
    glyph.pixels = std::make_unique_for_overwrite<std::uint8_t[]>(static_cast<std::size_t>(stride) *
                                                                  static_cast<std::size_t>(height));
    glyph.image = {glyph.pixels.get(), width, height, stride, colored, 0};
}

// Copies what FreeType drew. `scale` is not 1 for fonts made of pictures.
bool take_bitmap(FT_GlyphSlot slot, const Font &font, float scale, Glyph &glyph) {
    const auto &bitmap = slot->bitmap;
    const int width = static_cast<int>(bitmap.width), height = static_cast<int>(bitmap.rows);
    if (width <= 0 || height <= 0 || width > largest_bitmap || height > largest_bitmap)
        return false;
    const bool colored = bitmap.pixel_mode == FT_PIXEL_MODE_BGRA;
    const auto row = [&](int y) {
        return bitmap.buffer + static_cast<std::ptrdiff_t>(y) * bitmap.pitch;
    };

    std::vector<std::uint8_t> gray;
    Pixels source{row(0), width, height, bitmap.pitch, colored ? 4 : 1};
    if (bitmap.pixel_mode == FT_PIXEL_MODE_MONO) {
        gray.reserve(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x)
                gray.push_back(((row(y)[x / 8] >> (7 - x % 8)) & 1) != 0 ? 255 : 0);
        source.data = gray.data();
        source.stride = width;
    } else if (!colored && bitmap.pixel_mode != FT_PIXEL_MODE_GRAY) {
        return false;
    }

    const auto scaled = [&](int length) {
        return std::max(1, static_cast<int>(std::lround(static_cast<float>(length) * scale)));
    };
    const int new_width = scaled(width), new_height = scaled(height);
    if (!fits(font, static_cast<float>(new_width), static_cast<float>(new_height)))
        return false;
    allocate(glyph, new_width, new_height, colored);
    if (new_width == width && new_height == height) {
        for (int y = 0; y < height; ++y)
            std::memcpy(glyph.pixels.get() + static_cast<std::ptrdiff_t>(y) * glyph.image.stride,
                        source.data + static_cast<std::ptrdiff_t>(y) * source.stride,
                        static_cast<std::size_t>(glyph.image.stride));
    } else {
        resize(source, glyph.pixels.get(), new_width, new_height);
    }
    glyph.left = static_cast<int>(std::lround(static_cast<float>(slot->bitmap_left) * scale));
    glyph.top = static_cast<int>(std::lround(static_cast<float>(slot->bitmap_top) * scale));
    return true;
}

} // namespace

// Draws the newest kind of color fonts (COLR version 1) with a part of HarfBuzz
// that is loaded only for them.
struct GlyphCache::ColorPainter {
#define MINNOW_RASTER(name) decltype(&hb_raster_##name) name = nullptr
    MINNOW_RASTER(paint_create_or_fail);
    MINNOW_RASTER(paint_destroy);
    MINNOW_RASTER(paint_set_scale_factor);
    MINNOW_RASTER(paint_set_glyph_extents);
    MINNOW_RASTER(paint_set_foreground);
    MINNOW_RASTER(paint_glyph_or_fail);
    MINNOW_RASTER(paint_render);
    MINNOW_RASTER(image_get_buffer);
    MINNOW_RASTER(image_get_extents);
    MINNOW_RASTER(image_get_format);
    MINNOW_RASTER(image_destroy);
#undef MINNOW_RASTER
    void *library = nullptr;
    bool complete = false;

    ColorPainter() {
        library = dlopen("libharfbuzz-raster.so.0", RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr)
            return;
        complete = true;
        const auto find = [&](auto &function, const char *name) {
            function =
                reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(library, name));
            complete = complete && function != nullptr;
        };
#define MINNOW_RASTER(name) find(name, "hb_raster_" #name)
        MINNOW_RASTER(paint_create_or_fail);
        MINNOW_RASTER(paint_destroy);
        MINNOW_RASTER(paint_set_scale_factor);
        MINNOW_RASTER(paint_set_glyph_extents);
        MINNOW_RASTER(paint_set_foreground);
        MINNOW_RASTER(paint_glyph_or_fail);
        MINNOW_RASTER(paint_render);
        MINNOW_RASTER(image_get_buffer);
        MINNOW_RASTER(image_get_extents);
        MINNOW_RASTER(image_get_format);
        MINNOW_RASTER(image_destroy);
#undef MINNOW_RASTER
    }
    ~ColorPainter() {
        if (library != nullptr)
            dlclose(library);
    }
    ColorPainter(const ColorPainter &) = delete;
    ColorPainter &operator=(const ColorPainter &) = delete;
};

// FreeType allocates and frees a lot. In the ordinary heap that would leave holes
// between things that stay, so it has its own memory, which goes away with it.
struct GlyphCache::FreeType {
    FreeType() {
        memory.user = this;
        memory.alloc = [](FT_Memory self, long size) {
            return static_cast<FreeType *>(self->user)->allocate(static_cast<std::size_t>(size));
        };
        memory.free = [](FT_Memory self, void *block) {
            static_cast<FreeType *>(self->user)->release(block);
        };
        memory.realloc = [](FT_Memory self, long old_size, long size, void *block) {
            void *const other = self->alloc(self, size);
            if (other != nullptr && block != nullptr) {
                std::memcpy(other, block, static_cast<std::size_t>(std::min(old_size, size)));
                self->free(self, block);
            }
            return other;
        };
        if (FT_New_Library(&memory, &library) == 0)
            FT_Add_Default_Modules(library);
    }
    ~FreeType() {
        if (library != nullptr)
            FT_Done_Library(library);
        while (chunks != nullptr)
            munmap(std::exchange(chunks, chunks->next), chunk_size);
    }
    FreeType(const FreeType &) = delete;
    FreeType &operator=(const FreeType &) = delete;

    // The size of a block is stored before it. Small blocks are cut from chunks
    // and reused by size, large ones come from the kernel.
    static constexpr std::size_t header = 8, largest_small = 2048, chunk_size = 32768;
    struct Free {
        Free *next;
    };

    static void *map(std::size_t size) noexcept {
        void *data =
            mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        return data == MAP_FAILED ? nullptr : data;
    }

    void *allocate(std::size_t wanted) noexcept {
        const auto size = (wanted + header + 7) & ~std::size_t{7};
        std::byte *block = nullptr;
        if (size > largest_small) {
            block = static_cast<std::byte *>(map(size));
        } else if (auto *&list = unused[size / 8]; list != nullptr) {
            block = reinterpret_cast<std::byte *>(std::exchange(list, list->next));
        } else {
            if (static_cast<std::size_t>(end - next) < size) {
                auto *const chunk = static_cast<Free *>(map(chunk_size));
                if (chunk == nullptr)
                    return nullptr;
                chunk->next = std::exchange(chunks, chunk);
                next = reinterpret_cast<std::byte *>(chunk) + sizeof(Free);
                end = reinterpret_cast<std::byte *>(chunk) + chunk_size;
            }
            block = std::exchange(next, next + size);
        }
        if (block == nullptr)
            return nullptr;
        std::memcpy(block, &size, sizeof size);
        return block + header;
    }

    void release(void *data) noexcept {
        auto *const block = static_cast<std::byte *>(data) - header;
        std::size_t size = 0;
        std::memcpy(&size, block, sizeof size);
        if (size > largest_small) {
            munmap(block, size);
            return;
        }
        auto *const free = reinterpret_cast<Free *>(block);
        free->next = std::exchange(unused[size / 8], free);
    }

    std::array<Free *, largest_small / 8 + 1> unused{};
    Free *chunks = nullptr;
    std::byte *next = nullptr, *end = nullptr;
    FT_MemoryRec_ memory{};
    FT_Library library = nullptr;
};

GlyphCache::GlyphCache() = default;
GlyphCache::~GlyphCache() {
    release();
}

std::size_t GlyphCache::Hash::operator()(const Key &key) const noexcept {
    auto value =
        (std::uint64_t{key.font} << 32 | key.glyph) + std::uint64_t{key.color} * 0x9e3779b9;
    value = (value ^ (value >> 31)) * 0x9e3779b97f4a7c15;
    return static_cast<std::size_t>(value ^ (value >> 29));
}

const Glyph *GlyphCache::find(const std::shared_ptr<const Font> &font, std::uint32_t glyph,
                              unsigned quarter, paint::Color color) {
    const auto &file = *font->file();
    const bool colored = file.source().colored;
    Key key{font->id(), glyph << 2 | (colored ? 0 : quarter), 0};
    if (file.tinted())
        key.color = static_cast<std::uint32_t>(color.red << 16 | color.green << 8 | color.blue);
    auto [place, added] = glyphs_.try_emplace(key);
    if (added) {
        // A text from before the file changed. Its glyphs are gone.
        if (file.intact())
            place->second = draw(font, glyph, key.glyph & 3, color);
        if (!is_near(*font, place->second))
            place->second = {};
        place->second.image.id = ++last_id_;
        bytes_ += cost(place->second);
    }
    place->second.used = clock_;
    return &place->second;
}

FT_Face GlyphCache::open(const Font &font) {
    if (!freetype_)
        freetype_ = std::make_unique<FreeType>();
    if (freetype_->library == nullptr)
        return nullptr;
    auto place = std::ranges::find(faces_, font.file(), &Face::file);
    if (place == faces_.end()) {
        const auto data = font.file()->data();
        FT_Face face = nullptr;
        if (FT_New_Memory_Face(freetype_->library, reinterpret_cast<const FT_Byte *>(data.data()),
                               static_cast<FT_Long>(data.size()),
                               static_cast<FT_Long>(font.file()->source().index), &face) != 0)
            return nullptr;
        if (faces_.size() >= most_faces) {
            FT_Done_Face(faces_.front().face);
            faces_.erase(faces_.begin());
        }
        faces_.push_back({font.file(), face, 0});
        place = faces_.end() - 1;
    }
    auto *const face = place->face;
    if (!font.axes().empty() && place->axes_of != font.id()) {
        std::vector<FT_Fixed> axes;
        for (const float value : font.axes())
            axes.push_back(std::lround(value * 65536));
        FT_Set_Var_Design_Coordinates(face, static_cast<FT_UInt>(axes.size()), axes.data());
        place->axes_of = font.id();
    }
    return face;
}

Glyph GlyphCache::draw(const std::shared_ptr<const Font> &font, std::uint32_t glyph,
                       unsigned quarter, paint::Color color) {
    Glyph result;
    const auto &source = font->file()->source();
    if (source.colored && hb_ot_color_glyph_has_paint(font->file()->face(), glyph) != 0 &&
        draw_paint(*font, glyph, color, result))
        return result;

    auto *const face = open(*font);
    if (face == nullptr)
        return result;
    float scale = 1;
    FT_Int32 flags = FT_LOAD_TARGET_LIGHT;
    if (FT_IS_SCALABLE(face) && (!source.colored || !FT_HAS_FIXED_SIZES(face))) {
        const auto size = static_cast<FT_F26Dot6>(std::lround(font->size() * 64));
        if (FT_Set_Char_Size(face, size, size, 72, 72) != 0)
            return result;
        flags |= FT_LOAD_NO_BITMAP;
    } else {
        // The smallest pictures that are large enough, or else the largest ones.
        int best = 0;
        const auto pixels_per_em = [&](int i) {
            return static_cast<float>(face->available_sizes[i].y_ppem) / 64;
        };
        for (int i = 1; i < face->num_fixed_sizes; ++i) {
            const float size = pixels_per_em(i), chosen = pixels_per_em(best);
            if (chosen < font->size() ? size > chosen : size >= font->size() && size < chosen)
                best = i;
        }
        if (FT_Select_Size(face, best) != 0 || pixels_per_em(best) <= 0)
            return result;
        scale = font->size() / pixels_per_em(best);
        // Old fonts made of black and white pixels stay sharp only at their own size.
        if (!source.colored && scale > 0.8F && scale < 1.25F)
            scale = 1;
    }
    if (source.colored) {
        flags |= FT_LOAD_COLOR;
        FT_Palette_Set_Foreground_Color(face, {color.blue, color.green, color.red, 255});
    }
    if (FT_Load_Glyph(face, glyph, flags) != 0)
        return result;
    auto *const slot = face->glyph;
    if (slot->format == FT_GLYPH_FORMAT_OUTLINE) {
        if (source.embolden) {
            const auto strength = FT_MulFix(face->units_per_EM, face->size->metrics.y_scale) / 24;
            FT_Outline_Embolden(&slot->outline, strength);
        }
        if (font->slant() != 0) {
            const FT_Matrix lean{0x10000, std::lround(font->slant() * 65536), 0, 0x10000};
            FT_Outline_Transform(&slot->outline, &lean);
        }
        FT_Outline_Translate(&slot->outline, static_cast<FT_Pos>(quarter * 16), 0);
        FT_BBox box{};
        FT_Outline_Get_CBox(&slot->outline, &box);
        if (!fits(*font, static_cast<float>(box.xMax - box.xMin) / 64,
                  static_cast<float>(box.yMax - box.yMin) / 64) ||
            FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0)
            return result;
    }
    if (slot->format != FT_GLYPH_FORMAT_BITMAP || !take_bitmap(slot, *font, scale, result))
        return {};
    return result;
}

bool GlyphCache::draw_paint(const Font &font, std::uint32_t glyph, paint::Color color,
                            Glyph &result) {
    if (!color_painter_)
        color_painter_ = std::make_unique<ColorPainter>();
    const auto &raster = *color_painter_;
    hb_glyph_extents_t extents{};
    if (!raster.complete || hb_font_get_glyph_extents(font.shaper(), glyph, &extents) == 0 ||
        !fits(font, std::abs(static_cast<float>(extents.width)) * Font::unit,
              std::abs(static_cast<float>(extents.height)) * Font::unit))
        return false;
    const std::unique_ptr<hb_raster_paint_t, decltype(raster.paint_destroy)> paint(
        raster.paint_create_or_fail(), raster.paint_destroy);
    if (!paint)
        return false;
    raster.paint_set_scale_factor(paint.get(), 1 / Font::unit, 1 / Font::unit);
    raster.paint_set_foreground(paint.get(), HB_COLOR(color.blue, color.green, color.red, 255));
    if (raster.paint_set_glyph_extents(paint.get(), &extents) == 0 ||
        raster.paint_glyph_or_fail(paint.get(), font.shaper(), glyph) == 0)
        return false;
    const std::unique_ptr<hb_raster_image_t, decltype(raster.image_destroy)> image(
        raster.paint_render(paint.get()), raster.image_destroy);
    if (!image || raster.image_get_format(image.get()) != HB_RASTER_FORMAT_BGRA32)
        return false;
    hb_raster_extents_t area{};
    raster.image_get_extents(image.get(), &area);
    const auto *const pixels = raster.image_get_buffer(image.get());
    if (pixels == nullptr || area.width == 0 || area.height == 0 ||
        !fits(font, static_cast<float>(area.width), static_cast<float>(area.height)))
        return false;
    allocate(result, static_cast<int>(area.width), static_cast<int>(area.height), true);
    // HarfBuzz stores the lowest row first.
    for (unsigned y = 0; y < area.height; ++y)
        std::memcpy(result.pixels.get() + std::size_t{y} * area.width * 4,
                    pixels + std::size_t{area.height - 1 - y} * area.stride,
                    std::size_t{area.width} * 4);
    result.left = area.x_origin;
    result.top = area.y_origin + static_cast<int>(area.height);
    return true;
}

template <typename Condition> void GlyphCache::drop(Condition condition) noexcept {
    std::erase_if(glyphs_, [&](const auto &entry) {
        if (!condition(entry.second))
            return false;
        bytes_ -= cost(entry.second);
        return true;
    });
}

// Drops the older half by age until a quarter of the space is free, or nothing
// from before that time is left.
void GlyphCache::drop_oldest(std::uint32_t before) noexcept {
    auto oldest = before;
    for (const auto &[key, glyph] : glyphs_)
        oldest = std::min(oldest, glyph.used);
    while (bytes_ > most_bytes / 4 * 3 && oldest < before) {
        oldest += (before - oldest + 1) / 2;
        drop([&](const Glyph &glyph) { return glyph.used < oldest; });
    }
}

void GlyphCache::finish_drawing(std::uint64_t now) noexcept {
    if (const auto passed = now - period_began_; passed >= recent_ms) {
        recent_ = passed < 2 * recent_ms ? period_ : clock_;
        period_ = clock_;
        period_began_ = now;
    }
    if (bytes_ > most_recent_bytes) {
        drop_oldest(clock_);
        if (bytes_ > most_recent_bytes)
            drop([](const Glyph &) { return true; });
    } else if (bytes_ > most_bytes && only_recent_ != recent_) {
        drop_oldest(recent_);
        if (bytes_ > most_bytes)
            only_recent_ = recent_;
    }
    ++clock_;
    const auto dropped = std::erase_if(faces_, [](const Face &face) {
        if (face.face->num_glyphs < many_glyphs && !face.file->source().colored)
            return false;
        FT_Done_Face(face.face);
        return true;
    });
    if (dropped > 0)
        malloc_trim(0);
}

void GlyphCache::release() noexcept {
    for (const auto &face : faces_)
        FT_Done_Face(face.face);
    std::vector<Face>().swap(faces_);
    freetype_.reset();
    color_painter_.reset();
}

void GlyphCache::shrink() noexcept {
    drop([&](const Glyph &glyph) { return glyph.used < last_shrink_; });
    if (bytes_ > most_bytes)
        drop_oldest(clock_);
    last_shrink_ = clock_;
    release();
}

void GlyphCache::clear() noexcept {
    glyphs_.clear();
    glyphs_.rehash(0);
    bytes_ = 0;
    release();
}

} // namespace minnow::text
