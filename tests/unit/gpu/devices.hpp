#pragma once

#include "gpu/gpu.hpp"
#include "support/picture.hpp"

#include <cstdlib>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace minnow::gpu {

inline paint::Pixels view(test::Picture &picture) {
    return {picture.pixels.data(), picture.width, picture.height, picture.width};
}
inline paint::Area whole(const test::Picture &picture) {
    return {0, 0, picture.width, picture.height};
}

// Runs every test with the driver's software renderer, which works everywhere. With
// MINNOW_TEST_GPU=1 they also run on the graphics card. That is not the default, so
// that tests never disturb what somebody does on this computer.
class GpuTest : public testing::TestWithParam<bool> {
  protected:
    void SetUp() override {
        // NOLINTNEXTLINE(concurrency-mt-unsafe)
        if (!GetParam() && std::getenv("MINNOW_TEST_GPU") == nullptr) {
            GTEST_SKIP() << "Set MINNOW_TEST_GPU=1 to use the graphics card";
        }
        gpu.emplace(*loop, Gpu::Options{
                               .module = module,
                               .device = {.software = GetParam(), .texture_limit = texture_limit}});
        use = gpu->use({Feature::shader, "test"});
        const auto opened = use.device();
        ASSERT_TRUE(opened) << opened.error().message;
        device = *opened;
    }

    // Calls `paint` with the canvas to change these areas of a picture.
    void draw(test::Picture &picture, std::span<const paint::Area> damage, const auto &paint) {
        const auto begun = device->canvas().begin(view(picture), damage);
        ASSERT_TRUE(begun) << begun.error().message;
        paint(device->canvas());
        const auto ended = device->canvas().end();
        EXPECT_TRUE(ended) << ended.error().message;
    }
    test::Picture draw(int width, int height, const auto &paint) {
        test::Picture picture(width, height);
        const paint::Area all = whole(picture);
        draw(picture, {&all, 1}, paint);
        return picture;
    }

    std::string module = MINNOW_BUILT_GPU_MODULE;
    std::size_t texture_limit = DeviceOptions{}.texture_limit;
    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    std::optional<Gpu> gpu;
    Gpu::Use use;
    Device *device = nullptr;
};

#define MINNOW_ON_EVERY_DEVICE(name)                                                               \
    INSTANTIATE_TEST_SUITE_P(Devices, name, testing::Bool(), [](const auto &info) {                \
        return std::string(info.param ? "software" : "card");                                      \
    })

} // namespace minnow::gpu
