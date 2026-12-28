#pragma once

#include "paint/canvas.hpp"
#include "paint/shapes.hpp"

#include <cstdint>

// Levels and colors with 8 bits, rounded the same way by all backends.
namespace minnow::paint {

// a * b / 255
inline unsigned scale(unsigned a, unsigned b) {
    return (a * b + 127) / 255;
}

inline std::uint32_t premultiplied(Color color, unsigned level = 255) {
    const unsigned alpha = scale(color.alpha, level);
    return alpha << 24 | scale(color.red, alpha) << 16 | scale(color.green, alpha) << 8 |
           scale(color.blue, alpha);
}

inline std::uint32_t faded(std::uint32_t color, unsigned level) {
    return scale(color >> 24, level) << 24 | scale(color >> 16 & 255, level) << 16 |
           scale(color >> 8 & 255, level) << 8 | scale(color & 255, level);
}

// From 0 to 1.
inline int to_level(float value) {
    return static_cast<int>(tame(value, 0, 1) * 255.0F + 0.5F);
}

} // namespace minnow::paint
