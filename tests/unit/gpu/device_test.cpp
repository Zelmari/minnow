#include "devices.hpp"
#include "gpu/module/egl.hpp"
#include "paint/raster.hpp"
#include "pictures/scenes.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <linux/dma-buf.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace minnow::gpu {
namespace {

using namespace paint;
using test::Picture;

Image image_of(const Picture &picture, std::uint64_t id) {
    return {picture.pixels.data(), picture.width, picture.height, picture.width, id};
}

class DeviceTest : public GpuTest {
  protected:
    // What an image looks like in its own size.
    Picture show(const Image &image) {
        return draw(image.width, image.height, [&](Canvas &canvas) {
            canvas.image(image,
                         {0, 0, static_cast<float>(image.width), static_cast<float>(image.height)},
                         {}, 1, nullptr);
        });
    }
    // The same for a picture in graphics memory.
    Picture show(const gpu::Picture &picture) {
        return draw(picture.width(), picture.height(), [&](Canvas &canvas) {
            canvas.picture(
                picture,
                {0, 0, static_cast<float>(picture.width()), static_cast<float>(picture.height())},
                {}, 1);
        });
    }
};

TEST_P(DeviceTest, KeepsCopiesOfImagesAndGlyphs) {
    const Picture red(30, 20, 0xffff0000), blue(30, 20, 0xff0000ff);
    EXPECT_EQ(show(image_of(red, 5)).pixels, red.pixels);
    EXPECT_EQ(show(image_of(blue, 5)).pixels, red.pixels) << "copied it again";
    EXPECT_EQ(show(image_of(blue, 6)).pixels, blue.pixels);
    // What has no name is never kept.
    EXPECT_EQ(show(image_of(red, 0)).pixels, red.pixels);
    EXPECT_EQ(show(image_of(blue, 0)).pixels, blue.pixels);
    // Another size cannot be the same image.
    const Picture larger(31, 20, 0xff00ff00);
    EXPECT_EQ(show(image_of(larger, 5)).pixels, larger.pixels);

    // Glyphs have names of their own.
    const std::vector<std::uint8_t> coverage(30 * 20, 128);
    const GlyphImage plain{coverage.data(), 30, 20, 30, false, 5};
    const GlyphImage emoji{
        reinterpret_cast<const std::uint8_t *>(blue.pixels.data()), 30, 20, 120, true, 5};
    const std::array<PlacedGlyph, 2> glyphs = {{{&plain, 0, 0}, {&emoji, 30, 0}}};
    const Picture both =
        draw(60, 20, [&](Canvas &canvas) { canvas.glyphs(glyphs, {255, 255, 255}); });
    EXPECT_EQ(both.at(3, 3), 0x80808080U);
    EXPECT_EQ(both.at(33, 3), 0xff0000ffU);

    device->trim();
    EXPECT_EQ(show(image_of(blue, 5)).pixels, blue.pixels) << "still there after trim()";
}

class SmallDeviceTest : public DeviceTest {
  protected:
    SmallDeviceTest() { texture_limit = std::size_t{2} << 20; }
};

TEST_P(SmallDeviceTest, KeepsToTheLimit) {
    std::vector<Picture> pictures;
    for (int i = 0; i < 60; i++) {
        // Some share a texture, some have their own.
        const int side = i % 3 == 0 ? 200 : 40 + i;
        pictures.emplace_back(side, side, 0xff000000 | static_cast<std::uint32_t>(i) * 263'000);
    }
    const auto paint = [&](paint::Canvas &canvas) {
        canvas.clear({0, 0, 300, 180}, {0, 0, 0});
        for (std::size_t i = 0; i < pictures.size(); i++) {
            const Rect place{static_cast<float>(i % 10) * 30, static_cast<float>(i / 10) * 30, 28,
                             28};
            canvas.image(image_of(pictures[i], i + 1), place, {}, 1, nullptr);
        }
    };
    // All of them together need about 5 MiB, and are right nevertheless.
    Picture expected(300, 180);
    Raster raster;
    raster.begin(view(expected));
    paint(raster);
    raster.end();
    for (int round = 0; round < 3; round++) {
        EXPECT_TRUE(test::same_picture("gpu/many-images", draw(300, 180, paint), expected));
        EXPECT_LE(device->memory(), texture_limit + 300 * 180 * 4);
    }
    // What is used again and again stays, whatever else comes and goes.
    const Picture red(30, 20, 0xffff0000), other(30, 20, 0xff00ff00);
    show(image_of(red, 1000));
    for (std::size_t i = 0; i < pictures.size(); i++) {
        show(image_of(pictures[i], 2000 + i));
        ASSERT_EQ(show(image_of(other, 1000)).pixels, red.pixels) << i;
    }
    device->trim();
    EXPECT_EQ(device->memory(), 0U);
}

// The sanitizer would look for the type of the device in this program, but only the
// module has it.
[[gnu::no_sanitize("vptr")]] void pretend_reset(Device &device) {
    static_cast<GlDevice &>(device).reset_status = []() -> GLenum {
        return GL_GUILTY_CONTEXT_RESET_EXT;
    };
}

TEST_P(DeviceTest, SurvivesALostGpu) {
    auto shader = device->compile("vec4 color(vec2 p) { return vec4(1); }", "wave.glsl");
    ASSERT_TRUE(shader);
    EXPECT_EQ(device->objects(), 1);
    int heard = 0;
    const auto listener = gpu->on_lost.listen([&](const Error &) {
        heard++;
        shader->reset();
        use = {};
    });
    pretend_reset(*device);
    Picture picture(20, 20);
    const Area all = whole(picture);
    for (int i = 0; i < 2; i++) {
        ASSERT_TRUE(device->canvas().begin(view(picture), {&all, 1}));
        device->canvas().shader({0, 0, 20, 20}, {}, **shader, {}, 1);
        device->canvas().blur({0, 0, 20, 20}, {}, 3);
        const auto ended = device->canvas().end();
        ASSERT_FALSE(ended);
        EXPECT_EQ(ended.error().message, "The graphics driver has reset the GPU");
        EXPECT_TRUE(device->lost());
    }
    gpu->check();
    loop->turn(std::chrono::seconds(20));
    EXPECT_EQ(heard, 1);
    EXPECT_FALSE(gpu->loaded());

    use = gpu->use({Feature::blur});
    const auto again = use.device();
    ASSERT_TRUE(again) << again.error().message;
    device = *again;
    EXPECT_EQ(show(image_of(picture, 1)).pixels, picture.pixels);
}

TEST_P(DeviceTest, SaysWhenItCannotShare) {
    for (const auto &[width, height] : {std::pair{0, 10}, {10, 0}, {-3, 5}}) {
        EXPECT_FALSE(device->create(width, height, argb8888, {}));
    }
    if (GetParam()) {
        const auto picture = device->create(10, 10, argb8888, {});
        ASSERT_FALSE(picture);
        EXPECT_EQ(picture.error().message,
                  "This graphics driver cannot share pictures with other programs");
    } else {
        EXPECT_FALSE(device->create(10, 10, 12345, {}));
        EXPECT_FALSE(device->create(1 << 20, 1 << 20, argb8888, {}));
        const std::array<std::uint64_t, 1> unknown = {0x00fffffffffffff0};
        EXPECT_FALSE(device->create(10, 10, argb8888, unknown));
    }
    EXPECT_EQ(device->objects(), 0);
}

// Only drivers of graphics cards can do that by themselves.
class SharedPictureTest : public DeviceTest {
  protected:
    void SetUp() override {
        if (GetParam()) {
            if (access("/dev/udmabuf", R_OK | W_OK) != 0) {
                GTEST_SKIP() << "There is no /dev/udmabuf that may be used";
            }
            module = MINNOW_SOFTWARE_GPU;
        }
        DeviceTest::SetUp();
    }
    std::unique_ptr<gpu::Picture> create(std::vector<std::uint64_t> modifiers) {
        auto created = device->create(width, height, argb8888, modifiers);
        EXPECT_TRUE(created) << created.error().message;
        return created ? std::move(*created) : nullptr;
    }
    void draw_into(gpu::Picture &picture, std::span<const Area> damage, const auto &paint) {
        const auto begun = device->canvas().begin(picture, damage);
        ASSERT_TRUE(begun) << begun.error().message;
        paint(device->canvas());
        const auto ended = device->canvas().end();
        EXPECT_TRUE(ended) << ended.error().message;
    }

    const test::Scene &scene = *std::ranges::find_if(test::scenes(), [](const test::Scene &scene) {
        return scene.name == std::string("popup");
    });
    const int width = scene.width, height = scene.height;
    const Area all{0, 0, width, height};
    // A Radeon 8060S sometimes leaves out two pixels, see docs/architecture.md.
    static constexpr test::Tolerance nearly_exact{0, 4};
};

TEST_P(SharedPictureTest, ShowsWhatWasDrawn) {
    const Picture expected = draw(width, height, scene.draw);
    for (const std::vector<std::uint64_t> &modifiers :
         {std::vector<std::uint64_t>{}, {any_modifier}, {0}, {any_modifier, 0}}) {
        const auto picture = create(modifiers);
        ASSERT_TRUE(picture);
        draw_into(*picture, {&all, 1}, scene.draw);
        EXPECT_TRUE(test::same_picture("gpu/shared", show(*picture), expected, nearly_exact));
        const auto dmabuf = picture->share();
        ASSERT_TRUE(dmabuf) << dmabuf.error().message;
        EXPECT_EQ(dmabuf->width, width);
        EXPECT_EQ(dmabuf->height, height);
        EXPECT_EQ(dmabuf->format, argb8888);
        EXPECT_GE(dmabuf->plane_count, 1);
    }
    EXPECT_EQ(device->objects(), 0);
}

// As another program sees it.
TEST_P(SharedPictureTest, CanBeReadByOthers) {
    const auto picture = create({0}); // rows of pixels
    ASSERT_TRUE(picture);
    draw_into(*picture, {&all, 1}, scene.draw);
    const auto dmabuf = picture->share();
    ASSERT_TRUE(dmabuf);
    EXPECT_EQ(dmabuf->modifier, 0U);
    ASSERT_EQ(dmabuf->plane_count, 1);
    const auto &plane = dmabuf->planes[0];
    const std::size_t size = plane.offset + std::size_t{plane.stride} * scene.height;
    void *memory = mmap(nullptr, size, PROT_READ, MAP_SHARED, plane.fd.get(), 0);
    if (memory == MAP_FAILED) {
        GTEST_SKIP() << "This driver does not let programs read the memory";
    }
    // Waits for the GPU, as the compositor does.
    dma_buf_sync sync{.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
    EXPECT_EQ(ioctl(plane.fd.get(), DMA_BUF_IOCTL_SYNC, &sync), 0);
    Picture seen(width, height);
    for (int y = 0; y < height; y++) {
        const auto *row = reinterpret_cast<const std::uint32_t *>(
            static_cast<const std::byte *>(memory) + plane.offset + std::size_t{plane.stride} * y);
        std::copy_n(row, width, &seen.at(0, y));
    }
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
    ioctl(plane.fd.get(), DMA_BUF_IOCTL_SYNC, &sync);
    munmap(memory, size);
    EXPECT_TRUE(
        test::same_picture("gpu/read", seen, draw(width, height, scene.draw), nearly_exact));
}

TEST_P(SharedPictureTest, TakesTheRestFromAnotherPicture) {
    const Picture expected = draw(width, height, scene.draw);
    const auto first = create({}), second = create({});
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    draw_into(*first, {&all, 1}, scene.draw);
    draw_into(*second, {&all, 1}, [&](Canvas &canvas) { canvas.clear(all, {255, 0, 0}); });
    const Area drawn{10, 20, 50, 30};
    const std::vector<Area> copied = {
        {0, 0, width, 20}, {0, 20, 10, 30}, {60, 20, width - 60, 30}, {0, 50, width, height - 50}};
    draw_into(*second, {&drawn, 1}, [&](Canvas &canvas) {
        canvas.copy(*first, copied);
        scene.draw(canvas);
    });
    EXPECT_TRUE(test::same_picture("gpu/copied", show(*second), expected, nearly_exact));
}

TEST_P(SharedPictureTest, CanBeMadeWhileAnotherIsDrawn) {
    const auto first = create({});
    ASSERT_TRUE(first);
    draw_into(*first, {&all, 1}, [&](Canvas &canvas) { canvas.clear(all, {255, 0, 0}); });
    draw_into(*first, {&all, 1}, [&](Canvas &canvas) {
        const auto second = create({});
        EXPECT_TRUE(second);
        canvas.clear(all, {0, 255, 0});
        EXPECT_FALSE(device->create(1 << 20, 1 << 20, argb8888, {}));
        canvas.clear({0, 0, 5, 5}, {0, 0, 255});
    });
    const Picture seen = show(*first);
    EXPECT_EQ(seen.at(0, 0), 0xff0000ff);
    EXPECT_EQ(seen.at(5, 5), 0xff00ff00);
}

std::ptrdiff_t open_files() {
    namespace fs = std::filesystem;
    return std::distance(fs::directory_iterator("/proc/self/fd"), fs::directory_iterator());
}

int private_kib() {
    std::ifstream file("/proc/self/smaps_rollup");
    int sum = 0, kib = 0;
    for (std::string word; file >> word;) {
        if (word == "Private_Dirty:" && file >> kib) {
            sum += kib;
        }
    }
    return sum;
}

TEST_P(DeviceTest, ManyLoadsLeaveNothingBehind) {
    use = {};
    gpu.emplace(*loop, Gpu::Options{.module = MINNOW_BUILT_GPU_MODULE,
                                    .quiet = std::chrono::seconds(0),
                                    .device = {.software = GetParam()}});
    std::ptrdiff_t files = 0;
    int memory = 0;
    for (int i = 0; i < 60; i++) {
        use = gpu->use({Feature::shader, "test"});
        const auto opened = use.device();
        ASSERT_TRUE(opened) << i << ": " << opened.error().message;
        device = *opened;
        {
            const auto shader = device->compile("vec4 color(vec2 at) { return vec4(1); }", "white");
            ASSERT_TRUE(shader) << shader.error().message;
            draw(100, 100, [&](Canvas &canvas) {
                canvas.shader({0, 0, 90, 90}, {}, **shader, {}, 1);
                canvas.blur({0, 0, 90, 90}, {}, 5);
            });
        }
        use = {};
        while (gpu->loaded()) {
            loop->turn(std::chrono::seconds(1));
        }
        if (i == 19) { // From the 16th time on, the module stays.
            files = open_files();
            memory = private_kib();
        }
    }
    EXPECT_EQ(open_files(), files);
#ifdef __SANITIZE_ADDRESS__
    constexpr bool keeps_what_was_freed = true;
#else
    constexpr bool keeps_what_was_freed = false;
#endif
    if (!keeps_what_was_freed) {
        EXPECT_LT(private_kib(), memory + 2000);
    }
}

// Before that, each load must not cost more either. Mesa leaves a piece of memory behind
// each time, which must stay small.
TEST_P(DeviceTest, LoadsAgainAtNoCost) {
#ifdef __SANITIZE_ADDRESS__
    GTEST_SKIP() << "The sanitizer keeps memory that was freed";
#endif
    use = {};
    gpu.emplace(*loop, Gpu::Options{.module = MINNOW_BUILT_GPU_MODULE,
                                    .quiet = std::chrono::seconds(0),
                                    .device = {.software = GetParam()}});
    int memory = 0;
    for (int i = 0; i < 6; i++) {
        use = gpu->use({Feature::shader, "test"});
        const auto opened = use.device();
        ASSERT_TRUE(opened) << i << ": " << opened.error().message;
        device = *opened;
        {
            const auto shader = device->compile("vec4 color(vec2 at) { return vec4(1); }", "white");
            ASSERT_TRUE(shader) << shader.error().message;
            draw(100, 100, [&](Canvas &canvas) {
                canvas.shader({0, 0, 90, 90}, {}, **shader, {}, 1);
                canvas.blur({0, 0, 90, 90}, {}, 5);
            });
        }
        use = {};
        while (gpu->loaded()) {
            loop->turn(std::chrono::seconds(1));
        }
        if (i == 0) {
            memory = private_kib();
        }
    }
    EXPECT_LT(private_kib(), memory + 1000);
}

// Huge pages make programs such as games faster. What Minnow does to keep the driver
// small must not be passed on to the programs it starts.
TEST_P(DeviceTest, ProgramsStartedLaterHaveHugePages) {
    if (!std::filesystem::exists("/sys/kernel/mm/transparent_hugepage")) {
        GTEST_SKIP() << "This system has no huge pages";
    }
    const auto shader = device->compile("vec4 color(vec2 at) { return vec4(1); }", "white");
    ASSERT_TRUE(shader) << shader.error().message;
    draw(100, 100, [&](Canvas &canvas) {
        canvas.shader({0, 0, 90, 90}, {}, **shader, {}, 1);
        canvas.blur({0, 0, 90, 90}, {}, 5);
    });
    FILE *const program = popen("exec grep THP_enabled /proc/self/status", "r");
    ASSERT_NE(program, nullptr);
    std::array<char, 100> line{};
    const bool read = std::fgets(line.data(), line.size(), program) != nullptr;
    pclose(program);
    ASSERT_TRUE(read);
    EXPECT_STREQ(line.data(), "THP_enabled:\t1\n");
}

MINNOW_ON_EVERY_DEVICE(DeviceTest);
MINNOW_ON_EVERY_DEVICE(SmallDeviceTest);
MINNOW_ON_EVERY_DEVICE(SharedPictureTest);

} // namespace
} // namespace minnow::gpu
