#include "support/cairo_canvas.hpp"

#include "paint/shade.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace minnow::test {
namespace {

using namespace paint;
constexpr double pi = std::numbers::pi;

bool good(const Rect &rect) {
    return std::isfinite(rect.x) && std::isfinite(rect.y) && std::isfinite(rect.x + rect.width) &&
           std::isfinite(rect.y + rect.height) && rect.width > 0 && rect.height > 0 &&
           rect.x < 1e6F && rect.y < 1e6F;
}

double plain(float value) {
    return std::isfinite(value) ? std::max(0.0F, value) : 0;
}

cairo_surface_t *wrap(const std::uint32_t *pixels, int width, int height, int stride) {
    // Cairo only reads from it.
    return cairo_image_surface_create_for_data(
        reinterpret_cast<unsigned char *>(const_cast<std::uint32_t *>(pixels)), CAIRO_FORMAT_ARGB32,
        width, height, stride * 4);
}

// One pass of a blur along rows, once with the kernel, written transposed.
std::vector<float> blurred(const std::vector<float> &from, int width, int height,
                           const std::vector<double> &kernel) {
    const int reach = static_cast<int>(kernel.size() / 2);
    std::vector<float> to(from.size());
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            double sum = 0;
            for (int i = std::max(-reach, -x); i <= std::min(reach, width - 1 - x); i++) {
                sum += kernel[static_cast<std::size_t>(i + reach)] *
                       static_cast<double>(from[static_cast<std::size_t>(y * width + x + i)]);
            }
            to[static_cast<std::size_t>(x * height + y)] = static_cast<float>(sum);
        }
    }
    return to;
}

void quick_blur(std::vector<float> &mask, int width, int height, double deviation) {
    // The width of three boxes that together have this deviation.
    const int size = std::max(1, static_cast<int>(std::sqrt(4 * deviation * deviation + 1)) | 1);
    const int reach = size / 2;
    std::vector<float> other(mask.size());
    for (int pass = 0; pass < 6; pass++) {
        const auto w = static_cast<std::size_t>(width), h = static_cast<std::size_t>(height);
        for (std::size_t y = 0; y < h; y++) {
            const float *row = mask.data() + y * w;
            float sum = 0;
            for (int x = -reach; x < width; x++) {
                sum += x + reach < width ? row[x + reach] : 0;
                sum -= x - reach - 1 >= 0 ? row[x - reach - 1] : 0;
                if (x >= 0) {
                    other[static_cast<std::size_t>(x) * h + y] = sum / static_cast<float>(size);
                }
            }
        }
        std::swap(mask, other);
        std::swap(width, height);
    }
}

} // namespace

CairoCanvas::CairoCanvas(Picture &picture, Quality quality)
    : CairoCanvas(picture.pixels.data(), picture.width, picture.height, picture.width, quality) {}

CairoCanvas::CairoCanvas(std::uint32_t *pixels, int width, int height, int stride, Quality quality)
    : surface_(wrap(pixels, width, height, stride)), cairo_(cairo_create(surface_)), width_(width),
      height_(height), quality_(quality) {
    prepare(cairo_);
}

void CairoCanvas::prepare(cairo_t *cairo) const {
    if (quality_ == Quality::best) {
        cairo_set_antialias(cairo, CAIRO_ANTIALIAS_BEST);
        cairo_set_tolerance(cairo, 0.01);
    }
}

CairoCanvas::~CairoCanvas() {
    while (!groups_.empty()) {
        pop();
    }
    cairo_destroy(cairo_);
    cairo_surface_flush(surface_);
    cairo_surface_destroy(surface_);
}

