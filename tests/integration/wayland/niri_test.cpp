// What the tests in desktop_test.cpp cannot try on niri, which runs inside a
// headless Sway. There it has a single monitor, called winit, that cannot be
// turned off.
#include "integration/fixture.hpp"
#include "wayland/session_lock.hpp"

#include <csignal>
#include <gtest/gtest.h>

namespace minnow::wayland {
namespace {

class NiriTest : public DesktopTest {
  protected:
    void SetUp() override {
        outer = test::Desktop::start("sway", 1);
        desktop = outer ? test::Desktop::start("niri", 1, outer.get()) : nullptr;
        if (desktop == nullptr) {
            GTEST_SKIP() << "niri or sway is not installed";
        }
        auto connected = Connection::connect(*loop, desktop->socket());
        ASSERT_TRUE(connected) << connected.error().message;
        connection = std::move(*connected);
        listeners.lost =
            connection->on_lost.listen([this](const Error &error) { lost = error.message; });
        until([&] { return connection->ready() && connection->monitor(monitor) != nullptr; });
    }

    static constexpr const char *monitor = "winit";
    std::unique_ptr<test::Desktop> outer;
};

TEST_P(NiriTest, BarsAtEveryEdgeLeaveRoomForWindows) {
    struct Edge {
        Anchors anchors;
        Size size;
        std::uint32_t color;
        int x, y; // where it is seen
    };
    const Edge edges[] = {
        {{.top = true, .left = true, .right = true}, {0, 30}, red, 640, 5},
        {{.bottom = true, .left = true, .right = true}, {0, 30}, green, 640, 714},
        {{.top = true, .bottom = true, .left = true}, {40, 0}, blue, 5, 360},
        {{.top = true, .bottom = true, .right = true}, {40, 0}, 0xffffff00, 1274, 360},
    };
    Owner owners[4];
    std::vector<std::unique_ptr<LayerWindow>> bars;
    for (int i = 0; i < 4; ++i) {
        const auto &edge = edges[i];
        bars.push_back(show(owners[i],
                            {.name = "bar",
                             .monitor = monitor,
                             .anchors = edge.anchors,
                             .size = edge.size,
                             .reserve = edge.size.width + edge.size.height},
                            edge.color));
    }
    for (const auto &edge : edges) {
        expect_color(monitor, edge.x, edge.y, edge.color);
    }
    Owner owner;
    owner.background = 0xff808080;
    Toplevel window(*connection, owner, {.title = "Room", .size = {400, 300}});
    owner.window = &window;
    ASSERT_TRUE(window.show());
    until([&] { return owner.painted > 0; });
    EXPECT_LE(window.size().height, 720 - 60);
    EXPECT_LE(window.size().width, 1280 - 80);
    window.hide();
}

TEST_P(NiriTest, FollowsAFractionalScale) {
    Owner owner;
    const auto window = show(owner, bar(monitor), red);
    for (const double scale : {1.5, 1.25, 1.0}) {
        desktop->set_monitor(monitor, true, scale);
        until([&] {
            return window->scale() == scale && connection->monitor(monitor)->scale == scale;
        });
        until([&] { return window->size().width == static_cast<int>(1280 / scale); });
        settle();
        const int bottom = static_cast<int>(30 * scale) - 1;
        expect_color(monitor, 0, bottom, red);
        EXPECT_NE(desktop->screenshot(monitor).at(0, bottom + 2), red);
        owner.draw({101, 3, 1, 1}, green);
        expect_color(monitor, 101, 3, green);
        expect_color(monitor, 102, 3, red);
    }
}

TEST_P(NiriTest, LocksAndUnlocks) {
    bool locked = false, finished = false, unlocked = false;
    auto lock = SessionLock::request(
        *connection, {.locked = [&] { locked = true; }, .finished = [&] { finished = true; }});
    ASSERT_TRUE(lock);
    Owner owner;
    owner.background = green;
    LockWindow window(**lock, monitor, owner);
    owner.window = &window;
    EXPECT_TRUE(window.show());
    until([&] { return locked; });
    expect_color(monitor, 640, 360, green);
    desktop->set_monitor(monitor, true, 1.5);
    until([&] { return window.scale() == 1.5; });
    expect_color(monitor, 1270, 710, green);
    desktop->set_monitor(monitor, true, 1);
    (*lock)->unlock([&] { unlocked = true; });
    until([&] { return unlocked; });
    until([&] { return desktop->screenshot(monitor).at(640, 360) != green; });
    EXPECT_FALSE(finished);
}

TEST_P(NiriTest, NoticesTheEndOfTheCompositor) {
    expect_loss = true;
    Owner owner;
    auto window = show(owner, bar(monitor), red);
    desktop->signal(SIGTERM);
    until([&] { return lost.has_value(); });
    EXPECT_FALSE(window->visible());
}

INSTANTIATE_TEST_SUITE_P(Compositor, NiriTest, testing::Values("niri"),
                         [](const auto &info) { return info.param; });

} // namespace
} // namespace minnow::wayland
