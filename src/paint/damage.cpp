#include "paint/damage.hpp"

#include "paint/shapes.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace minnow::paint {
namespace {

// Where the visible part begins and how long it is, also for huge numbers.
std::pair<int, int> visible_part(int from, int length, int size) {
    const std::int64_t begin = std::clamp<std::int64_t>(from, 0, size);
    const std::int64_t end = std::clamp<std::int64_t>(std::int64_t{from} + length, begin, size);
    return {static_cast<int>(begin), static_cast<int>(end - begin)};
}

void add(std::vector<Area> &damage, const Area &area, std::size_t first) {
    if (is_empty(area)) {
        return;
    }
    for (std::size_t i = first; i < damage.size(); i++) {
        const Area taken = intersection(area, damage[i]);
        if (is_empty(taken)) {
            continue;
        }
        // Add what is above, below and beside it.
        const int bottom = taken.y + taken.height, right = taken.x + taken.width;
        add(damage, {area.x, area.y, area.width, taken.y - area.y}, i + 1);
        add(damage, {area.x, bottom, area.width, area.y + area.height - bottom}, i + 1);
        add(damage, {area.x, taken.y, taken.x - area.x, taken.height}, i + 1);
        add(damage, {right, taken.y, area.x + area.width - right, taken.height}, i + 1);
        return;
    }
    damage.push_back(area);
}

} // namespace

void set_damage(std::vector<Area> &result, std::span<const Area> damage, int width, int height) {
    constexpr std::size_t most = 64;
    result.clear();
    int left = width, top = height, right = 0, bottom = 0;
    for (const Area &area : damage) {
        const auto [x, visible_width] = visible_part(area.x, area.width, width);
        const auto [y, visible_height] = visible_part(area.y, area.height, height);
        const Area visible{x, y, visible_width, visible_height};
        if (is_empty(visible)) {
            continue;
        }
        left = std::min(left, visible.x);
        top = std::min(top, visible.y);
        right = std::max(right, visible.x + visible.width);
        bottom = std::max(bottom, visible.y + visible.height);
        if (result.size() <= most) {
            add(result, visible, 0);
        }
    }
    if (result.size() > most) {
        result.assign(1, {left, top, right - left, bottom - top});
    }
}

} // namespace minnow::paint
