#include "image/fit.hpp"

#include "base/limits.hpp"

#include <algorithm>
#include <cmath>

namespace minnow::image {
namespace {

constexpr double side_limit = limits::image_side;
constexpr double pixel_limit = limits::image_bytes / sizeof(std::uint32_t);

int whole(double size) {
    return static_cast<int>(std::clamp(std::round(size), 1.0, side_limit));
}

// Whatever is left when neither side nor both together may be too large.
double within_limits(double width, double height) {
    const double sides = std::min({1.0, side_limit / width, side_limit / height});
    // Rounding up both sides may add a row and a column.
    const double all = std::sqrt(pixel_limit / (width * sides) / (height * sides)) * 0.999;
    return sides * std::min(1.0, all);
}

// Icons drawn for nearly this size look best untouched.
bool nearly_fits(double scale) {
    return scale >= 1 && scale < 1.2;
}

Placement place_icon(double width, double height, bool vector, const Target &target) {
    static const int largest = static_cast<int>(std::sqrt(pixel_limit));
    const int side = std::clamp(target.width, 1, largest);
    double scale = std::min(side / width, side / height);
    if (!vector && nearly_fits(scale)) {
        scale = 1;
    }
    const int shown_width = std::min(whole(width * scale), side);
    const int shown_height = std::min(whole(height * scale), side);
    return {.width = side,
            .height = side,
            .x = std::floor((side - shown_width) / 2.0),
            .y = std::floor((side - shown_height) / 2.0),
            .picture_width = static_cast<double>(shown_width),
            .picture_height = static_cast<double>(shown_height)};
}

} // namespace

int to_pixels(int size, float scale) {
    if (size <= 0) {
        return 0;
    }
    const double safe = std::isfinite(scale) && scale > 0 ? scale : 1;
    return whole(size * safe);
}

Placement place(double width, double height, bool vector, const Target &target) {
    if (target.fit == Fit::icon) {
        return place_icon(width, height, vector, target);
    }
    const double wide = target.width / width;
    const double high = target.height / height;
    if (target.fit == Fit::cover && target.width > 0 && target.height > 0) {
        const double scale = std::max(wide, high);
        const double shrink =
            std::min(vector ? 1.0 : 1 / scale, 1.0) * within_limits(target.width, target.height);
        Placement result{.width = whole(target.width * shrink),
                         .height = whole(target.height * shrink),
                         .picture_width = width * scale * shrink,
                         .picture_height = height * scale * shrink};
        // Whole pixels, so that a picture that is only cut stays sharp.
        result.x = std::min(0.0, std::round((result.width - result.picture_width) / 2));
        result.y = std::min(0.0, std::round((result.height - result.picture_height) / 2));
        return result;
    }
    double scale = vector ? target.scale : 1;
    if (target.width > 0 && target.height > 0) {
        scale = std::min(wide, high);
    } else if (target.width > 0 || target.height > 0) {
        scale = std::max(wide, high);
    }
    if (!vector) {
        scale = std::min(scale, 1.0);
    }
    scale = std::min(scale, side_limit / std::max(width, height));
    scale *= within_limits(width * scale, height * scale);
    Placement result{.width = whole(width * scale), .height = whole(height * scale)};
    result.picture_width = result.width;
    result.picture_height = result.height;
    return result;
}

} // namespace minnow::image