CairoCanvas::Box CairoCanvas::make_box(const Rect &rect, const Corners &corners) {
    Box box{static_cast<double>(rect.x),
            static_cast<double>(rect.y),
            static_cast<double>(rect.width),
            static_cast<double>(rect.height),
            {plain(corners.top_left), plain(corners.top_right), plain(corners.bottom_right),
             plain(corners.bottom_left)},
            {}};
    double factor = 1;
    const auto fit = [&](double side, double sum) {
        factor = sum > side ? std::min(factor, side / sum) : factor;
    };
    double *radius = box.radius_x;
    fit(box.width, radius[0] + radius[1]);
    fit(box.width, radius[2] + radius[3]);
    fit(box.height, radius[0] + radius[3]);
    fit(box.height, radius[1] + radius[2]);
    for (int i = 0; i < 4; i++) {
        radius[i] *= factor;
        box.radius_y[i] = radius[i];
    }
    return box;
}

void CairoCanvas::trace(cairo_t *cairo, const Box &box) {
    const double right = box.x + box.width, bottom = box.y + box.height;
    const double x[4] = {box.x, right, right, box.x}, y[4] = {box.y, box.y, bottom, bottom};
    cairo_new_sub_path(cairo);
    for (int i = 0; i < 4; i++) {
        const double rx = box.radius_x[i], ry = box.radius_y[i];
        if (rx > 0 && ry > 0) {
            cairo_save(cairo);
            cairo_translate(cairo, x[i] + (i == 0 || i == 3 ? rx : -rx), y[i] + (i < 2 ? ry : -ry));
            cairo_scale(cairo, rx, ry);
            cairo_arc(cairo, 0, 0, 1, pi + i * pi / 2, pi + (i + 1) * pi / 2);
            cairo_restore(cairo);
        } else {
            cairo_line_to(cairo, x[i], y[i]);
        }
    }
    cairo_close_path(cairo);
}

void CairoCanvas::set_color(Color color, double opacity) {
    cairo_set_source_rgba(cairo_, color.red / 255.0, color.green / 255.0, color.blue / 255.0,
                          color.alpha / 255.0 * opacity);
}

bool CairoCanvas::set_fill(const Fill &fill, const Rect &rect) {
    if (fill.kind == Fill::Kind::none || (fill.kind != Fill::Kind::solid && fill.stops.empty())) {
        return false;
    }
    if (fill.kind == Fill::Kind::solid || fill.stops.size() == 1) {
        set_color(fill.kind == Fill::Kind::solid ? fill.color : fill.stops[0].color);
        return true;
    }
    const double x = static_cast<double>(rect.x) + static_cast<double>(rect.width) / 2;
    const double y = static_cast<double>(rect.y) + static_cast<double>(rect.height) / 2;
    const auto width = static_cast<double>(rect.width), height = static_cast<double>(rect.height);
    const double angle = static_cast<double>(fill.angle) * pi / 180;
    const double length = std::fabs(width * std::sin(angle)) + std::fabs(height * std::cos(angle));
    bool simple = fill.kind != Fill::Kind::conic;
    double last = 0;
    for (const Stop &stop : fill.stops) {
        const auto position = static_cast<double>(stop.position);
        simple = simple && stop.color.alpha == fill.stops[0].color.alpha && position >= last &&
                 position <= 1;
        last = position;
    }
    cairo_pattern_t *pattern = nullptr;
    if (simple) {
        if (fill.kind == Fill::Kind::linear) {
            const double dx = std::sin(angle) * length / 2, dy = -std::cos(angle) * length / 2;
            pattern = cairo_pattern_create_linear(x - dx, y - dy, x + dx, y + dy);
        } else {
            pattern = cairo_pattern_create_radial(0, 0, 0, 0, 0, 1);
            cairo_matrix_t matrix;
            cairo_matrix_init_scale(&matrix, std::numbers::sqrt2 / width,
                                    std::numbers::sqrt2 / height);
            cairo_matrix_translate(&matrix, -x, -y);
            cairo_pattern_set_matrix(pattern, &matrix);
        }
        for (const Stop &stop : fill.stops) {
            const Color &color = stop.color;
            cairo_pattern_add_color_stop_rgba(pattern, static_cast<double>(stop.position),
                                              color.red / 255.0, color.green / 255.0,
                                              color.blue / 255.0, color.alpha / 255.0);
        }
    } else {
        cairo_surface_t *colors = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width_, height_);
        auto *pixels = reinterpret_cast<std::uint32_t *>(cairo_image_surface_get_data(colors));
        for (int row = 0; row < height_; row++) {
            for (int column = 0; column < width_; column++) {
                const double dx = column + 0.5 - x, dy = row + 0.5 - y;
                double t = 0.5 + (dx * std::sin(angle) - dy * std::cos(angle)) / length;
                if (fill.kind == Fill::Kind::radial) {
                    t = std::numbers::sqrt2 * std::hypot(dx / width, dy / height);
                } else if (fill.kind == Fill::Kind::conic) {
                    t = std::atan2(dx, -dy) / (2 * pi) - angle / (2 * pi);
                    t -= std::floor(t);
                }
                double from = -1e9;
                const Stop *before = &fill.stops[0], *after = before;
                double to = from;
                for (const Stop &stop : fill.stops) {
                    const double position = std::max(to, static_cast<double>(stop.position));
                    before = after;
                    from = to;
                    after = &stop;
                    to = position;
                    if (t < to) {
                        break;
                    }
                }
                const double along = t >= to       ? 1
                                     : from < -1e8 ? 1
                                                   : std::clamp((t - from) / (to - from), 0.0, 1.0);
                const auto mixed = [&](int a, int b) {
                    return (a * before->color.alpha * (1 - along) +
                            b * after->color.alpha * along) /
                           255;
                };
                const auto alpha = before->color.alpha * (1 - along) + after->color.alpha * along;
                const auto byte = [](double value) {
                    return static_cast<std::uint32_t>(value + 0.5);
                };
                *pixels++ = byte(alpha) << 24 |
                            byte(mixed(before->color.red, after->color.red)) << 16 |
                            byte(mixed(before->color.green, after->color.green)) << 8 |
                            byte(mixed(before->color.blue, after->color.blue));
            }
        }
        cairo_surface_mark_dirty(colors);
        pattern = cairo_pattern_create_for_surface(colors);
        cairo_pattern_set_filter(pattern, CAIRO_FILTER_NEAREST);
        cairo_surface_destroy(colors);
    }
    cairo_set_source(cairo_, pattern);
    cairo_pattern_destroy(pattern);
    return true;
}

