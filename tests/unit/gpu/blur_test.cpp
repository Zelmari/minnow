#include "devices.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

namespace minnow::gpu {
namespace {

using namespace paint;
using test::Picture;

constexpr Color black{0, 0, 0}, white{255, 255, 255};
constexpr int width = 240, height = 160;

int red(std::uint32_t pixel) {
    return static_cast<int>(pixel >> 16 & 255);
}
// The share of a normal distribution below x.
double normal(double x) {
    return 0.5 * std::erfc(-x / std::numbers::sqrt2);
}

class BlurTest : public GpuTest {
  protected:
    static void background(Canvas &canvas) {
        canvas.clear({0, 0, width, height}, black);
        canvas.box({90, 60, 50, 30}, {}, {.kind = Fill::Kind::solid, .color = white});
    }
};

TEST_P(BlurTest, IsAGaussian) {
    for (const float deviation : {1.0F, 2.0F, 3.9F, 4.0F, 7.0F, 12.0F, 20.0F}) {
        const Picture picture = draw(width, height, [&](Canvas &canvas) {
            background(canvas);
            canvas.blur({0, 0, width, height}, {}, deviation);
        });
        double largest = 0, sum = 0;
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                const auto part = [&](double at, double from, double to) {
                    return normal((to - at) / deviation) - normal((from - at) / deviation);
                };
                const double expected = 255 * part(x + 0.5, 90, 140) * part(y + 0.5, 60, 90);
                largest = std::max(largest, std::abs(red(picture.at(x, y)) - expected));
                sum += red(picture.at(x, y));
            }
        }
        EXPECT_LT(largest, 5) << deviation;
        EXPECT_NEAR(sum / (255.0 * 50 * 30), 1, 0.02) << deviation;
    }
}

TEST_P(BlurTest, KeepsOneColor) {
    const Color color{17, 130, 201, 255};
    for (const float deviation : {0.0F, 0.6F, 3.0F, 30.0F, 5000.0F, NAN, -4.0F}) {
        const Picture picture = draw(width, height, [&](Canvas &canvas) {
            canvas.clear({0, 0, width, height}, color);
            canvas.blur({10.5F, 3, 200, 90}, {20, 20, 20, 20}, deviation);
        });
        EXPECT_TRUE(
            test::same_picture("gpu/blur-color", picture, Picture(width, height, 0xff1182c9)))
            << deviation;
    }
}

// A window that is transparent stays so, and nothing gets darker.
TEST_P(BlurTest, BlursTransparencyAsWell) {
    const Picture picture = draw(width, height, [&](Canvas &canvas) {
        canvas.clear({0, 0, width, height}, {0, 0, 0, 0});
        canvas.box({0, 0, width / 2.0F, height}, {}, {.kind = Fill::Kind::solid, .color = white});
        canvas.blur({0, 0, width, height}, {}, 8);
    });
    for (int x = 0; x < width; x++) {
        const std::uint32_t pixel = picture.at(x, 70);
        const double expected = 255 * normal((width / 2.0 - x - 0.5) / 8);
        EXPECT_NEAR(static_cast<int>(pixel >> 24), expected, 4) << x;
        EXPECT_NEAR(red(pixel), static_cast<int>(pixel >> 24), 1) << x;
    }
}

TEST_P(BlurTest, StaysInsideOfItsBox) {
    const Picture sharp = draw(width, height, background);
    const Picture picture = draw(width, height, [&](Canvas &canvas) {
        background(canvas);
        canvas.push_clip({0, 0, width, 100}, {});
        canvas.blur({85, 55, 30, 80}, {15, 0, 0, 0}, 5);
    });
    int changed = 0;
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            const bool outside = x < 85 || y < 55 || x >= 115 || y >= 100 || (x < 88 && y < 58);
            if (outside) {
                ASSERT_EQ(picture.at(x, y), sharp.at(x, y)) << x << "," << y;
            }
            changed += picture.at(x, y) != sharp.at(x, y) ? 1 : 0;
        }
    }
    EXPECT_GT(changed, 1000);
}

// What device.hpp says about damage is enough.
TEST_P(BlurTest, DependsOnlyOnItsReach) {
    for (const float deviation : {0.6F, 3.9F, 4.0F, 7.9F, 8.0F}) {
        const int reach = blur_reach(deviation);
        const Area damage{100 - reach, 70 - reach, 31 + 2 * reach, 23 + 2 * reach};
        const auto paint = [&](Canvas &canvas) {
            canvas.clear({0, 0, width, height}, {30, 160, 90});
            canvas.box({110, 80, 9, 9}, {}, {.kind = Fill::Kind::solid, .color = white});
            canvas.blur({100, 70, 31, 23}, {}, deviation);
        };
        const Picture complete = draw(width, height, paint);
        // Leaves something else around the damage.
        draw(width, height, [](Canvas &canvas) { canvas.clear({0, 0, width, height}, white); });
        Picture partly = complete;
        draw(partly, {&damage, 1}, paint);
        EXPECT_EQ(test::difference(partly, complete).largest, 0) << deviation;
    }
}

MINNOW_ON_EVERY_DEVICE(BlurTest);

} // namespace
} // namespace minnow::gpu
