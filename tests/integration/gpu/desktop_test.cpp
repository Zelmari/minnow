// The GPU module in real compositors, all with software renderers. Windows get copies, or
// share pictures in the compositors called "shared". With MINNOW_TEST_GPU=1, the others use
// the graphics card.

#include "ext-foreign-toplevel-list-v1-client.h"
#include "gpu/live_window.hpp"
#include "gpu/window.hpp"
#include "integration/fixture.hpp"
#include "wayland/protocols.hpp"

#include <utility>
#include <vector>

namespace minnow::gpu {
namespace {

using namespace std::chrono_literals;
using wayland::Area, wayland::Frame, wayland::LayerWindow, wayland::Size, wayland::Toplevel;
using wayland::Callback, wayland::Owned, wayland::red, wayland::green, wayland::blue;

// A blue bar with a green shader, a blurred edge between red and blue, a box that
// moves, and what another window shows.
class Owner final : public wayland::Owner {
  public:
    static constexpr Area shader{100, 0, 60, 30}, blurred{200, 0, 100, 30}, other{400, 0, 40, 30};
    static constexpr int edge = 250;

    void paint(const Frame &frame) override {
        ++painted;
        Canvas *canvas = buffers->canvas();
        ASSERT_NE(canvas, nullptr);
        canvas->clear({0, 0, frame.size.width, frame.size.height}, {0, 0, 255});
        canvas->clear({blurred.x, 0, edge - blurred.x, frame.size.height}, {255, 0, 0});
        canvas->blur(rect({blurred.x, 0, blurred.width, frame.size.height}), {}, 8);
        const auto wave = buffers->shader("uniform vec4 tint;\n"
                                          "vec4 color(vec2 position) { return tint; }",
                                          "wave.glsl");
        ASSERT_TRUE(wave) << wave.error().message;
        const Input tint{"tint", paint::Color{0, 255, 0}};
        canvas->shader(rect(shader), {}, **wave, {&tint, 1}, 1);
        canvas->clear({box.x, box.y, box.width, box.height}, {255, 0, 0});
        if (const Picture *picture = live != nullptr ? live->picture() : nullptr) {
            canvas->picture(*picture, rect(other), {}, 1);
        }
    }
    void move_box(const Area &to) {
        changes.damage.add(box);
        changes.damage.add(to);
        box = to;
        window->request_frame();
    }

    WindowBuffers *buffers = nullptr;
    LiveWindow *live = nullptr;
    Area box{};

  private:
    static paint::Rect rect(const Area &area) {
        return {static_cast<float>(area.x), static_cast<float>(area.y),
                static_cast<float>(area.width), static_cast<float>(area.height)};
    }
};

class GpuDesktopTest : public wayland::DesktopTest {
  protected:
    using Drawing = test::Desktop::Drawing;

    GpuDesktopTest() {
        if (std::string_view(GetParam()).ends_with("_shared")) {
            drawing = Drawing::shared;
        } else if (std::getenv("MINNOW_TEST_GPU") != nullptr) { // NOLINT(concurrency-mt-unsafe)
            drawing = Drawing::card;
        }
    }
    std::string compositor() const override {
        const std::string name = GetParam();
        return name.substr(0, name.find('_'));
    }
    void SetUp() override {
        if (drawing == Drawing::shared && !test::Desktop::can_share()) {
            GTEST_SKIP() << "This needs /dev/udmabuf, and the headers of wlroots at build time";
        }
        DesktopTest::SetUp();
        if (connection != nullptr) {
            gpu.emplace(*loop,
                        Gpu::Options{.module = drawing == Drawing::shared ? MINNOW_SOFTWARE_GPU
                                                                          : MINNOW_BUILT_GPU_MODULE,
                                     .quiet = 0ms,
                                     .device = {.software = drawing != Drawing::card}});
            sharing.emplace(*connection, *gpu);
        }
    }
    std::unique_ptr<LayerWindow> show(Owner &owner, LayerWindow::Options options = bar()) {
        auto window = std::make_unique<LayerWindow>(*connection, owner, std::move(options));
        owner.window = window.get();
        auto buffers = std::make_unique<WindowBuffers>(*sharing, Reason{Feature::shader, "test"});
        owner.buffers = buffers.get();
        window->set_buffers(std::move(buffers));
        const auto shown = window->show();
        EXPECT_TRUE(shown) << shown.error().message;
        until([&] { return owner.painted > 0; });
        settle();
        return window;
    }
    void expect_bar(const Owner &owner, int width = 1280) {
        constexpr std::uint32_t purple = 0xff800080;
        expect_color("HEADLESS-1", 0, 29, blue);
        expect_color("HEADLESS-1", width - 1, 0, blue);
        for (const int x : {Owner::shader.x, Owner::shader.x + Owner::shader.width - 1}) {
            expect_color("HEADLESS-1", x, 15, green);
        }
        expect_color("HEADLESS-1", Owner::shader.x - 1, 15, blue);
        expect_color("HEADLESS-1", (Owner::blurred.x + Owner::edge) / 2, 15, red);
        expect_color("HEADLESS-1", Owner::edge, 15, purple);
        if (!owner.box.empty()) {
            expect_color("HEADLESS-1", owner.box.x, owner.box.y, red);
            expect_color("HEADLESS-1", owner.box.x - 1, owner.box.y, blue);
        }
    }

