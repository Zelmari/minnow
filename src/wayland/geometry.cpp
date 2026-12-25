#include "wayland/geometry.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace minnow::wayland {
namespace {

struct Box {
    std::int64_t left, top, right, bottom;
    std::int64_t pixels() const noexcept { return (right - left) * (bottom - top); }
};

Box box(const Area &area) noexcept {
    return {area.x, area.y, std::int64_t{area.x} + area.width, std::int64_t{area.y} + area.height};
}

Box around(const Box &a, const Box &b) noexcept {
    return {std::min(a.left, b.left), std::min(a.top, b.top), std::max(a.right, b.right),
            std::max(a.bottom, b.bottom)};
}

bool overlap(const Box &a, const Box &b) noexcept {
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
}

Area area(const Box &box) noexcept {
    return {static_cast<int>(box.left), static_cast<int>(box.top),
            static_cast<int>(box.right - box.left), static_cast<int>(box.bottom - box.top)};
}

// Far outside of any picture, but safe to calculate with.
Area sane(const Area &area) noexcept {
    constexpr int far = 1 << 28;
    const Box in = box(area);
    const auto left = std::clamp<std::int64_t>(in.left, -far, far);
    const auto top = std::clamp<std::int64_t>(in.top, -far, far);
    return wayland::area({left, top, std::clamp<std::int64_t>(in.right, left, far),
                          std::clamp<std::int64_t>(in.bottom, top, far)});
}

} // namespace

void Damage::add(Area added) noexcept {
    added = sane(added);
    if (added.empty()) {
        return;
    }
    Box grown = box(added);
    for (;;) {
        // Joining two areas may make the result reach a third.
        for (std::size_t i = 0; i < count_;) {
            if (overlap(grown, box(areas_[i]))) {
                grown = around(grown, box(areas_[i]));
                areas_[i] = areas_[--count_];
                i = 0;
            } else {
                ++i;
            }
        }
        if (count_ < most) {
            areas_[count_++] = area(grown);
            return;
        }
        // Full: join it with the one that wastes the fewest pixels.
        std::size_t best = 0;
        auto least = std::numeric_limits<std::int64_t>::max();
        for (std::size_t i = 0; i < count_; ++i) {
            const Box other = box(areas_[i]);
            const auto waste = around(grown, other).pixels() - other.pixels() - grown.pixels();
            if (waste < least) {
                least = waste;
                best = i;
            }
        }
        grown = around(grown, box(areas_[best]));
        areas_[best] = areas_[--count_];
    }
}

void Damage::add(const Damage &other) noexcept {
    for (const auto &item : other.areas()) {
        add(item);
    }
}

void Damage::clip(Size size) noexcept {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < count_; ++i) {
        const Box in = box(areas_[i]);
        const Box out{std::max<std::int64_t>(in.left, 0), std::max<std::int64_t>(in.top, 0),
                      std::min<std::int64_t>(in.right, size.width),
                      std::min<std::int64_t>(in.bottom, size.height)};
        if (out.left < out.right && out.top < out.bottom) {
            areas_[kept++] = area(out);
        }
    }
    count_ = kept;
}

bool Damage::contains(const Area &inner) const noexcept {
    const Box in = box(inner);
    return std::ranges::any_of(areas(), [&](const Area &item) {
        const Box out = box(item);
        return out.left <= in.left && out.top <= in.top && out.right >= in.right &&
               out.bottom >= in.bottom;
    });
}

} // namespace minnow::wayland
