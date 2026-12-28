#include "gpu/module/textures.hpp"

#include <algorithm>

namespace minnow::gpu {
namespace {

// Textures for many small pictures are this wide and high. Coverage has one byte
// for each pixel, colors have four.
constexpr int page_side = 512;
// Larger pictures get a texture of their own.
constexpr int small_side = 128;

} // namespace

Textures::Item Textures::glyph(const paint::GlyphImage &image) {
    return find({image.id, image.colored ? Kind::glyph : Kind::coverage},
                {image.data, image.width, image.height,
                 image.colored ? image.stride / 4 : image.stride, image.colored});
}

Textures::Item Textures::image(const paint::Image &image) {
    return find({image.id, Kind::image},
                {image.pixels, image.width, image.height, image.stride, true});
}

Textures::Item Textures::find(const Key &key, const Source &source) {
    if (key.id != 0) {
        const auto found = entries_.find(key);
        if (found != entries_.end()) {
            const Entry &entry = found->second;
            // Reading outside of the copy would show something else.
            if (entry.width == source.width && entry.height == source.height) {
                entry.page->used = now_;
                return {entry.page->texture.get(), entry.x, entry.y};
            }
            entries_.erase(found);
        }
    }
    Entry entry{nullptr, 0, 0, source.width, source.height};
    if (key.id != 0 && std::max(source.width, source.height) <= small_side) {
        for (const auto &page : pages_) {
            if (page->shared && page->colored == source.colored &&
                place(*page, source.width, source.height, entry)) {
                break;
            }
        }
        if (entry.page == nullptr) {
            place(add_page(page_side, page_side, source.colored, true), source.width, source.height,
                  entry);
        }
    } else {
        entry.page = &add_page(source.width, source.height, source.colored, false);
        entry.page->once = key.id == 0;
    }
    entry.page->used = now_;
    glBindTexture(GL_TEXTURE_2D, entry.page->texture.get());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, source.stride);
    glTexSubImage2D(GL_TEXTURE_2D, 0, entry.x, entry.y, source.width, source.height,
                    source.colored ? GL_RGBA : GL_RED, GL_UNSIGNED_BYTE, source.data);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    if (key.id != 0) {
        entries_.insert_or_assign(key, entry);
    }
    return {entry.page->texture.get(), entry.x, entry.y};
}

Textures::Page &Textures::add_page(int width, int height, bool colored, bool shared) {
    const std::size_t bytes =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * (colored ? 4 : 1);
    drop_until(bytes < limit_ ? limit_ - bytes : 0);
    auto page = std::make_unique<Page>(make_texture(), colored, shared);
    glTexStorage2D(GL_TEXTURE_2D, 1, colored ? GL_RGBA8 : GL_R8, width, height);
    if (colored) {
        // The bytes in memory are blue, green, red, alpha.
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
    }
    page->bytes = bytes;
    bytes_ += bytes;
    pages_.push_back(std::move(page));
    return *pages_.back();
}

// Puts pictures next to each other on shelves of about the same height.
bool Textures::place(Page &page, int width, int height, Entry &entry) {
    Shelf *best = nullptr;
    for (Shelf &shelf : page.shelves) {
        if (shelf.height >= height && shelf.height <= height + height / 4 + 2 &&
            shelf.used + width <= page_side && (best == nullptr || shelf.height < best->height)) {
            best = &shelf;
        }
    }
    if (best == nullptr) {
        if (page.bottom + height > page_side) {
            return false;
        }
        page.shelves.push_back({page.bottom, height, 0});
        page.bottom += height;
        best = &page.shelves.back();
    }
    entry.page = &page;
    entry.x = best->used;
    entry.y = best->y;
    best->used += width;
    return true;
}

void Textures::drop_until(std::size_t limit) noexcept {
    while (bytes_ > limit) {
        const auto oldest = std::ranges::min_element(
            pages_, {}, [](const std::unique_ptr<Page> &page) { return page->used; });
        if (oldest == pages_.end() || (*oldest)->used == now_) {
            return;
        }
        const Page *page = oldest->get();
        std::erase_if(entries_, [page](const auto &entry) { return entry.second.page == page; });
        bytes_ -= page->bytes;
        pages_.erase(oldest);
    }
}

void Textures::end_frame() noexcept {
    next_drawing();
    std::erase_if(pages_, [this](const std::unique_ptr<Page> &page) {
        bytes_ -= page->once ? page->bytes : 0;
        return page->once;
    });
    drop_until(limit_);
}

void Textures::clear() noexcept {
    entries_.clear();
    pages_.clear();
    bytes_ = 0;
}

} // namespace minnow::gpu
