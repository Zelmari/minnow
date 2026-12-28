#pragma once

#include "paint/canvas.hpp"

#include <span>
#include <vector>

namespace minnow::paint {

// Replaces `result` with the same areas without overlaps, inside a picture of
// this size. A long list becomes one area around all of them.
void set_damage(std::vector<Area> &result, std::span<const Area> damage, int width, int height);

} // namespace minnow::paint
