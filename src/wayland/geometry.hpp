#pragma once

#include <array>
#include <cstddef>
#include <span>

namespace minnow::wayland {

struct Size {
    int width = 0, height = 0;
    bool empty() const noexcept { return width <= 0 || height <= 0; }
    bool operator==(const Size &) const = default;
};

struct Area {
    int x = 0, y = 0, width = 0, height = 0;
    bool empty() const noexcept { return width <= 0 || height <= 0; }
    bool operator==(const Area &) const = default;
};

// The changed part of a picture, as a few areas that never overlap. When there
// would be too many, or when two touch, they are joined into a larger one. It
// always covers at least what was added.
class Damage {
  public:
    static constexpr std::size_t most = 8;

    Damage() noexcept = default;
    explicit Damage(const Area &area) noexcept { add(area); }

    void add(Area area) noexcept;
    void add(const Damage &other) noexcept;
    // Cuts off what lies outside a picture of this size.
    void clip(Size size) noexcept;
    void clear() noexcept { count_ = 0; }

    bool empty() const noexcept { return count_ == 0; }
    // Whether one of the areas contains all of this one.
    bool contains(const Area &area) const noexcept;
    std::span<const Area> areas() const noexcept { return {areas_.data(), count_}; }

  private:
    std::array<Area, most> areas_;
    std::size_t count_ = 0;
};

} // namespace minnow::wayland
