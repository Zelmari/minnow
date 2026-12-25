#pragma once

#include "base/error.hpp"

#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

// Pictures for tests of all parts: draw one, look at it, compare it.
//
//   test::Picture picture(200, 100);
//   ... draw into picture.pixels ...
//   EXPECT_TRUE(test::matches_picture("text/arabic", picture));
//
// The accepted pictures are in tests/pictures. To accept new ones, run the test
// with MINNOW_UPDATE_PICTURES=1, then look at them before you commit them.
namespace minnow::test {

struct Picture {
    Picture() = default;
    Picture(int the_width, int the_height, std::uint32_t color = 0)
        : width(the_width), height(the_height),
          pixels(static_cast<std::size_t>(the_width) * static_cast<std::size_t>(the_height),
                 color) {}

    std::uint32_t &at(int x, int y) {
        return pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                      static_cast<std::size_t>(x)];
    }
    std::uint32_t at(int x, int y) const { return const_cast<Picture *>(this)->at(x, y); }

    int width = 0, height = 0;
    std::vector<std::uint32_t> pixels; // premultiplied ARGB, without gaps
};

// Premultiplied colors survive a round trip unchanged.
Result<void> write_png(const std::string &path, const Picture &picture);
Result<Picture> read_png(const std::string &path);

// How far apart two pictures of the same size are, over all four channels.
struct Difference {
    int largest = 0;  // of 255
    int x = 0, y = 0; // where that is
    int pixels = 0;   // that differ by more than the given level
    double average = 0;
};
Difference difference(const Picture &a, const Picture &b, int more_than = 0);

struct Tolerance {
    int level = 1;  // channels may be this far apart
    int pixels = 0; // and this many pixels further
};

// Whether two pictures look the same. If not, the message says where, and both
// are saved together with a picture of the differences in the folder `failed`.
testing::AssertionResult same_picture(const std::string &name, const Picture &actual,
                                      const Picture &expected, Tolerance tolerance = {});

// The same with the accepted picture tests/pictures/NAME.png.
testing::AssertionResult matches_picture(const std::string &name, const Picture &actual,
                                         Tolerance tolerance = {});

} // namespace minnow::test
