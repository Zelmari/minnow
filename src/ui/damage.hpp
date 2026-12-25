#pragma once

#include "paint/canvas.hpp"

#include <array>
#include <cstddef>
#include <span>

namespace minnow::ui {

// What has to be drawn again, as a few rectangles in real pixels. Adding to a
// full list merges the two that waste the least.
class Damage {
  public:
    static constexpr std::size_t limit = 8;

    void add(paint::Area area) noexcept;
    void clear() noexcept { count_ = 0; }
    bool empty() const noexcept { return count_ == 0; }
    std::span<const paint::Area> areas() const noexcept { return {areas_.data(), count_}; }

  private:
    std::array<paint::Area, limit + 1> areas_{};
    std::size_t count_ = 0;
};

// Empty areas have no width and no height.
paint::Area intersection(const paint::Area &a, const paint::Area &b) noexcept;
paint::Area bounds(const paint::Area &a, const paint::Area &b) noexcept;
constexpr bool empty(const paint::Area &area) noexcept {
    return area.width <= 0 || area.height <= 0;
}

} // namespace minnow::ui
