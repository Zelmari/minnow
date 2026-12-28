#include "devices.hpp"
#include "paint/raster.hpp"
#include "pictures/scenes.hpp"

#include <algorithm>
#include <dlfcn.h>
#include <string>
#include <vector>

namespace minnow::gpu {
namespace {

using namespace paint;
using test::Picture;

constexpr Color white{255, 255, 255}, blue{40, 90, 200};

Picture draw_on_cpu(int width, int height, const auto &paint) {
    Picture picture(width, height);
    Raster raster;
    raster.begin(view(picture));
    paint(raster);
    raster.end();
    return picture;
}

class CanvasTest : public GpuTest {
  protected:
    using GpuTest::draw;
    Picture draw(const test::Scene &scene) { return draw(scene.width, scene.height, scene.draw); }
};

// Both round to whole levels after each drawing. Where a value is almost between two
// levels they may choose differently, and a few layers later that can be two levels.
TEST_P(CanvasTest, DrawsLikeRaster) {
    for (const test::Scene &scene : test::scenes()) {
        EXPECT_TRUE(test::same_picture(std::string("gpu/") + scene.name, draw(scene),
                                       draw_on_cpu(scene.width, scene.height, scene.draw), {2, 0}));
    }
}

TEST_P(CanvasTest, ChangesOnlyTheDamage) {
    constexpr std::uint32_t untouched = 0xff123456;
    for (const test::Scene &scene : test::scenes()) {
        const Picture complete = draw(scene);
        const int width = scene.width, height = scene.height;
        const std::vector<Area> damage = {
            {width / 5, 3, 1, height - 7},
            {width / 3, height / 4, width / 4 + 1, height / 3},
            {-5, height / 3 * 2 + 1, width / 3, height},
            {width - 9, height - 4, 100, 100},
        };
        Picture partly(width, height, untouched);
        draw(partly, damage, scene.draw);
        int wrong = 0;
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                const bool damaged = std::ranges::any_of(damage, [&](const Area &area) {
                    return x >= area.x && y >= area.y && x < area.x + area.width &&
                           y < area.y + area.height;
                });
                wrong += partly.at(x, y) != (damaged ? complete.at(x, y) : untouched) ? 1 : 0;
            }
        }
        EXPECT_EQ(wrong, 0) << scene.name;
    }
}

TEST_P(CanvasTest, DrawsNothingWithoutDamage) {
    Picture picture(20, 20, 0xff123456);
    draw(picture, {}, [](paint::Canvas &canvas) {
        canvas.clear({0, 0, 20, 20}, white);
        canvas.push_opacity({0, 0, 20, 20}, 0.5F);
        canvas.box({0, 0, 20, 20}, {}, {.kind = Fill::Kind::solid, .color = blue});
        canvas.pop();
    });
    EXPECT_EQ(picture.pixels, Picture(20, 20, 0xff123456).pixels);
}

// More than the shader has room for.
TEST_P(CanvasTest, TakesAnyNumberOfClips) {
    const auto paint = [](paint::Canvas &canvas) {
        canvas.clear({0, 0, 120, 120}, white);
        for (int i = 0; i < 25; i++) {
            const auto inset = static_cast<float>(i) * 1.6F;
            canvas.push_clip({inset, inset / 2, 119.5F - inset * 1.5F, 120 - inset}, {30, 9, 25});
            canvas.box({0, 0, 120, 120}, {},
                       {.kind = Fill::Kind::solid,
                        .color = {static_cast<std::uint8_t>(i * 10), 90, 200, 120}});
        }
    };
    EXPECT_TRUE(test::same_picture("gpu/many-clips", draw(120, 120, paint),
                                   draw_on_cpu(120, 120, paint), {3, 0}));
}

TEST_P(CanvasTest, TellsWhatIsVisible) {
    Picture picture(100, 50);
    const std::vector<Area> damage = {{10, 5, 10, 10}, {60, 20, 200, 10}};
    draw(picture, damage, [](Canvas &canvas) {
        EXPECT_EQ(canvas.visible(), (Area{10, 5, 90, 25}));
        canvas.push_clip({0, 0, 30.5F, 12}, {});
        EXPECT_EQ(canvas.visible(), (Area{10, 5, 10, 7}));
        canvas.push_opacity({12, 0, 50, 50}, 0.5F);
        EXPECT_EQ(canvas.visible(), (Area{12, 5, 8, 7}));
        canvas.pop();
        canvas.pop();
        EXPECT_EQ(canvas.visible(), (Area{10, 5, 90, 25}));
    });
    EXPECT_EQ(device->canvas().visible().width, 0) << "outside of a frame";
}

