#include "paint/kernels.hpp"

#include <algorithm>
#include <cstdint>
#include <gtest/gtest.h>
#include <random>
#include <vector>

namespace minnow::paint {
namespace {

using Pixels = std::vector<std::uint32_t>;

unsigned part(std::uint32_t pixel, int shift) {
    return pixel >> shift & 255;
}
unsigned scaled(unsigned a, unsigned b) {
    return (a * b + 127) / 255;
}

// source * level + target * (1 - source alpha * level), each step rounded.
std::uint32_t over(std::uint32_t source, std::uint32_t target, unsigned level = 255) {
    const unsigned rest = 255 - scaled(source >> 24, level);
    std::uint32_t result = 0;
    for (const int shift : {24, 16, 8, 0}) {
        result =
            result << 8 | (scaled(part(source, shift), level) + scaled(part(target, shift), rest));
    }
    return result;
}

class KernelsTest : public testing::TestWithParam<const Kernels *> {
  protected:
    // A premultiplied color.
    std::uint32_t color() {
        const std::uint32_t alpha = random_() % 4 == 0 ? 255 : random_() % 256;
        std::uint32_t pixel = alpha;
        for (int i = 0; i < 3; i++) {
            pixel = pixel << 8 | static_cast<std::uint32_t>(random_() % (alpha + 1));
        }
        return pixel;
    }
    Pixels colors(std::size_t count) {
        Pixels result(count);
        std::ranges::generate(result, [&] { return color(); });
        return result;
    }
    std::vector<std::uint8_t> mask(std::size_t count) {
        std::vector<std::uint8_t> result(count);
        std::ranges::generate(result, [&] {
            const auto kind = random_() % 4;
            return static_cast<std::uint8_t>(kind == 0 ? 0 : kind == 1 ? 255 : random_() % 256);
        });
        return result;
    }

    const Kernels &kernels = *GetParam();
    std::mt19937 random_{1};
};

TEST_P(KernelsTest, ColorsBlendExactlyForAllValues) {
    // Every opacity on every brightness.
    for (std::uint32_t alpha = 0; alpha < 256; alpha++) {
        Pixels pixels, expected;
        const std::uint32_t source = alpha << 24 | alpha << 16 | alpha / 2 << 8;
        for (std::uint32_t value = 0; value < 256; value++) {
            pixels.push_back(0xff000000 | value * 0x010101);
            expected.push_back(over(source, pixels.back()));
        }
        kernels.blend_color(pixels.data(), 0, 256, 1, source);
        ASSERT_EQ(pixels, expected) << "alpha " << alpha;
    }
}

TEST_P(KernelsTest, BlendingStaysInsideOfItsBlock) {
    constexpr int stride = 60, height = 3, left = 5;
    for (int width = 0; width <= 40; width++) {
        const Pixels before = colors(stride * height), from = colors(stride * height);
        const auto masks = mask(stride * height);
        const std::uint32_t source = color();
        const auto check = [&](const char *name, const auto &draw, const auto &expected_at) {
            Pixels pixels = before, expected = before;
            draw(pixels.data() + left);
            for (int y = 0; y < height; y++) {
                for (int x = 0; x < width; x++) {
                    const auto i = static_cast<std::size_t>(y * stride + x);
                    expected[i + left] = expected_at(i, before[i + left]);
                }
            }
            EXPECT_EQ(pixels, expected) << name << ", width " << width;
        };
        check(
            "fill", [&](auto *to) { kernels.fill(to, stride, width, height, source); },
            [&](std::size_t, std::uint32_t) { return source; });
        check(
            "blend_color",
            [&](auto *to) { kernels.blend_color(to, stride, width, height, source); },
            [&](std::size_t, std::uint32_t target) { return over(source, target); });
        check(
            "blend_mask",
            [&](auto *to) {
                kernels.blend_mask(to, stride, masks.data(), stride, width, height, source);
            },
            [&](std::size_t i, std::uint32_t target) { return over(source, target, masks[i]); });
        check(
            "blend_mask with one row",
            [&](auto *to) {
                kernels.blend_mask(to, stride, masks.data(), 0, width, height, source);
            },
            [&](std::size_t i, std::uint32_t target) {
                return over(source, target, masks[i % stride]);
            });
        check(
            "blend_pixels",
            [&](auto *to) { kernels.blend_pixels(to, stride, from.data(), stride, width, height); },
            [&](std::size_t i, std::uint32_t target) { return over(from[i], target); });
        check(
            "blend_masked_pixels",
            [&](auto *to) {
                for (int y = 0; y < height; y++) {
                    kernels.blend_masked_pixels(to + y * stride, from.data() + y * stride,
                                                masks.data() + y * stride, width);
                }
            },
            [&](std::size_t i, std::uint32_t target) { return over(from[i], target, masks[i]); });
    }
}

TEST_P(KernelsTest, MasksCombine) {
    const auto a = mask(1000), b = mask(1000);
    const auto check = [&](const auto &kernel, const auto &expected) {
        auto result = a;
        kernel(result.data(), b.data(), 999);
        for (std::size_t i = 0; i < 999; i++) {
            ASSERT_EQ(result[i], expected(a[i], b[i])) << i;
        }
        EXPECT_EQ(result[999], a[999]);
    };
    check(kernels.multiply, [](unsigned x, unsigned y) { return scaled(x, y); });
    check(kernels.limit, [](unsigned x, unsigned y) { return std::min(x, y); });
    check(kernels.subtract, [](unsigned x, unsigned y) { return x > y ? x - y : 0; });
}

INSTANTIATE_TEST_SUITE_P(All, KernelsTest,
                         testing::Values(&kernels_portable(), &kernels_baseline(), &best_kernels()),
                         [](const auto &info) {
                             return std::string(info.param->name) + std::to_string(info.index);
                         });

} // namespace
} // namespace minnow::paint