std::vector<float> CairoCanvas::coverage(const std::function<void(cairo_t *)> &trace,
                                         bool clipped) {
    const int fine = quality_ == Quality::best ? 8 : 1;
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_A8, width_, height_ * fine);
    cairo_t *cairo = cairo_create(surface);
    prepare(cairo);
    cairo_scale(cairo, 1, fine);
    for (std::size_t i = first_clips_.back(); clipped && i < clips_.size(); i++) {
        this->trace(cairo, clips_[i]);
        cairo_clip(cairo);
    }
    trace(cairo);
    cairo_destroy(cairo);
    cairo_surface_flush(surface);
    const unsigned char *data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    std::vector<float> result;
    result.reserve(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_));
    for (int y = 0; y < height_; y++) {
        for (int x = 0; x < width_; x++) {
            int sum = 0;
            for (int i = 0; i < fine; i++) {
                sum += data[(y * fine + i) * stride + x];
            }
            result.push_back(static_cast<float>(sum) / static_cast<float>(255 * fine));
        }
    }
    cairo_surface_destroy(surface);
    return result;
}

std::vector<float> CairoCanvas::coverage(const Box &box) {
    return coverage(
        [&](cairo_t *cairo) {
            trace(cairo, box);
            cairo_fill(cairo);
        },
        false);
}

void CairoCanvas::paint_mask(const std::vector<float> &mask) {
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_A8, width_, height_);
    unsigned char *data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    for (int y = 0; y < height_; y++) {
        for (int x = 0; x < width_; x++) {
            const float value = mask[static_cast<std::size_t>(y * width_ + x)];
            data[y * stride + x] =
                static_cast<unsigned char>(std::clamp(value, 0.0F, 1.0F) * 255 + 0.5F);
        }
    }
    cairo_surface_mark_dirty(surface);
    cairo_mask_surface(cairo_, surface, 0, 0);
    cairo_surface_destroy(surface);
}