    std::optional<Gpu> gpu;
    std::optional<Sharing> sharing;
};

TEST_P(GpuDesktopTest, ShowsWhatTheGpuDraws) {
    Owner owner;
    const auto window = show(owner);
    EXPECT_TRUE(gpu->loaded());
    EXPECT_EQ(sharing->modifiers().empty(), drawing == Drawing::cpu);
    expect_bar(owner);
    EXPECT_NE(desktop->screenshot("HEADLESS-1").at(5, 31), blue);
    for (int i = 0; i < 20; ++i) {
        owner.move_box({600 + 25 * i, i % 20, 10, 10});
        settle();
    }
    expect_bar(owner);
    expect_color("HEADLESS-1", 1050, 18, blue);
    auto options = window->options();
    options.size.height = 45;
    EXPECT_TRUE(window->change(options));
    until([&] { return window->size().height == 45; });
    expect_color("HEADLESS-1", 0, 44, blue);
    expect_bar(owner);

    window->hide();
    until([&] { return desktop->screenshot("HEADLESS-1").at(0, 0) != blue; });
    until([&] { return !gpu->loaded(); });
}

// Turned in every way, and seen in a mirror.
TEST_P(GpuDesktopTest, WorksOnTurnedMonitors) {
    Owner owner;
    const auto window = show(owner);
    for (const int transform : {1, 2, 3, 4, 5}) {
        SCOPED_TRACE(transform);
        desktop->set_monitor("HEADLESS-1", true, 1, transform);
        const int width = transform % 2 == 0 ? 1280 : 720;
        until([&] { return window->size().width == width; });
        owner.move_box({500 + 20 * transform, 5, 10, 10});
        settle();
        expect_bar(owner, width);
    }
}

TEST_P(GpuDesktopTest, StaysOnTheScreenWithoutTheDriver) {
    Owner owner;
    const auto window = show(owner);
    owner.move_box({700, 5, 10, 10});
    settle();
    // It goes a few seconds after the last change.
    until([&] { return !gpu->loaded(); });
    settle();
    expect_bar(owner);
    owner.move_box({800, 5, 10, 10});
    until([&] { return gpu->loaded(); });
    settle();
    expect_bar(owner);
    expect_color("HEADLESS-1", 705, 10, blue);
}

// Finds out what the compositor calls the window with a title.
class Search {
  public:
    Search(wayland::Connection &connection, std::string title)
        : title_(std::move(title)), list_(connection.bind<ext_foreign_toplevel_list_v1>(
                                        ext_foreign_toplevel_list_v1_interface, 1)) {
        static constexpr ext_foreign_toplevel_list_v1_listener listener{
            .toplevel = Callback<toplevel>::call, .finished = wayland::ignore};
        ext_foreign_toplevel_list_v1_add_listener(list_.get(), &listener, this);
    }
    std::string identifier;

  private:
    struct Found {
        Search &search;
        Owned<ext_foreign_toplevel_handle_v1> handle;
        std::string title{}, identifier{};
    };
    static void toplevel(Search &self, ext_foreign_toplevel_handle_v1 *handle) {
        static constexpr ext_foreign_toplevel_handle_v1_listener listener{
            .closed = wayland::ignore,
            .done = Callback<done>::call,
            .title = Callback<named>::call,
            .app_id = wayland::ignore,
            .identifier = Callback<identified>::call,
        };
        auto &found = *self.found_.emplace_back(
            std::make_unique<Found>(self, Owned<ext_foreign_toplevel_handle_v1>(handle)));
        ext_foreign_toplevel_handle_v1_add_listener(handle, &listener, &found);
    }
    static void named(Found &found, const char *title) { found.title = title; }
    static void identified(Found &found, const char *text) { found.identifier = text; }
    static void done(Found &found) {
        if (found.title == found.search.title_) {
            found.search.identifier = found.identifier;
        }
    }
    std::string title_;
    Owned<ext_foreign_toplevel_list_v1> list_;
    std::vector<std::unique_ptr<Found>> found_;
};

TEST_P(GpuDesktopTest, ShowsAnotherWindowLive) {
    if (connection->version("ext_foreign_toplevel_image_capture_source_manager_v1") == 0) {
        GTEST_SKIP() << GetParam() << " cannot show windows in other windows";
    }
    wayland::Owner other;
    Toplevel program(*connection, other, {.title = "Mail", .app_id = "mail", .size = {200, 100}});
    other.window = &program;
    other.background = red;
    ASSERT_TRUE(program.show());
    Search search(*connection, "Mail");
    until([&] { return other.painted > 0 && !search.identifier.empty(); });

    Owner owner;
    int changes = 0;
    LiveWindow live(*sharing, search.identifier, {Feature::live_window, "test"}, [&] {
        ++changes;
        owner.changes.damage.add(Owner::other);
        owner.window->request_frame();
    });
    owner.live = &live;
    if (drawing == Drawing::cpu) {
        expected_problem = "Minnow leaves out a live picture of a window (test): The compositor "
                           "has no pictures of windows for the GPU";
    }
    const auto window = show(owner);
    const int x = Owner::other.x + 20;
    if (drawing == Drawing::cpu) {
        expect_color("HEADLESS-1", x, 15, blue);
        return;
    }
    expect_color("HEADLESS-1", x, 15, red);
    other.draw({0, 0, other.size.width, other.size.height}, green);
    expect_color("HEADLESS-1", x, 15, green);
    // Nothing is copied while nothing changes.
    settle();
    const int before = changes;
    for (int i = 0; i < 20; ++i) {
        loop->turn(10ms);
    }
    EXPECT_EQ(changes, before);
    expect_bar(owner);
    program.hide();
    expect_color("HEADLESS-1", x, 15, blue);
}

INSTANTIATE_TEST_SUITE_P(Compositor, GpuDesktopTest,
                         testing::Values("sway", "labwc", "sway_shared", "labwc_shared"),
                         [](const auto &info) { return info.param; });

} // namespace
} // namespace minnow::gpu
