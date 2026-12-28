// Windows with a GPU that is only pretended, see fake_module.cpp, in a compositor
// that knows which pictures it gets.
#include "fake_module.hpp"
#include "gpu/live_window.hpp"
#include "gpu/window.hpp"
#include "unit/wayland/fixture.hpp"

#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <random>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace minnow::gpu {
namespace {

using namespace std::chrono_literals;
using wayland::Area, wayland::Damage, wayland::Frame, wayland::LayerWindow, wayland::Size;

const Reason wave{Feature::shader, "bar.lua:12"};

// Where the owner shows another window.
constexpr Area place{2, 2, 20, 26};

// Draws its picture with the GPU if it can.
class Owner final : public wayland::Owner {
  public:
    void paint(const Frame &frame) override {
        gpu::Canvas *canvas = buffers->canvas();
        with_gpu = canvas != nullptr;
        if (canvas == nullptr) {
            ASSERT_NE(frame.pixels, nullptr);
            wayland::Owner::paint(frame);
            return;
        }
        ASSERT_EQ(frame.pixels, nullptr);
        ++painted;
        repainted = frame.repaint;
        const paint::Rect all{0, 0, static_cast<float>(size.width),
                              static_cast<float>(size.height)};
        canvas->image({picture.data(), size.width, size.height, size.width}, all, {}, 1, nullptr);
        if (!source.empty()) {
            const auto shader = buffers->shader(source, "wave.glsl");
            mistake = shader ? "" : shader.error().message;
            if (shader) {
                canvas->shader({0, 0, 4, 4}, {}, **shader, {}, 1);
            }
        }
        if (const Picture *other = live != nullptr ? live->picture() : nullptr) {
            canvas->picture(*other,
                            {static_cast<float>(place.x), static_cast<float>(place.y),
                             static_cast<float>(place.width), static_cast<float>(place.height)},
                            {}, 1);
        }
        if (on_paint) {
            on_paint();
        }
    }

    WindowBuffers *buffers = nullptr;
    LiveWindow *live = nullptr;
    bool with_gpu = false;
    std::string source, mistake;
};

class GpuWindowTest : public wayland::WaylandTest {
  protected:
    void SetUp() override {
        WaylandTest::SetUp();
        begin();
    }
    void TearDown() override {
        sharing.reset();
        gpu.reset();
        if (connection && !lost) {
            settle();
            EXPECT_EQ(compositor->dmabufs.alive, 0) << "a picture was left behind";
        }
        WaylandTest::TearDown();
    }
    void begin(Gpu::Options options = {.module = FAKE_MODULE, .quiet = 1h}) {
        sharing.reset();
        gpu.emplace(*loop, std::move(options));
        sharing.emplace(*connection, *gpu);
    }

    // Lets time pass until the driver is gone. This says how much it took.
    Loop::Duration until_unloaded() {
        const auto started = Loop::Clock::now();
        Loop::Duration skipped{};
        while (gpu->loaded() && skipped < 1min) {
            loop->skip(200ms);
            skipped += 200ms;
            settle();
        }
        EXPECT_FALSE(gpu->loaded());
        return skipped + (Loop::Clock::now() - started);
    }

    std::unique_ptr<LayerWindow> show(Owner &owner, LayerWindow::Options options = bar()) {
        auto window = std::make_unique<LayerWindow>(*connection, owner, std::move(options));
        owner.window = window.get();
        auto buffers = std::make_unique<WindowBuffers>(*sharing, wave);
        owner.buffers = buffers.get();
        window->set_buffers(std::move(buffers));
        const auto shown = window->show();
        EXPECT_TRUE(shown) << shown.error().message;
        settle();
        return window;
    }
    test::Surface &surface(std::size_t index = 0) { return *compositor->window(index); }
    static FakeModule &fake() {
        void *library = dlopen(FAKE_MODULE, RTLD_NOW | RTLD_NOLOAD);
        if (library == nullptr) {
            throw std::runtime_error("the module is not loaded");
        }
        auto *find = reinterpret_cast<FakeModuleFunction *>(dlsym(library, "fake_module"));
        dlclose(library);
        return *find();
    }
    static bool shows(const test::Surface &surface, const Owner &owner) {
        return surface.content == owner.picture;
    }
    // Shows what the owner drew after each of many changes.
    void draw_a_lot(Owner &owner) {
        for (int i = 0; i < 12; i++) {
            const Area area{i * 37 % 200, i % 20, 5 + i, 7};
            owner.draw(area, 0xff000000 | static_cast<std::uint32_t>(i) * 1'234'567);
            settle();
            expect_picture(surface(), owner);
        }
    }
    static constexpr Area whole{0, 0, 1920, 30};