void CairoCanvas::paint_path(const std::function<void(cairo_t *)> &trace) {
    if (quality_ == Quality::usual) {
        trace(cairo_);
        return;
    }
    // The mask is clipped already.
    const std::vector<float> mask = coverage(trace, true);
    cairo_save(cairo_);
    cairo_reset_clip(cairo_);
    paint_mask(mask);
    cairo_restore(cairo_);
}

void CairoCanvas::push_clip(const Rect &rect, const Corners &corners) {
    cairo_save(cairo_);
    groups_.push_back(-1);
    clips_.push_back(good(rect) ? make_box(rect, corners) : Box{});
    if (good(rect)) {
        trace(cairo_, clips_.back());
    }
    cairo_clip(cairo_);
}

void CairoCanvas::push_opacity(const Rect &bounds, float opacity) {
    cairo_save(cairo_);
    groups_.push_back(plain(opacity));
    if (good(bounds)) {
        const double x = std::floor(bounds.x), y = std::floor(bounds.y);
        cairo_rectangle(cairo_, x, y, std::ceil(static_cast<double>(bounds.x + bounds.width)) - x,
                        std::ceil(static_cast<double>(bounds.y + bounds.height)) - y);
    }
    cairo_clip(cairo_);
    cairo_push_group(cairo_);
    // The clip applies to the finished group. Cairo would use it twice.
    cairo_reset_clip(cairo_);
    first_clips_.push_back(clips_.size());
}

void CairoCanvas::pop() {
    if (groups_.empty()) {
        return;
    }
    if (groups_.back() >= 0) {
        cairo_pop_group_to_source(cairo_);
        cairo_paint_with_alpha(cairo_, std::min(1.0, groups_.back()));
        first_clips_.pop_back();
    } else {
        clips_.pop_back();
    }
    groups_.pop_back();
    cairo_restore(cairo_);
}

void CairoCanvas::clear(const Area &area, Color color) {
    cairo_save(cairo_);
    cairo_set_operator(cairo_, CAIRO_OPERATOR_SOURCE);
    set_color(color);
    cairo_rectangle(cairo_, area.x, area.y, area.width, area.height);
    cairo_fill(cairo_);
    cairo_restore(cairo_);
}

void CairoCanvas::box(const Rect &rect, const Corners &corners, const Fill &fill) {
    if (good(rect) && set_fill(fill, rect)) {
        paint_path([&](cairo_t *cairo) {
            trace(cairo, make_box(rect, corners));
            cairo_fill(cairo);
        });
    }
}