TEST_P(CanvasTest, LeavesGapsBetweenRowsAlone) {
    std::vector<std::uint32_t> memory(std::size_t{13} * 10, 7);
    const Area all{0, 0, 10, 10};
    ASSERT_TRUE(device->canvas().begin({memory.data(), 10, 10, 13}, {&all, 1}));
    device->canvas().clear(all, blue);
    ASSERT_TRUE(device->canvas().end());
    for (std::size_t i = 0; i < memory.size(); i++) {
        ASSERT_EQ(memory[i], i % 13 < 10 ? 0xff285ac8U : 7U) << i;
    }
}

TEST_P(CanvasTest, RefusesTargetsItCannotDrawInto) {
    std::vector<std::uint32_t> memory(100);
    const Area all{0, 0, 10, 10};
    for (const Pixels &target : std::vector<Pixels>{{},
                                                    {nullptr, 10, 10, 10},
                                                    {memory.data(), 0, 10, 10},
                                                    {memory.data(), 10, -1, 10},
                                                    {memory.data(), 10, 10, 9},
                                                    {memory.data(), 1 << 20, 1, 1 << 20}}) {
        EXPECT_FALSE(device->canvas().begin(target, {&all, 1}));
    }
    // Drawing without a target does nothing, and later frames are not affected.
    device->canvas().clear(all, blue);
    device->canvas().push_opacity({0, 0, 10, 10}, 0.5F);
    device->canvas().pop();
    device->canvas().pop();
    EXPECT_TRUE(device->canvas().end());
    EXPECT_EQ(draw(4, 4, [&](paint::Canvas &canvas) { canvas.clear(all, blue); }).at(3, 3),
              0xff285ac8U);
}

// Such as when a window is hidden while it is painted.
TEST_P(CanvasTest, AFrameCanBeGivenUp) {
    const Area all{0, 0, 20, 20};
    for (const bool trim : {false, true}) {
        Picture picture(20, 20, 0xff123456);
        ASSERT_TRUE(device->canvas().begin(view(picture), {&all, 1}));
        device->canvas().push_opacity({0, 0, 20, 20}, 0.5F);
        device->canvas().clear(all, white);
        if (trim) {
            device->trim();
        } else {
            device->canvas().cancel();
        }
        device->canvas().push_opacity({0, 0, 20, 20}, 0.5F);
        device->canvas().clear(all, white);
        device->canvas().blur({0, 0, 20, 20}, {}, 3);
        device->canvas().pop();
        device->canvas().pop();
        EXPECT_EQ(picture.pixels, Picture(20, 20, 0xff123456).pixels);
        draw(picture, {&all, 1}, [&](Canvas &canvas) { canvas.clear(all, blue); });
        EXPECT_EQ(picture.pixels, Picture(20, 20, 0xff285ac8).pixels);
    }
}

// OpenGL remembers its errors until somebody asks for them.
TEST_P(CanvasTest, ErrorsBelongToTheirFrame) {
    // This program does not link to the driver. The module has loaded it.
    void *library = dlopen("libGLESv2.so.2", RTLD_NOW | RTLD_NOLOAD);
    ASSERT_NE(library, nullptr);
    const auto enable = reinterpret_cast<void (*)(unsigned)>(dlsym(library, "glEnable"));
    dlclose(library);
    constexpr unsigned unknown = 12345;
    enable(unknown);
    const Area all{0, 0, 20, 20};
    EXPECT_EQ(draw(20, 20, [&](Canvas &canvas) { canvas.clear(all, blue); }).at(3, 3), 0xff285ac8U);
    Picture picture(20, 20);
    ASSERT_TRUE(device->canvas().begin(view(picture), {&all, 1}));
    enable(unknown);
    EXPECT_FALSE(device->canvas().end());
}

MINNOW_ON_EVERY_DEVICE(CanvasTest);

} // namespace
} // namespace minnow::gpu
