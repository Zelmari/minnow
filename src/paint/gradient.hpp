#pragma once

#include "paint/canvas.hpp"
#include "paint/kernels.hpp"
#include "paint/shapes.hpp"

#include <vector>

namespace minnow::paint {

// The gradient of a fill with at least two stops, over a rectangle that is not
// empty. The result points into `parts`.
Gradient gradient_of(const Fill &fill, const Sides &sides, std::vector<GradientPart> &parts);

} // namespace minnow::paint
