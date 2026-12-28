#include "support/picture.hpp"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <unistd.h>

namespace minnow::test {
namespace {

TEST(Picture, SurvivesAFile) {
    // Every premultiplied brightness for every alpha.
    Picture picture(256, 256);
    for (int alpha = 0; alpha < 256; alpha++) {
        for (int value = 0; value <= alpha; value++) {
            picture.at(value, alpha) = static_cast<std::uint32_t>(alpha) << 24 |
                                       static_cast<std::uint32_t>(value) << 16 |
                                       static_cast<std::uint32_t>(alpha - value);
        }
    }
    // Another run of the tests may be at work at the same time.
    const std::string folder =
        testing::TempDir() + "minnow-picture-test-" + std::to_string(getpid());
    const std::string path = folder + "/picture.png";
    ASSERT_TRUE(write_png(path, picture));
    const auto read = read_png(path);
    ASSERT_TRUE(read) << read.error().message;
    EXPECT_EQ(read->width, 256);
    EXPECT_EQ(read->pixels, picture.pixels);

    std::ofstream(path) << "not a picture";
    EXPECT_FALSE(read_png(path));
    std::filesystem::remove_all(folder);
    EXPECT_FALSE(read_png(path));
}

TEST(Picture, DifferencesAreFound) {
    const Picture gray(20, 10, 0xff808080);
    Picture other = gray;
    other.at(7, 3) = 0xff80857f;
    other.at(9, 9) = 0xfe808080;
    const Difference found = difference(gray, other, 1);
    EXPECT_EQ(found.largest, 5);
    EXPECT_EQ(found.x, 7);
    EXPECT_EQ(found.y, 3);
    EXPECT_EQ(found.pixels, 1);
    EXPECT_TRUE(same_picture("test/same", gray, gray, {0, 0}));
    EXPECT_TRUE(same_picture("test/near", gray, other, {5, 0}));
    EXPECT_TRUE(same_picture("test/one-pixel", gray, other, {1, 1}));
    EXPECT_FALSE(same_picture("test/different", gray, other, {4, 0}));
    EXPECT_FALSE(same_picture("test/size", gray, Picture(10, 20, 0xff808080), {255, 1000}));
    EXPECT_FALSE(matches_picture("test/missing", gray));
}

} // namespace
} // namespace minnow::test