void CairoCanvas::border(const Rect &rect, const Corners &corners, const Border &border) {
    if (!good(rect)) {
        return;
    }
    const Box outer = make_box(rect, corners);
    const double top = plain(border.width.top), right = plain(border.width.right);
    const double bottom = plain(border.width.bottom), left = plain(border.width.left);
    Box inner{outer.x + left,
              outer.y + top,
              outer.width - left - right,
              outer.height - top - bottom,
              {},
              {}};
    for (int i = 0; i < 4; i++) {
        const double x = i == 0 || i == 3 ? left : right;
        inner.radius_x[i] = std::max(0.0, outer.radius_x[i] - x);
        inner.radius_y[i] = std::max(0.0, outer.radius_y[i] - (i < 2 ? top : bottom));
    }
    set_color(border.color);
    paint_path([&](cairo_t *cairo) {
        trace(cairo, outer);
        if (inner.width > 0 && inner.height > 0) {
            trace(cairo, inner);
        }
        cairo_set_fill_rule(cairo, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_fill(cairo);
        cairo_set_fill_rule(cairo, CAIRO_FILL_RULE_WINDING);
    });
}

void CairoCanvas::shadow(const Rect &rect, const Corners &corners, const Shadow &shadow) {
    if (!good(rect) || !std::isfinite(shadow.x) || !std::isfinite(shadow.y)) {
        return;
    }
    const Box box = make_box(rect, corners);
    const double grow = static_cast<double>(shadow.inside ? -shadow.spread : shadow.spread);
    Box caster{box.x + static_cast<double>(shadow.x) - grow,
               box.y + static_cast<double>(shadow.y) - grow,
               box.width + 2 * grow,
               box.height + 2 * grow,
               {},
               {}};
    for (int i = 0; i < 4; i++) {
        const double radius = box.radius_x[i];
        const double ratio = grow > 0 && radius < grow ? radius / grow - 1 : 0;
        caster.radius_x[i] =
            radius > 0 ? std::max(0.0, radius + grow * (1 + ratio * ratio * ratio)) : 0;
        caster.radius_y[i] = caster.radius_x[i];
    }
    std::vector<float> mask(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_));
    if (caster.width > 0 && caster.height > 0) {
        mask = coverage(caster);
        const double deviation = plain(shadow.blur) / 2;
        if (deviation > 0 && quality_ == Quality::usual) {
            quick_blur(mask, width_, height_, deviation);
        } else if (deviation > 0) {
            const int reach = static_cast<int>(std::ceil(deviation * 5));
            std::vector<double> kernel;
            double sum = 0;
            for (int i = -reach; i <= reach; i++) {
                kernel.push_back(std::exp(-i * i / (2 * deviation * deviation)));
                sum += kernel.back();
            }
            for (double &weight : kernel) {
                weight /= sum;
            }
            mask = blurred(blurred(mask, width_, height_, kernel), height_, width_, kernel);
        }
    }
    const std::vector<float> covered = coverage(box);
    for (std::size_t i = 0; i < mask.size(); i++) {
        mask[i] = shadow.inside ? (1 - mask[i]) * covered[i] : mask[i] * shade::beside(covered[i]);
    }
    set_color(shadow.color);
    paint_mask(mask);
}

void CairoCanvas::glyphs(std::span<const PlacedGlyph> glyphs, Color color) {
    for (const auto &[image, x, y] : glyphs) {
        cairo_surface_t *surface = nullptr;
        if (image->colored) {
            surface = wrap(reinterpret_cast<const std::uint32_t *>(image->data), image->width,
                           image->height, image->stride / 4);
            cairo_set_source_surface(cairo_, surface, x, y);
            cairo_paint_with_alpha(cairo_, color.alpha / 255.0);
        } else {
            surface = cairo_image_surface_create(CAIRO_FORMAT_A8, image->width, image->height);
            unsigned char *data = cairo_image_surface_get_data(surface);
            for (int row = 0; row < image->height; row++) {
                std::copy_n(image->data + row * image->stride, image->width,
                            data + row * cairo_image_surface_get_stride(surface));
            }
            cairo_surface_mark_dirty(surface);
            set_color(color);
            cairo_mask_surface(cairo_, surface, x, y);
        }
        cairo_surface_destroy(surface);
    }
}

void CairoCanvas::image(const Image &image, const Rect &rect, const Corners &corners, float opacity,
                        const Color *tint) {
    if (!good(rect) || image.pixels == nullptr || !(opacity > 0)) {
        return;
    }
    cairo_surface_t *surface = wrap(image.pixels, image.width, image.height, image.stride);
    cairo_pattern_t *pattern = cairo_pattern_create_for_surface(surface);
    cairo_pattern_set_extend(pattern, CAIRO_EXTEND_PAD);
    cairo_pattern_set_filter(pattern, CAIRO_FILTER_GOOD);
    cairo_matrix_t matrix;
    cairo_matrix_init_scale(&matrix, image.width / static_cast<double>(rect.width),
                            image.height / static_cast<double>(rect.height));
    cairo_matrix_translate(&matrix, -static_cast<double>(rect.x), -static_cast<double>(rect.y));
    cairo_pattern_set_matrix(pattern, &matrix);
    const Box box = make_box(rect, corners);
    const auto draw = [&] {
        if (tint != nullptr) {
            set_color(*tint, static_cast<double>(opacity));
            cairo_mask(cairo_, pattern);
        } else {
            cairo_set_source(cairo_, pattern);
            cairo_paint_with_alpha(cairo_, static_cast<double>(opacity));
        }
    };
    cairo_save(cairo_);
    if (quality_ == Quality::usual) {
        trace(cairo_, box);
        cairo_clip(cairo_);
        draw();
    } else {
        // Draw it by itself first, then cut out the box.
        cairo_push_group(cairo_);
        cairo_reset_clip(cairo_);
        draw();
        cairo_pop_group_to_source(cairo_);
        paint_path([&](cairo_t *cairo) {
            trace(cairo, box);
            cairo_fill(cairo);
        });
    }
    cairo_restore(cairo_);
    cairo_pattern_destroy(pattern);
    cairo_surface_destroy(surface);
}

