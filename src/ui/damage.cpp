#include "ui/damage.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace minnow::ui {
namespace {

std::int64_t size_of(const paint::Area &area) noexcept {
    return std::int64_t{area.width} * area.height;
}

// How many pixels are drawn for nothing if both become one rectangle.
std::int64_t waste(const paint::Area &a, const paint::Area &b) noexcept {
    return size_of(bounds(a, b)) - size_of(a) - size_of(b) + size_of(intersection(a, b));
}

} // namespace

paint::Area intersection(const paint::Area &a, const paint::Area &b) noexcept {
    const int left = std::max(a.x, b.x);
    const int top = std::max(a.y, b.y);
    const int right = std::min(a.x + a.width, b.x + b.width);
    const int bottom = std::min(a.y + a.height, b.y + b.height);
    return right > left && bottom > top ? paint::Area{left, top, right - left, bottom - top}
                                        : paint::Area{};
}

paint::Area bounds(const paint::Area &a, const paint::Area &b) noexcept {
    if (ui::empty(a)) {
        return ui::empty(b) ? paint::Area{} : b;
    }
    if (ui::empty(b)) {
        return a;
    }
    const int left = std::min(a.x, b.x);
    const int top = std::min(a.y, b.y);
    return {left, top, std::max(a.x + a.width, b.x + b.width) - left,
            std::max(a.y + a.height, b.y + b.height) - top};
}

void Damage::add(paint::Area area) noexcept {
    if (ui::empty(area)) {
        return;
    }
    // Take in everything that fits without drawing more, until nothing changes.
    for (std::size_t i = 0; i < count_;) {
        if (waste(area, areas_[i]) == 0) {
            area = bounds(area, areas_[i]);
            areas_[i] = areas_[--count_];
            i = 0;
        } else {
            ++i;
        }
    }
    areas_[count_++] = area;
    if (count_ <= limit) {
        return;
    }
    std::size_t first = 0;
    std::size_t second = 1;
    std::int64_t least = std::numeric_limits<std::int64_t>::max();
    for (std::size_t i = 0; i < count_; ++i) {
        for (std::size_t j = i + 1; j < count_; ++j) {
            if (const std::int64_t wasted = waste(areas_[i], areas_[j]); wasted < least) {
                least = wasted;
                first = i;
                second = j;
            }
        }
    }
    const paint::Area merged = bounds(areas_[first], areas_[second]);
    areas_[second] = areas_[--count_];
    areas_[first] = areas_[--count_];
    add(merged);
}

} // namespace minnow::ui
