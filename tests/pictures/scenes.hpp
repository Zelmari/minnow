#pragma once

#include "paint/canvas.hpp"

#include <span>

// Pictures that every Canvas must be able to draw. Each backend runs all of them
// and compares the result with the accepted picture, tests/pictures/paint/NAME.png.
namespace minnow::test {

struct Scene {
    const char *name;
    int width, height;
    // Covers everything with an opaque background first.
    void (*draw)(paint::Canvas &canvas);
};

std::span<const Scene> scenes();

} // namespace minnow::test