    std::optional<Gpu> gpu;
    std::optional<Sharing> sharing;
};

TEST_F(GpuWindowTest, DrawsIntoPicturesOfTheGpu) {
    compositor->dmabufs.device = 0xe280;
    begin();
    Owner owner;
    EXPECT_FALSE(gpu->loaded());
    const auto window = show(owner);
    EXPECT_TRUE(gpu->loaded());
    EXPECT_EQ(explain(gpu->reasons()), "a shader (bar.lua:12)");
    EXPECT_EQ(fake().card, 0xe280U) << "not the one of the compositor";
    EXPECT_TRUE(owner.with_gpu);
    EXPECT_EQ(compositor->dmabufs.accepted, 1);
    expect_picture(surface(), owner);

    owner.draw({10, 5, 20, 10}, 0xffffffff);
    settle();
    expect_picture(surface(), owner);
    EXPECT_EQ(surface().damage, (std::vector<Area>{{10, 5, 20, 10}}));
    EXPECT_FALSE(owner.repainted.contains({0, 0, 1, 1}));
    draw_a_lot(owner);
    EXPECT_FALSE(owner.repainted.contains({1900, 0, 1, 1}));
    EXPECT_EQ(compositor->dmabufs.accepted, 2) << "two are enough";
    EXPECT_EQ(fake().pictures, 2);
    window->hide();
    settle();
    EXPECT_EQ(fake().pictures, 0);
    EXPECT_EQ(compositor->dmabufs.alive, 0);
}

TEST_F(GpuWindowTest, OnePictureIsEnoughIfTheCompositorCopies) {
    compositor->release = test::Compositor::Release::at_once;
    Owner owner;
    const auto window = show(owner);
    draw_a_lot(owner);
    EXPECT_EQ(fake().pictures, 1);
}

TEST_F(GpuWindowTest, TakesNewSizes) {
    Owner owner;
    const auto window = show(owner);
    for (const Size size : {Size{640, 30}, {641, 31}, {1920, 30}, {5, 5}}) {
        surface().configure(size);
        settle();
        EXPECT_EQ(surface().pixels, size);
        expect_picture(surface(), owner);
        EXPECT_EQ(compositor->dmabufs.alive, 1);
        EXPECT_EQ(fake().pictures, 1);
        owner.draw({1, 1, 2, 2}, 0xff00ff00);
        settle();
        EXPECT_EQ(compositor->dmabufs.alive, 2);
    }
}

// More room for a shadow comes with the next picture, which has to wait for the
// compositor to agree to its size. Until then nothing else may reach it.
TEST_F(GpuWindowTest, TakesNewRoomAroundTheContent) {
    Owner owner;
    auto options = bar();
    options.margins = {.top = 20, .left = 20};
    options.anchors.right = false;
    options.size = {200, 30};
    const auto window = show(owner, options);
    for (const int room : {7, 20, 0, 12}) {
        options.around = {room, room, room, room};
        EXPECT_TRUE(window->change(options));
        settle();
        EXPECT_EQ(surface().pixels, (Size{200 + 2 * room, 30 + 2 * room}));
        EXPECT_EQ(window->content_size(), (Size{200, 30}));
        EXPECT_TRUE(owner.with_gpu);
        expect_picture(surface(), owner);
    }
}

// The compositor keeps the picture it builds from the damage alone, so any mistake in
// which picture holds what shows up as a difference.
TEST_F(GpuWindowTest, ManyRandomFramesAlwaysMatch) {
    std::mt19937 random(7);
    const auto number = [&](int from, int to) {
        return std::uniform_int_distribution(from, to)(random);
    };
    for (const bool copies : {false, true}) {
        for (const auto release :
             {test::Compositor::Release::at_once, test::Compositor::Release::when_replaced}) {
            compositor->dmabufs.modifiers.assign(copies ? 0 : 1, 0);
            compositor->release = release;
            begin();
            Owner owner;
            auto options = bar();
            options.anchors = {};
            options.reserve = 0;
            options.size = {60, 40};
            const auto window = show(owner, options);
            for (int round = 0; round < 400 && !HasFailure(); ++round) {
                if (number(0, 40) == 0) {
                    options.size = {number(30, 90), number(20, 60)};
                    EXPECT_TRUE(window->change(options));
                    settle();
                }
                if (number(0, 40) == 0) {
                    surface().set_scale(static_cast<std::uint32_t>(number(100, 300)));
                    settle();
                }
                const Size size = window->pixel_size();
                for (int i = number(1, 12); i > 0; --i) {
                    const int x = number(0, size.width - 1), y = number(0, size.height - 1);
                    owner.draw({x, y, number(1, size.width - x), number(1, size.height - y)},
                               0xff000000U | static_cast<std::uint32_t>(random() & 0xffffff));
                }
                if (number(0, 5) > 0) {
                    settle();
                    expect_picture(surface(), owner);
                }
            }
            EXPECT_TRUE(owner.with_gpu);
            EXPECT_GT(owner.painted, 200);
        }
    }
}

// The picture stays on the screen without the driver.
TEST_F(GpuWindowTest, LetsGoOfTheGpuWhenItIsQuiet) {
    begin({.module = FAKE_MODULE, .quiet = 1ms});
    Owner owner;
    const auto window = show(owner);
    owner.draw({0, 5, 9, 9}, 0xffffffff);
    settle();
    EXPECT_TRUE(owner.buffers->has_spare());
    EXPECT_GE(until_unloaded(), 4s) << "not between two frames";
    EXPECT_FALSE(owner.buffers->has_spare());
    settle();
    EXPECT_EQ(compositor->dmabufs.alive, 1);
    EXPECT_EQ(owner.painted, 2);
    expect_picture(surface(), owner);
    // It comes back when something changes.
    owner.draw({50, 5, 9, 9}, 0xff00ff00);
    settle();
    EXPECT_TRUE(gpu->loaded());
    EXPECT_TRUE(owner.with_gpu);
    EXPECT_TRUE(owner.repainted.contains(whole));
    expect_picture(surface(), owner);
}

// The window has to be ready before its owner knows whether anything has changed.
TEST_F(GpuWindowTest, LetsGoOfTheGpuAfterAFrameWithoutChanges) {
    begin({.module = FAKE_MODULE, .quiet = 1ms});
    Owner owner;
    const auto window = show(owner);
    until_unloaded();
    window->request_frame();
    until([&] { return gpu->loaded(); });
    until_unloaded();
    EXPECT_EQ(owner.painted, 1);
    expect_picture(surface(), owner);
}

TEST_F(GpuWindowTest, CanBeHiddenAtAnyTime) {
    Owner owner;
    auto window = show(owner);
    window->hide();
    // Before the compositor has agreed to a picture, or right after.
    for (int turns = 0; turns < 8; turns++) {
        ASSERT_TRUE(window->show());
        for (int i = 0; i < turns; i++) {
            loop->turn(1ms);
        }
        window->hide();
        settle();
        EXPECT_EQ(compositor->dmabufs.alive, 0) << turns;
        EXPECT_EQ(fake().pictures, 0) << turns;
    }
    owner.on_paint = [&] { window->hide(); };
    ASSERT_TRUE(window->show());
    settle();
    EXPECT_EQ(fake().pictures, 0);
    owner.on_paint = nullptr;
    ASSERT_TRUE(window->show());
    settle();
    expect_picture(surface(), owner);
}

TEST_F(GpuWindowTest, WaitsForTheCompositor) {
    compositor->dmabufs.stall = true;
    Owner owner;
    const auto window = show(owner);
    EXPECT_EQ(owner.painted, 0);
    EXPECT_FALSE(surface().mapped);
    window->hide();
    compositor->dmabufs.stall = false;
    ASSERT_TRUE(window->show());
    settle();
    expect_picture(surface(), owner);
}

// The last frame was some seconds ago, and the compositor is slow to answer.
TEST_F(GpuWindowTest, IsNotQuietWhileItWaitsForAPicture) {
    Owner owner;
    const auto window = show(owner);
    compositor->freeze(true);
    owner.draw({0, 5, 9, 9}, 0xffffffff);
    loop->turn(10ms);
    for (int i = 0; i < 15; ++i) {
        loop->skip(1s);
        loop->turn(1ms);
    }
    compositor->freeze(false);
    settle();
    expect_picture(surface(), owner);
}

TEST_F(GpuWindowTest, CopiesIfTheCompositorHasNoGpu) {
    for (const bool old : {false, true}) {
        sharing.reset();
        test::Compositor::Options options;
        if (old) {
            options.versions["zwp_linux_dmabuf_v1"] = 3;
        } else {
            options.without = {"zwp_linux_dmabuf_v1"};
        }
        start(std::move(options));
        begin();
        Owner owner;
        const auto window = show(owner);
        EXPECT_TRUE(owner.with_gpu);
        expect_picture(surface(), owner);
        draw_a_lot(owner);
        EXPECT_FALSE(owner.repainted.contains({1900, 0, 1, 1}));
        EXPECT_EQ(fake().pictures, 0);
    }
}

TEST_F(GpuWindowTest, CopiesIfSharingFails) {
    expected_problems = {"The compositor does not take pictures from the GPU, so a window with a "
                         "shader (bar.lua:12) is slower than it could be"};
    compositor->dmabufs.refuse = true;
    Owner owner;
    {
        const auto window = show(owner);
        EXPECT_TRUE(owner.with_gpu);
        draw_a_lot(owner);
    }
    compositor->dmabufs = {};
    begin({.module = FAKE_MODULE, .quiet = 1h, .device = {.software = true}});
    expected_problems.emplace_back(
        "This graphics driver cannot share pictures with other programs, "
        "so a window with a shader (bar.lua:12) is slower than it could "
        "be");
    const auto window = show(owner);
    EXPECT_TRUE(owner.with_gpu);
    draw_a_lot(owner);
}

TEST_F(GpuWindowTest, SurvivesAListOfFormatsThatIsTooShort) {
    compositor->dmabufs.missing = 1 << 20;
    begin();
    Owner owner;
    const auto window = show(owner);
    EXPECT_EQ(compositor->dmabufs.accepted, 1);
    expect_picture(surface(), owner);
}

TEST_F(GpuWindowTest, UsesTheCpuWithoutADriver) {
    expected_problems = {"Minnow leaves out a shader (bar.lua:12): There is no graphics card"};
    begin({.module = FAKE_MODULE, .device = {.texture_limit = 0}});
    Owner owner;
    const auto window = show(owner);
    EXPECT_FALSE(owner.with_gpu);
    EXPECT_FALSE(gpu->loaded());
    EXPECT_EQ(compositor->dmabufs.accepted, 0);
    draw_a_lot(owner);
}

// In shared pictures and in copies.
TEST_F(GpuWindowTest, UsesTheCpuWhenDrawingFails) {
    const std::string problem =
        "Minnow leaves out a shader (bar.lua:12): There is not enough graphics memory";
    for (const bool copies : {false, true}) {
        compositor->dmabufs.modifiers.assign(copies ? 0 : 1, 0);
        begin();
        int given_up = 0;
        const auto listener = sharing->on_given_up.listen([&](const Error &) { ++given_up; });
        expected_problems.push_back(problem); // the same for all windows, so only once
        for (bool FakeModule::*const when : {&FakeModule::cannot_draw, &FakeModule::no_memory}) {
            Owner owner;
            const auto window = show(owner);
            EXPECT_TRUE(owner.with_gpu);
            fake().*when = true;
            owner.draw({3, 3, 3, 3}, 0xffffffff);
            settle();
            EXPECT_FALSE(owner.with_gpu);
            EXPECT_EQ(std::exchange(given_up, 0), 1);
            EXPECT_TRUE(owner.repainted.contains(whole));
            expect_picture(surface(), owner);
            draw_a_lot(owner);
            EXPECT_EQ(fake().pictures, 0);
            // The next time may be better.
            window->hide();
            ASSERT_TRUE(window->show());
            settle();
            EXPECT_TRUE(owner.with_gpu);
            expect_picture(surface(), owner);
        }
    }
}

TEST_F(GpuWindowTest, PaintsAgainAfterTheGpuWasReset) {
    for (const bool copies : {false, true}) {
        compositor->dmabufs.modifiers.assign(copies ? 0 : 1, 0);
        begin();
        Owner first, second;
        const auto one = show(first), two = show(second);
        const int before = second.painted;
        fake().lost = true;
        first.draw({3, 3, 3, 3}, 0xffffffff);
        // Also the one that had nothing to draw.
        until([&] { return second.painted > before && shows(surface(0), first); });
        settle();
        EXPECT_EQ(second.painted, before + 1);
        EXPECT_TRUE(gpu->loaded());
        for (int i = 0; i < 2; i++) {
            Owner &owner = i == 0 ? first : second;
            EXPECT_TRUE(owner.with_gpu);
            EXPECT_TRUE(owner.repainted.contains(whole));
            expect_picture(surface(static_cast<std::size_t>(i)), owner);
        }
        draw_a_lot(first);
    }
}

TEST_F(GpuWindowTest, UsesTheCpuAfterManyResets) {
    expected_problems = {"Minnow leaves out a shader (bar.lua:12): The GPU was reset 3 times, so "
                         "Minnow does not use "
                         "it any more. The last time it was used for a shader (bar.lua:12)"};
    Owner owner;
    const auto window = show(owner);
    for (int i = 0; i < 3; i++) {
        ASSERT_TRUE(owner.with_gpu) << i;
        fake().lost = true;
        const int before = owner.painted;
        owner.draw({3, 3, 3, 3}, 0xffffffff);
        until([&] { return owner.painted == before + 2 && shows(surface(), owner); });
    }
    EXPECT_FALSE(owner.with_gpu);
    EXPECT_FALSE(gpu->loaded());
    draw_a_lot(owner);
}

TEST_F(GpuWindowTest, KeepsShadersWhileTheyAreUsed) {
    Owner owner;
    owner.source = fake_shader;
    const auto window = show(owner);
    EXPECT_EQ(surface().pixel(3, 3), 0xffffff00);
    const auto draw_again = [&] {
        owner.draw({0, 0, 10, 10}, 0xffffffff);
        settle();
    };
    draw_again();
    EXPECT_EQ(fake().compiled, 1);
    EXPECT_EQ(fake().shaders, 1);
    owner.source = "red";
    draw_again();
    draw_again();
    EXPECT_EQ(owner.mistake, "wave.glsl:1: this is not a color");
    EXPECT_EQ(fake().compiled, 2) << "the mistake is still the same";
    EXPECT_EQ(surface().pixel(3, 3), 0xffffffff);
    owner.source = fake_shader;
    draw_again();
    EXPECT_EQ(fake().compiled, 2) << "it was only gone for some frames";
    for (int i = 0; i < 20; i++) {
        owner.source = "red " + std::to_string(i);
        draw_again();
    }
    EXPECT_EQ(fake().shaders, 0) << "nobody uses it any more";
    EXPECT_FALSE(owner.buffers->shader(fake_shader, "wave.glsl")) << "outside of a frame";
}

// The picture of the window still has the shader, and only a part of it changes.
TEST_F(GpuWindowTest, LeavesNothingBehindIfTheDriverDoesNotComeBack) {
    const auto module =
        std::filesystem::temp_directory_path() / ("minnow-gpu-" + std::to_string(getpid()) + ".so");
    std::filesystem::copy_file(FAKE_MODULE, module);
    compositor->dmabufs.modifiers.clear();
    begin({.module = module, .quiet = 1ms});
    Owner owner;
    owner.source = fake_shader;
    const auto window = show(owner);
    EXPECT_EQ(surface().pixel(3, 3), 0xffffff00);
    until_unloaded();
    std::filesystem::remove(module);
    owner.draw({50, 5, 9, 9}, 0xff00ff00);
    settle();
    EXPECT_FALSE(owner.with_gpu);
    expect_picture(surface(), owner);
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_TRUE(problems[0].contains("Could not load the graphics driver")) << problems[0];
    problems.clear();
}

TEST_F(GpuWindowTest, SurvivesTheEndOfItsPartsWhileTheCompositorAnswers) {
    for (int turns = 0; turns < 8; turns++) {
        Owner owner;
        auto window = std::make_unique<LayerWindow>(*connection, owner, bar());
        owner.window = window.get();
        auto buffers = std::make_unique<WindowBuffers>(*sharing, wave);
        owner.buffers = buffers.get();
        window->set_buffers(std::move(buffers));
        ASSERT_TRUE(window->show());
        for (int i = 0; i < turns; i++) {
            loop->turn(1ms);
        }
        window.reset();
        begin();
    }
}

TEST_F(GpuWindowTest, SurvivesTheEndOfTheCompositor) {
    expect_loss = true;
    Owner owner;
    const auto window = show(owner);
    owner.draw({3, 3, 3, 3}, 0xffffffff);
    compositor->die();
    until([&] { return lost.has_value(); });
    window->hide();
    EXPECT_EQ(fake().pictures, 0);
}

// A window in a window.

class LiveWindowTest : public GpuWindowTest {
  protected:
    // Shows another window at the left of a bar.
    struct Preview {
        Owner owner;
        std::unique_ptr<LiveWindow> live;
        std::unique_ptr<LayerWindow> window;
        int changes = 0;
    };
    void show_preview(Preview &preview, std::uint32_t color = red,
                      const std::string &identifier = "mail") {
        preview.live = std::make_unique<LiveWindow>(*sharing, identifier, mail, [&preview] {
            preview.changes++;
            preview.owner.changes.damage.add(place);
            preview.owner.window->request_frame();
        });
        preview.owner.live = preview.live.get();
        preview.window = show(preview.owner);
        until([&] { return shown() == color; });
        settle();
    }
    // In the middle of the preview, once there is a bar.
    std::uint32_t shown() {
        const auto *bar = compositor->window_count() > 0 ? compositor->window() : nullptr;
        return bar != nullptr && bar->mapped ? bar->pixel(8, 20) : 0;
    }

