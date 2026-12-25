#pragma once

#include <cstdint>

// How a picture of one size is placed into the space it is shown in.
namespace minnow::image {

enum class Fit : std::uint8_t {
    // A square of exactly the size asked for, with the picture in the middle.
    icon,
    // All of the picture, as large as fits. A size of 0 leaves that side free.
    contain,
    // Fills the size. What does not fit is cut off on both sides.
    cover,
};

// What to make, in real pixels.
struct Target {
    int width = 0, height = 0;
    Fit fit = Fit::contain;
    // The monitor's scale, for vector pictures shown at their own size.
    float scale = 1;
};

struct Placement {
    // Of the result. Small pictures come at their own size, because drawing
    // enlarges them just as well. Only icons are enlarged.
    int width = 0, height = 0;
    // Where the whole picture lies in the result. Parts outside are cut off.
    double x = 0, y = 0, picture_width = 0, picture_height = 0;
};

// Natural sizes must be above zero. The result stays within limits::image_side
// and limits::image_bytes.
Placement place(double natural_width, double natural_height, bool vector, const Target &target);

// A size on screen in real pixels.
int to_pixels(int size, float scale);

} // namespace minnow::image