void CairoCanvas::line(std::span<const Point> points, float width, Color color) {
    if (!(width > 0)) {
        return;
    }
    set_color(color);
    paint_path([&](cairo_t *cairo) {
        bool any = false;
        for (const Point &point : points) {
            if (std::isfinite(point.x) && std::isfinite(point.y)) {
                cairo_line_to(cairo, static_cast<double>(point.x), static_cast<double>(point.y));
                any = true;
            }
        }
        if (any && points.size() == 1) {
            cairo_close_path(cairo); // makes a dot
        }
        cairo_set_line_width(cairo, static_cast<double>(width));
        cairo_set_line_cap(cairo, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cairo, CAIRO_LINE_JOIN_ROUND);
        cairo_stroke(cairo);
    });
}

void CairoCanvas::area_below(std::span<const Point> points, float base, const Fill &fill) {
    if (points.size() < 2) {
        return;
    }
    float left = points[0].x, right = left, top = base, bottom = base;
    for (const Point &point : points) {
        left = std::min(left, point.x);
        right = std::max(right, point.x);
        top = std::min(top, point.y);
        bottom = std::max(bottom, point.y);
    }
    if (!set_fill(fill, {left, top, right - left, bottom - top})) {
        return;
    }
    paint_path([&](cairo_t *cairo) {
        cairo_move_to(cairo, static_cast<double>(points[0].x), static_cast<double>(base));
        for (const Point &point : points) {
            cairo_line_to(cairo, static_cast<double>(point.x), static_cast<double>(point.y));
        }
        cairo_line_to(cairo, static_cast<double>(points.back().x), static_cast<double>(base));
        cairo_close_path(cairo);
        cairo_fill(cairo);
    });
}

void CairoCanvas::arc(Point center, float radius, float width, float from, float sweep,
                      bool round_ends, Color color) {
    if (!(radius > 0) || !(width > 0) || !std::isfinite(from) || sweep == 0) {
        return;
    }
    const double x = static_cast<double>(center.x), y = static_cast<double>(center.y);
    const double begin = static_cast<double>(std::min(from, from + sweep)) * pi / 180 - pi / 2;
    const double length = std::min(360.0, static_cast<double>(std::fabs(sweep))) * pi / 180;
    set_color(color);
    paint_path([&](cairo_t *cairo) {
        cairo_new_sub_path(cairo);
        // A stroke wider than twice the radius would fold over itself.
        if (width >= 2 * radius) {
            cairo_move_to(cairo, x, y);
            cairo_arc(cairo, x, y, static_cast<double>(radius + width / 2), begin, begin + length);
            cairo_close_path(cairo);
            cairo_fill(cairo);
            return;
        }
        cairo_arc(cairo, x, y, static_cast<double>(radius), begin, begin + length);
        if (length >= 2 * pi) {
            cairo_close_path(cairo);
        }
        cairo_set_line_width(cairo, static_cast<double>(width));
        cairo_set_line_cap(cairo, round_ends ? CAIRO_LINE_CAP_ROUND : CAIRO_LINE_CAP_BUTT);
        cairo_stroke(cairo);
    });
}

} // namespace minnow::test