    static constexpr std::uint32_t red = 0xffff0000, green = 0xff00ff00, blue = 0xff0000ff;
    static constexpr std::uint32_t nothing = 0xff202020;
    const Reason mail{Feature::live_window, "tasks.lua:7"};
};

TEST_F(LiveWindowTest, FollowsTheOtherWindow) {
    compositor->add_program({.identifier = "editor", .size = {30, 30}, .color = blue});
    auto &program = compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
    Preview preview;
    show_preview(preview);
    EXPECT_EQ(explain(gpu->reasons()),
              "a shader (bar.lua:12) and a live picture of a window (tasks.lua:7)");
    EXPECT_EQ(program.captures, 1);

    // Nothing happens until there is something new.
    const int painted = preview.owner.painted;
    settle();
    EXPECT_EQ(preview.owner.painted, painted);
    for (const std::uint32_t color : {green, blue, red, green}) {
        compositor->change_program(program, color, program.size);
        until([&] { return shown() == color; });
    }
    settle();
    EXPECT_EQ(program.captures, 5);
    EXPECT_EQ(preview.changes, 5);
    EXPECT_EQ(preview.owner.painted, painted + 4);
    EXPECT_EQ(fake().pictures, 4) << "two for each window";
}

TEST_F(LiveWindowTest, CapturesNothingForAHiddenWindow) {
    auto &program = compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
    Preview preview;
    show_preview(preview);
    preview.window->hide();
    settle();
    for (int i = 0; i < 5; i++) {
        compositor->change_program(program, green, {64 + i, 48});
        settle();
    }
    EXPECT_LE(program.captures, 2) << "the one that was asked for before";
    ASSERT_TRUE(preview.window->show());
    until([&] { return shown() == green; });
}

TEST_F(LiveWindowTest, LetsGoOfTheGpuWhileNothingChanges) {
    begin({.module = FAKE_MODULE, .quiet = 1ms});
    auto &program = compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
    Preview preview;
    show_preview(preview);
    const auto expect_soon = [&](std::uint32_t color) {
        until([&] {
            EXPECT_NE(shown(), nothing);
            return shown() == color;
        });
        settle();
    };
    until_unloaded();
    EXPECT_EQ(shown(), red);
    // The compositor goes on writing into the same pictures.
    compositor->change_program(program, green, program.size);
    expect_soon(green);
    EXPECT_TRUE(gpu->loaded());
    const int captures = program.captures;

    // Something else in the same window changes.
    until_unloaded();
    preview.owner.draw({100, 0, 1, 1}, 0xffffffff);
    settle();
    EXPECT_EQ(surface().pixel(100, 0), 0xffffffff);
    EXPECT_EQ(shown(), green);
    EXPECT_EQ(program.captures, captures);

    until_unloaded();
    compositor->change_program(program, blue, {70, 50});
    expect_soon(blue);
    compositor->change_program(program, red, {70, 50});
    expect_soon(red);

    // The driver may refuse what it made itself.
    until_unloaded();
    Owner other;
    const auto window = show(other);
    fake().cannot_open = true;
    compositor->change_program(program, green, {70, 50});
    until([&] { return shown() == green; });
}

TEST_F(LiveWindowTest, LetsGoOfTheGpuWhileItIsHidden) {
    begin({.module = FAKE_MODULE, .quiet = 1ms});
    auto &program = compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
    Preview preview;
    show_preview(preview);
    preview.window->hide();
    until_unloaded();
    for (int i = 0; i < 5; i++) {
        compositor->change_program(program, blue, {64 + i, 48});
        settle();
        EXPECT_FALSE(gpu->loaded());
    }
    ASSERT_TRUE(preview.window->show());
    until([&] { return shown() == blue; });
}

TEST_F(LiveWindowTest, TakesNewSizes) {
    auto &program = compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
    Preview preview;
    show_preview(preview);
    std::uint32_t color = green;
    for (const Size size : {Size{65, 48}, {10, 200}, {1, 1}, {64, 48}}) {
        compositor->change_program(program, color, size);
        // The old picture is there until the new one comes.
        until([&] {
            EXPECT_NE(shown(), nothing);
            return shown() == color;
        });
        color = color == green ? blue : green;
        settle();
    }
    EXPECT_TRUE(problems.empty());
}

TEST_F(LiveWindowTest, WorksWithoutTransparency) {
    compositor->add_program(
        {.identifier = "mail", .size = {64, 48}, .color = red, .format = xrgb8888});
    Preview preview;
    show_preview(preview);
}

TEST_F(LiveWindowTest, EndsWithTheOtherWindow) {
    auto &program = compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
    Preview preview;
    show_preview(preview);
    compositor->remove_program(program);
    until([&] { return shown() == nothing; });
    settle();
    EXPECT_EQ(preview.owner.live->picture(), nullptr);

    preview.window.reset();
    show_preview(preview, nothing, "browser"); // which does not exist
    EXPECT_EQ(shown(), nothing);
}

TEST_F(LiveWindowTest, TriesAgainAfterAFailure) {
    auto &program = compositor->add_program({.identifier = "mail",
                                             .size = {64, 48},
                                             .color = red,
                                             .fault = test::Program::Fault::unknown});
    Preview preview;
    show_preview(preview, nothing);
    // The next time anything is painted.
    preview.owner.draw({100, 0, 1, 1}, 0xffffffff);
    until([&] { return shown() == red; });

    // A size that is out of date is followed by the new one.
    program.fault = test::Program::Fault::wrong_buffer;
    compositor->change_program(program, green, program.size);
    settle();
    EXPECT_EQ(shown(), red);
    compositor->change_program(program, blue, {65, 48});
    until([&] { return shown() == blue; });
}

TEST_F(LiveWindowTest, ComesBackAfterAReset) {
    compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
    Preview preview;
    show_preview(preview);
    const int changes = preview.changes;
    fake().lost = true;
    preview.owner.draw({100, 0, 1, 1}, 0xffffffff);
    until([&] { return preview.changes > changes && shown() == red; });
    settle();
    EXPECT_EQ(surface().pixel(100, 0), 0xffffffff);
}

// The compositor refuses a picture right after the GPU was lost.
TEST_F(LiveWindowTest, CanFailWhileTheGpuIsLost) {
    compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
    settle();
    compositor->dmabufs.refuse = true;
    LiveWindow live(*sharing, "mail", mail, [] {});
    live.picture();
    until([&] { return gpu->loaded() && fake().pictures > 0; });
    // The compositor refuses it now, and that is heard before anybody hears of the loss.
    loop->turn(1s);
    fake().lost = true;
    gpu->check();
    expected_problems = {"Minnow leaves out a live picture of a window (tasks.lua:7): The "
                         "compositor does not take pictures from the GPU"};
    until([&] { return !problems.empty(); });
    EXPECT_FALSE(gpu->loaded());
}

TEST_F(LiveWindowTest, IsLeftOutIfItIsNotPossible) {
    const std::string start = "Minnow leaves out a live picture of a window (tasks.lua:7): ";
    for (const char *interface :
         {"ext_foreign_toplevel_list_v1", "ext_foreign_toplevel_image_capture_source_manager_v1",
          "ext_image_copy_capture_manager_v1"}) {
        sharing.reset();
        this->WaylandTest::start({.without = {interface}});
        begin();
        compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
        Preview preview;
        show_preview(preview, nothing);
        expected_problems.push_back(start + "This compositor cannot show windows in other windows");
    }
    sharing.reset();
    WaylandTest::start({});
    begin();
    compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
    compositor->dmabufs.modifiers.clear();
    Preview preview;
    show_preview(preview, nothing);
    expected_problems.push_back(start + "The compositor has no pictures of windows for the GPU");
}

TEST_F(LiveWindowTest, CanGoAwayAtAnyTime) {
    compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
    Preview preview;
    preview.window = show(preview.owner);
    for (int turns = 0; turns < 12; turns++) {
        LiveWindow live(*sharing, "mail", mail, [] {});
        live.picture();
        for (int i = 0; i < turns; i++) {
            loop->turn(1ms);
        }
    }
    settle();
    EXPECT_EQ(compositor->dmabufs.alive, 1);
    EXPECT_EQ(fake().pictures, 1);
}

// Owners hide, show, destroy and replace windows in every call they get, while the GPU
// and the compositor fail in every way they can. The compositor finds requests that a
// real one would refuse, and the sanitizers find the rest.
TEST_F(LiveWindowTest, NothingThatFailsIsAMistake) {
    struct Item {
        Owner owner;
        std::unique_ptr<LiveWindow> live;
        std::unique_ptr<LayerWindow> window;
    };
    std::mt19937 random;
    const auto roll = [&](int below) {
        return std::uniform_int_distribution(0, below - 1)(random);
    };
    int shared = 0, cpu = 0, previews = 0;
    // More of them find more: SEEDS=1000 takes about half a minute.
    const char *wanted = std::getenv("SEEDS"); // NOLINT(concurrency-mt-unsafe)
    const unsigned seeds = wanted != nullptr ? static_cast<unsigned>(std::atoi(wanted)) : 30;
    for (unsigned seed = 1; seed <= seeds && !HasFailure(); seed++) {
        SCOPED_TRACE("seed " + std::to_string(seed));
        random.seed(seed);
        begin({.module = FAKE_MODULE, .quiet = 0ms});
        compositor->dmabufs.refuse = compositor->dmabufs.stall = false;
        compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
        std::vector<Item> items(3);
        const auto second = [&] {
            const auto found = std::ranges::find(compositor->outputs, "TEST-2",
                                                 [](const auto &output) { return output->name; });
            return found == compositor->outputs.end() ? nullptr : found->get();
        };
        bool painting = false;
        const auto act = [&](Item &item) {
            const int what = roll(painting ? 2 : 7);
            if (item.window == nullptr || what == 5) {
                if (painting) {
                    return;
                }
                item.owner.window = nullptr;
                item.window.reset();
                item.owner.live = nullptr;
                item.live = std::make_unique<LiveWindow>(*sharing, "mail", mail, [&item] {
                    if (item.window != nullptr) {
                        item.owner.changes.damage.add(place);
                        item.window->request_frame();
                    }
                });
                item.owner.live = item.live.get();
                item.owner.source = fake_shader;
                auto options = bar();
                options.monitor = roll(3) == 0 ? "TEST-2" : "";
                item.window =
                    std::make_unique<LayerWindow>(*connection, item.owner, std::move(options));
                item.owner.window = item.window.get();
                auto buffers = std::make_unique<WindowBuffers>(*sharing, wave);
                item.owner.buffers = buffers.get();
                item.window->set_buffers(std::move(buffers));
                static_cast<void>(item.window->show()); // its monitor may be gone
            } else if (what == 0) {
                item.window->hide();
            } else if (what == 1) {
                item.window->request_frame();
            } else if (what == 2) {
                static_cast<void>(item.window->show());
            } else if (what == 3) {
                item.owner.window = nullptr;
                item.window.reset();
            } else if (what == 6) {
                auto options = item.window->options();
                options.around = {.bottom = roll(9), .left = roll(9)};
                EXPECT_TRUE(item.window->change(std::move(options)));
            } else if (item.window->pixel_size().height >= 30) {
                item.owner.draw({roll(100), roll(20), 5, 5}, 0xff00ff00);
            }
        };
        const auto any = [&]() -> Item & { return items[static_cast<std::size_t>(roll(3))]; };
        for (auto &item : items) {
            item.owner.on_paint = [&] {
                (item.owner.with_gpu ? shared : cpu)++;
                previews += item.owner.live->picture() != nullptr ? 1 : 0;
                painting = true;
                if (roll(10) == 0) {
                    act(item);
                }
                painting = false;
            };
        }
        auto on_problem = connection->on_problem.listen([&](const Error &) { act(any()); });
        auto on_lost = gpu->on_lost.listen([&](const Error &) { act(any()); });
        for (int step = 0; step < 200; step++) {
            auto *program =
                compositor->programs.empty() ? nullptr : compositor->programs.back().get();
            const int what = roll(23);
            if (what == 20 && compositor->window_count() > 0) {
                compositor->window(0)->set_scale(static_cast<std::uint32_t>(120 + roll(120)));
            } else if (what == 21 && compositor->window_count() > 0) {
                compositor->window(0)->configure({200 + roll(9), 30 + roll(9)});
            } else if (what == 22 && second() == nullptr) {
                compositor->add_output({.compositor = *compositor, .name = "TEST-2"});
            } else if (what == 22) {
                compositor->remove_output(*second(), roll(2) == 0);
            } else if (what < 9) {
                act(any());
            } else if (what < 13 && gpu->loaded()) {
                auto &flags = fake();
                (what == 9 ? flags.lost : what == 10 ? flags.no_memory : flags.cannot_draw) = true;
            } else if (what == 13) {
                compositor->dmabufs.refuse = roll(3) == 0;
            } else if (what == 14) {
                compositor->dmabufs.stall = roll(4) == 0;
            } else if (what == 15 && compositor->window_count() > 0) {
                compositor->window(0)->close();
            } else if (what == 16) {
                gpu->forgive();
            } else if (what == 17 && program != nullptr && roll(4) == 0) {
                compositor->remove_program(*program);
            } else if (what == 17 && program == nullptr) {
                compositor->add_program({.identifier = "mail", .size = {64, 48}, .color = red});
            } else if (program != nullptr) {
                program->fault = static_cast<test::Program::Fault>(roll(3));
                compositor->change_program(*program, blue, {roll(100) + 1, 48});
            }
            for (int turns = roll(4); turns > 0; turns--) {
                loop->turn(0ms);
            }
        }
        on_problem = {};
        on_lost = {};
        if (seed % 5 == 0) {
            // The compositor crashes, and what is left has to go without it.
            for (auto &item : items) {
                item.owner.on_paint = nullptr;
            }
            compositor->die();
            until([&] { return lost.has_value(); });
            items.clear();
            sharing.reset();
            gpu.reset();
            start({});
            continue;
        }
        items.clear();
        if (auto *output = second()) {
            compositor->remove_output(*output);
        }
        settle();
        EXPECT_FALSE(lost) << *lost;
        EXPECT_EQ(compositor->faults, std::vector<std::string>());
        EXPECT_EQ(compositor->dmabufs.alive, 0);
        until([&] { return !gpu->loaded(); });
        while (!compositor->programs.empty()) {
            compositor->remove_program(*compositor->programs.back());
        }
    }
    problems.clear();
    // It would prove little if nothing had happened.
    EXPECT_GT(shared, 500);
    EXPECT_GT(cpu, 100);
    EXPECT_GT(previews, 100);
}

} // namespace
} // namespace minnow::gpu
