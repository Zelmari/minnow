#include "paint/raster.hpp"

#include "paint/color.hpp"
#include "paint/damage.hpp"
#include "paint/gradient.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>

namespace minnow::paint {
namespace {

template <class T> T *at_least(std::vector<T> &room, std::size_t size) {
    if (room.size() < size) {
        room.resize(size);
    }
    return room.data();
}

template <class T> std::size_t bytes(const std::vector<T> &room) {
    return room.capacity() * sizeof(T);
}

template <class T> void release(std::vector<T> &room) noexcept {
    std::vector<T>().swap(room);
}

// Masks for lines, graphs and rings are made for this many pixels at a time.
constexpr int band_size = 1 << 14;

} // namespace

// Colors that differ from pixel to pixel.
class Raster::Source {
  public:
    // Called before the rows of an area with these sides are asked for.
    virtual void prepare(int /*left*/, int /*right*/) {}
    // The colors of a row, either in the given room or in the source itself.
    virtual const std::uint32_t *row(int x, int y, int width, std::uint32_t *room) = 0;

    bool plain_rows = false; // each row has a single color
    bool same_rows = false;  // all rows have the same colors
    bool opaque = false;

  protected:
    ~Source() = default;
};

class Raster::PixelSource final : public Source {
  public:
    PixelSource(const Pixels &pixels, int x, int y) : pixels_(pixels), x_(x), y_(y) {}
    const std::uint32_t *row(int x, int y, int /*width*/, std::uint32_t * /*room*/) override {
        return pixels_.data + static_cast<std::ptrdiff_t>(y - y_) * pixels_.stride + (x - x_);
    }

  private:
    Pixels pixels_;
    int x_, y_;
};

class Raster::GradientSource final : public Source {
  public:
    GradientSource(const Kernels &kernels, const Fill &fill, const Sides &sides,
                   std::vector<GradientPart> &parts)
        : kernels_(kernels), gradient_(gradient_of(fill, sides, parts)) {
        plain_rows = gradient_.kind == Gradient::Kind::linear && gradient_.scale_x == 0;
        same_rows = gradient_.kind == Gradient::Kind::linear && gradient_.scale_y == 0;
        opaque = std::ranges::all_of(fill.stops,
                                     [](const Stop &stop) { return stop.color.alpha == 255; });
    }

    const std::uint32_t *row(int x, int y, int width, std::uint32_t *room) override {
        kernels_.gradient(room, x, y, width, gradient_);
        return room;
    }

  private:
    const Kernels &kernels_;
    Gradient gradient_;
};

class Raster::ImageSource final : public Source {
  public:
    ImageSource(const Kernels &kernels, const Image &image, const Sides &sides, Scratch &scratch,
                std::vector<Footprint> &footprints)
        : kernels_(kernels), image_(image), sides_(sides), scratch_(scratch),
          footprints_(footprints),
          scale_x_(static_cast<float>(image.width) / (sides.x1 - sides.x0)),
          scale_y_(static_cast<float>(image.height) / (sides.y1 - sides.y0)) {}

    void prepare(int left, int right) override {
        left_ = left;
        at_least(footprints_, static_cast<std::size_t>(right - left));
        for (int x = left; x < right; x++) {
            footprints_[static_cast<std::size_t>(x - left)] =
                footprint(x, sides_.x0, scale_x_, image_.width);
        }
        const auto width =
            footprints_[static_cast<std::size_t>(right - left) - 1].last - footprints_[0].first + 1;
        at_least(scratch_.sums, static_cast<std::size_t>(width) * 4);
    }

    const std::uint32_t *row(int x, int y, int width, std::uint32_t *room) override {
        const Footprint *columns = footprints_.data() + (x - left_);
        const int first = columns[0].first, count = columns[width - 1].last - first + 1;
        float *sums = scratch_.sums.data();
        std::fill_n(sums, static_cast<std::ptrdiff_t>(count) * 4, 0.0F);
        const Footprint rows = footprint(y, sides_.y0, scale_y_, image_.height);
        for (int i = rows.first; i <= rows.last; i++) {
            const float weight = i == rows.first  ? rows.first_weight
                                 : i == rows.last ? rows.last_weight
                                                  : rows.weight;
            kernels_.add_pixels(
                sums, image_.pixels + static_cast<std::ptrdiff_t>(i) * image_.stride + first, count,
                weight);
        }
        kernels_.finish_pixels(room, sums, first, columns, width);
        return room;
    }

  private:
    static Footprint footprint(int pixel, float begin, float scale, int size) {
        const auto end = static_cast<float>(size);
        const float center = (static_cast<float>(pixel) + 0.5F - begin) * scale;
        const float half = std::max(1.0F, scale) / 2;
        const float low = std::max(0.0F, center - half), high = std::min(end, center + half);
        if (!(high - low > 1e-3F)) {
            const int nearest = static_cast<int>(std::clamp(center, 0.0F, end - 1));
            return {nearest, nearest, 1, 0, 0};
        }
        const int first = std::min(round_down(low), size - 1);
        const int last = std::clamp(round_up(high) - 1, first, size - 1);
        const float weight = 1 / (high - low);
        return {first, last, first == last ? 1 : (static_cast<float>(first + 1) - low) * weight,
                weight, (high - static_cast<float>(last)) * weight};
    }

    const Kernels &kernels_;
    const Image &image_;
    Sides sides_;
    Scratch &scratch_;
    std::vector<Footprint> &footprints_;
    float scale_x_, scale_y_;
    int left_ = 0;
};

void Raster::begin(const Pixels &target) {
    const Area all{0, 0, target.width, target.height};
    begin(target, {&all, 1});
}

void Raster::begin(const Pixels &target, std::span<const Area> damage) {
    if (state_.target.data != nullptr) {
        end();
    }
    damage_.clear();
    if (target.data == nullptr || target.width <= 0 || target.height <= 0 ||
        target.stride < target.width) {
        return;
    }
    set_damage(damage_, damage, target.width, target.height);
    if (damage_.empty()) {
        return;
    }
    const auto width = static_cast<std::size_t>(target.width) + spare;
    at_least(mask_, width);
    at_least(clip_mask_, width);
    at_least(scratch_.mask, width);
    state_.bounds = {0, 0, target.width, target.height};
    state_.target = target;
}

void Raster::end() {
    while (!states_.empty()) {
        pop();
    }
    state_ = {};
    if (layers_.size() > layers_used_) {
        layers_.resize(layers_used_);
    }
    layers_used_ = 0;
}

void Raster::shrink() noexcept {
    if (state_.target.data != nullptr) {
        return;
    }
    scratch_ = {};
    release(layers_);
    release(mask_);
    release(clip_mask_);
    release(colors_);
    release(band_);
    release(area_);
    release(footprints_);
    release(gradient_parts_);
}

std::size_t Raster::memory() const noexcept {
    std::size_t total = bytes(damage_) + bytes(states_) + bytes(clips_) + bytes(layers_) +
                        bytes(mask_) + bytes(clip_mask_) + bytes(colors_) + bytes(band_) +
                        bytes(area_) + bytes(footprints_) + bytes(gradient_parts_) +
                        bytes(scratch_.mask) + bytes(scratch_.sums) + bytes(scratch_.samples) +
                        bytes(scratch_.nearby) + bytes(scratch_.edges);
    for (const Layer &layer : layers_) {
        total += layer.size * sizeof(std::uint32_t);
    }
    return total;
}

void Raster::push_clip(const Rect &rect, const Corners &corners) {
    states_.push_back(state_);
    const Sides sides = sides_of(rect);
    state_.group = false;
    state_.bounds = intersection(state_.bounds, sides.pixels());
    if (is_empty(state_.bounds)) {
        return;
    }
    const RoundedBox box(sides, radii_of(sides, corners));
    // Whole pixels without corners are taken care of by the bounds.
    if (!box.covers(state_.bounds)) {
        clips_.push_back(box);
        state_.clips = clips_.size();
    }
}

void Raster::push_opacity(const Rect &bounds, float opacity) {
    states_.push_back(state_);
    state_.group = false;
    state_.bounds = intersection(state_.bounds, sides_of(bounds).pixels());
    const int level = to_level(opacity);
    if (level == 255 || is_empty(state_.bounds)) {
        return;
    }
    // Only as large as what will be seen of it.
    state_.bounds = visible();
    if (level == 0 || is_empty(state_.bounds)) {
        state_.bounds = {};
        return;
    }
    if (layers_open_ == layers_.size()) {
        layers_.emplace_back();
    }
    Layer &layer = layers_[layers_open_];
    const auto size = static_cast<std::size_t>(state_.bounds.width) *
                      static_cast<std::size_t>(state_.bounds.height);
    if (layer.size < size || layer.size / 4 > size) {
        layer.pixels.reset(new (std::nothrow) std::uint32_t[size]);
        layer.size = layer.pixels ? size : 0;
        if (!layer.pixels) {
            state_.bounds = {};
            return;
        }
    }
    layers_open_++;
    layers_used_ = std::max(layers_used_, layers_open_);
    state_.group = true;
    state_.level = level;
    state_.target = {layer.pixels.get(), state_.bounds.width, state_.bounds.height,
                     state_.bounds.width};
    state_.x = state_.bounds.x;
    state_.y = state_.bounds.y;
    state_.first_clip = state_.clips;
    each_part(state_.bounds, [&](const Area &part) {
        kernels_.fill(at(part.x, part.y), state_.target.stride, part.width, part.height, 0);
    });
}

Area Raster::visible() const {
    int left = state_.bounds.x + state_.bounds.width, top = state_.bounds.y + state_.bounds.height;
    int right = 0, bottom = 0;
    each_part(state_.bounds, [&](const Area &part) {
        left = std::min(left, part.x);
        top = std::min(top, part.y);
        right = std::max(right, part.x + part.width);
        bottom = std::max(bottom, part.y + part.height);
    });
    return {left, top, std::max(0, right - left), std::max(0, bottom - top)};
}

void Raster::pop() {
    if (states_.empty()) {
        return;
    }
    const State done = state_;
    state_ = states_.back();
    states_.pop_back();
    if (done.group) {
        const Sides sides = sides_of({static_cast<float>(done.x), static_cast<float>(done.y),
                                      static_cast<float>(done.target.width),
                                      static_cast<float>(done.target.height)});
        draw_pixels(done.target, RoundedBox(sides, {}), {.level = done.level});
        layers_open_--;
    }
    clips_.resize(state_.clips);
}

std::uint32_t *Raster::at(int x, int y) const {
    return state_.target.data + static_cast<std::ptrdiff_t>(y - state_.y) * state_.target.stride +
           (x - state_.x);
}

template <class Use> void Raster::each_part(const Area &area, const Use &use) const {
    const Area visible = intersection(area, state_.bounds);
    if (is_empty(visible)) {
        return;
    }
    for (const Area &damaged : damage_) {
        const Area part = intersection(visible, damaged);
        if (!is_empty(part)) {
            use(part);
        }
    }
}

bool Raster::is_clipped(const Area &area) const {
    for (std::size_t i = state_.first_clip; i < state_.clips; i++) {
        if (!clips_[i].covers(area)) {
            return true;
        }
    }
    return false;
}

int Raster::clip(const Row &row, Span &span, bool soft) {
    int rows = std::numeric_limits<int>::max();
    Span all{row.left, row.right, row.left, row.right, 255};
    for (std::size_t i = state_.first_clip; i < state_.clips; i++) {
        rows = std::min(rows, clips_[i].alike(row.y));
        const Span one = clips_[i].row(kernels_, row, scratch_.mask.data());
        restrict_to(row, all, clip_mask_.data(), one, scratch_.mask.data(), kernels_.limit);
    }
    // A box with the same edge as the clip must not lose half of that edge again.
    restrict_to(row, span, mask_.data(), all, clip_mask_.data(),
                soft ? kernels_.multiply : kernels_.limit);
    return rows;
}

void Raster::draw(const Shape &shape, const Area &area, const Paint &paint, bool soft) {
    each_part(area, [&](const Area &part) {
        const int right = part.x + part.width, bottom = part.y + part.height;
        const bool clipped = is_clipped(part);
        if (paint.source != nullptr) {
            paint.source->prepare(part.x, right);
        }
        for (int y = part.y; y < bottom;) {
            const Row row{y, part.x, right};
            int rows = std::min(bottom - y, shape.alike(y));
            Span span = shape.row(kernels_, row, mask_.data());
            if (clipped) {
                rows = std::min(rows, clip(row, span, soft));
            }
            if (!span.empty()) {
                draw_span(row, rows, span, paint);
            }
            y += rows;
        }
    });
}

void Raster::draw_span(const Row &row, int rows, const Span &span, const Paint &paint) {
    Source *const source = paint.source;
    if (source == nullptr) {
        draw_color(row, rows, span, paint.color);
    } else if (source->plain_rows) {
        for (int i = 0; i < rows; i++) {
            std::uint32_t room[1 + spare];
            const std::uint32_t color = source->row(span.begin, row.y + i, 1, room)[0];
            draw_color({row.y + i, row.left, row.right}, 1, span, color);
        }
    } else {
        draw_source(row, rows, span, paint);
    }
}

void Raster::draw_color(const Row &row, int rows, const Span &span, std::uint32_t color) {
    const std::ptrdiff_t stride = state_.target.stride;
    const auto edge = [&](int begin, int end) {
        if (begin < end) {
            kernels_.blend_mask(at(begin, row.y), stride, mask_.data() + (begin - row.left), 0,
                                end - begin, rows, color);
        }
    };
    edge(span.begin, span.even_begin);
    edge(span.even_end, span.end);
    if (span.even_begin < span.even_end && span.level > 0) {
        const std::uint32_t even = faded(color, static_cast<unsigned>(span.level));
        const auto blend = even >> 24 == 255 ? kernels_.fill : kernels_.blend_color;
        blend(at(span.even_begin, row.y), stride, span.even_end - span.even_begin, rows, even);
    }
}

void Raster::draw_source(const Row &row, int rows, const Span &span, const Paint &paint) {
    const int width = span.end - span.begin;
    std::uint8_t *mask = mask_.data() + (span.begin - row.left);
    std::uint8_t *other = clip_mask_.data();
    int even_begin = span.even_begin - span.begin, even_end = span.even_end - span.begin;
    if (paint.tinted || paint.level < 255 || span.level < 255) {
        // Put everything into the mask.
        std::fill(mask + even_begin, mask + even_end, static_cast<std::uint8_t>(span.level));
        std::fill_n(other, width, static_cast<std::uint8_t>(paint.level));
        kernels_.multiply(mask, other, width);
        even_begin = even_end = width;
    }
    std::uint32_t *room = at_least(colors_, static_cast<std::size_t>(state_.bounds.width) + spare);
    const std::uint32_t *colors = nullptr;
    for (int y = row.y; y < row.y + rows; y++) {
        if (colors == nullptr || !paint.source->same_rows) {
            colors = paint.source->row(span.begin, y, width, room);
        }
        std::uint32_t *to = at(span.begin, y);
        if (paint.tinted) {
            for (int i = 0; i < width; i++) {
                other[i] = static_cast<std::uint8_t>(colors[i] >> 24);
            }
            kernels_.multiply(other, mask, width);
            kernels_.blend_mask(to, 0, other, 0, width, 1, paint.color);
            continue;
        }
        kernels_.blend_masked_pixels(to, colors, mask, even_begin);
        kernels_.blend_masked_pixels(to + even_end, colors + even_end, mask + even_end,
                                     width - even_end);
        const int even = even_end - even_begin;
        if (paint.source->opaque) {
            std::copy_n(colors + even_begin, even, to + even_begin);
        } else {
            kernels_.blend_pixels(to + even_begin, 0, colors + even_begin, 0, even, 1);
        }
    }
}

void Raster::draw_mask(const Area &area, const std::uint8_t *mask, std::ptrdiff_t stride,
                       const Paint &paint) {
    const bool clipped = is_clipped(area);
    if (!clipped && paint.source == nullptr) {
        kernels_.blend_mask(at(area.x, area.y), state_.target.stride, mask, stride, area.width,
                            area.height, paint.color);
        return;
    }
    const int right = area.x + area.width;
    for (int y = area.y; y < area.y + area.height; y++, mask += stride) {
        const Row row{y, area.x, right};
        Span span{area.x, right, right, right, 0};
        std::copy_n(mask, area.width, mask_.data());
        if (clipped) {
            clip(row, span, true);
        }
        if (!span.empty()) {
            draw_span(row, 1, span, paint);
        }
    }
}

void Raster::draw_curve(Curve &curve, const Paint &paint) {
    each_part(curve.pixels(), [&](const Area &part) {
        const std::ptrdiff_t stride = part.width + spare;
        const int height = std::clamp(static_cast<int>(band_size / stride), 1, part.height);
        const auto size = static_cast<std::size_t>(stride * height);
        std::uint8_t *mask = at_least(band_, size);
        if (paint.source != nullptr) {
            paint.source->prepare(part.x, part.x + part.width);
        }
        for (int y = part.y; y < part.y + part.height; y += height) {
            const Area band{part.x, y, part.width, std::min(height, part.y + part.height - y)};
            std::fill_n(mask, size, std::uint8_t{0});
            curve.draw(kernels_, {mask, stride, band});
            draw_mask(band, mask, stride, paint);
        }
    });
}

void Raster::draw_pixels(const Pixels &pixels, const RoundedBox &box, const Paint &paint) {
    PixelSource source(pixels, round_down(box.sides.x0), round_down(box.sides.y0));
    Paint from_pixels = paint;
    from_pixels.source = &source;
    draw(box, box.sides.pixels(), from_pixels);
}

template <class Draw>
void Raster::with_paint(const Fill &fill, const Sides &sides, const Draw &draw) {
    if (sides.empty() || fill.kind == Fill::Kind::none) {
        return;
    }
    if (fill.kind == Fill::Kind::solid || fill.stops.size() == 1) {
        const Color color = fill.kind == Fill::Kind::solid ? fill.color : fill.stops[0].color;
        if (color.alpha > 0) {
            draw(Paint{.color = premultiplied(color)});
        }
    } else if (!fill.stops.empty()) {
        GradientSource source(kernels_, fill, sides, gradient_parts_);
        draw(Paint{.source = &source});
    }
}

void Raster::clear(const Area &area, Color color) {
    const std::uint32_t now = premultiplied(color);
    each_part(area, [&](const Area &part) {
        if (!is_clipped(part)) {
            kernels_.fill(at(part.x, part.y), state_.target.stride, part.width, part.height, now);
            return;
        }
        for (int y = part.y; y < part.y + part.height; y++) {
            const Row row{y, part.x, part.x + part.width};
            Span span{row.left, row.right, row.left, row.right, 255};
            clip(row, span, false);
            std::uint32_t *to = at(row.left, y);
            for (int x = span.begin; x < span.end; x++) {
                const bool even = x >= span.even_begin && x < span.even_end;
                const auto level = static_cast<unsigned>(
                    even ? span.level : mask_[static_cast<std::size_t>(x - row.left)]);
                std::uint32_t &pixel = to[x - row.left];
                pixel = faded(now, level) + faded(pixel, 255 - level);
            }
        }
    });
}

void Raster::box(const Rect &rect, const Corners &corners, const Fill &fill) {
    const Sides sides = sides_of(rect);
    with_paint(fill, sides, [&](const Paint &paint) {
        draw(RoundedBox(sides, radii_of(sides, corners)), sides.pixels(), paint);
    });
}

void Raster::border(const Rect &rect, const Corners &corners, const Border &border) {
    const Sides sides = sides_of(rect);
    const Edges &width = border.width;
    if (sides.empty() || border.color.alpha == 0 ||
        !(width.top > 0 || width.right > 0 || width.bottom > 0 || width.left > 0)) {
        return;
    }
    const BorderShape shape(RoundedBox(sides, radii_of(sides, corners)), width, scratch_);
    draw(shape, sides.pixels(), {.color = premultiplied(border.color)});
}

void Raster::shadow(const Rect &rect, const Corners &corners, const Shadow &shadow) {
    const Sides sides = sides_of(rect);
    if (sides.empty() || shadow.color.alpha == 0) {
        return;
    }
    at_least(scratch_.sums, mask_.size());
    const ShadowShape shape(RoundedBox(sides, radii_of(sides, corners)), shadow, scratch_);
    draw(shape, shape.pixels(), {.color = premultiplied(shadow.color)}, true);
}

void Raster::glyphs(std::span<const PlacedGlyph> glyphs, Color color) {
    if (color.alpha == 0) {
        return;
    }
    const Paint paint{.color = premultiplied(color)};
    for (const auto &[image, x, y] : glyphs) {
        constexpr int far = 1 << 20;
        if (image == nullptr || image->data == nullptr || image->width <= 0 || image->height <= 0 ||
            image->width > far || image->height > far || x < -far || x > far || y < -far ||
            y > far) {
            continue;
        }
        const Area area{x, y, image->width, image->height};
        if (image->colored) {
            const Pixels pixels{
                // Only read from.
                reinterpret_cast<std::uint32_t *>(const_cast<std::uint8_t *>(image->data)),
                image->width, image->height, image->stride / 4};
            const Sides sides{static_cast<float>(x), static_cast<float>(y),
                              static_cast<float>(x + image->width),
                              static_cast<float>(y + image->height)};
            draw_pixels(pixels, RoundedBox(sides, {}), {.level = color.alpha});
            continue;
        }
        each_part(area, [&](const Area &part) {
            draw_mask(part,
                      image->data + static_cast<std::ptrdiff_t>(part.y - y) * image->stride +
                          (part.x - x),
                      image->stride, paint);
        });
    }
}

void Raster::image(const Image &image, const Rect &rect, const Corners &corners, float opacity,
                   const Color *tint) {
    const Sides sides = sides_of(rect);
    const int level = to_level(opacity);
    if (sides.empty() || level == 0 || image.pixels == nullptr || image.width <= 0 ||
        image.height <= 0 || image.stride < image.width) {
        return;
    }
    Paint paint{.level = level};
    if (tint != nullptr) {
        paint = {.color = premultiplied(*tint, static_cast<unsigned>(level)), .tinted = true};
    }
    const RoundedBox box(sides, radii_of(sides, corners));
    const bool same_size = sides.x0 == std::floor(sides.x0) && sides.y0 == std::floor(sides.y0) &&
                           sides.x1 - sides.x0 == static_cast<float>(image.width) &&
                           sides.y1 - sides.y0 == static_cast<float>(image.height);
    if (same_size) {
        // Only read from.
        draw_pixels(
            {const_cast<std::uint32_t *>(image.pixels), image.width, image.height, image.stride},
            box, paint);
        return;
    }
    ImageSource source(kernels_, image, sides, scratch_, footprints_);
    paint.source = &source;
    draw(box, sides.pixels(), paint);
}

void Raster::line(std::span<const Point> points, float width, Color color) {
    if (color.alpha > 0) {
        Line line(points, width);
        draw_curve(line, {.color = premultiplied(color)});
    }
}

void Raster::area_below(std::span<const Point> points, float base, const Fill &fill) {
    Graph graph(points, base, area_);
    with_paint(fill, graph.sides(), [&](const Paint &paint) { draw_curve(graph, paint); });
}

void Raster::arc(Point center, float radius, float width, float from, float sweep, bool round_ends,
                 Color color) {
    if (color.alpha > 0) {
        Arc arc(center, radius, width, from, sweep, round_ends);
        draw_curve(arc, {.color = premultiplied(color)});
    }
}

} // namespace minnow::paint
