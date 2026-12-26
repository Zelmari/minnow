#include "base/loop.hpp"
#include "support/desktop.hpp"
#include "support/owner.hpp"
#include "wayland/connection.hpp"
#include "wayland/session_lock.hpp"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <gtest/gtest.h>
#include <linux/input-event-codes.h>
#include <map>
#include <random>
#include <stdexcept>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-client-protocol.h>

namespace minnow::wayland {
namespace {

using namespace std::chrono_literals;

constexpr std::uint32_t red = 0xffff0000, green = 0xff00ff00, blue = 0xff0000ff;

class DesktopTest : public testing::TestWithParam<const char *> {
  protected:
    void SetUp() override {
        // The programs here are quick. A test that hangs should say so.
        desktop = test::Desktop::start(GetParam(), 2);
        if (desktop == nullptr) {
            GTEST_SKIP() << GetParam() << " is not installed";
        }
        auto connected = Connection::connect(*loop, desktop->socket());
        ASSERT_TRUE(connected) << connected.error().message;
        connection = std::move(*connected);
        listeners.lost =
            connection->on_lost.listen([this](const Error &error) { lost = error.message; });
        listeners.problem = connection->on_problem.listen(
            [](const Error &error) { ADD_FAILURE() << error.message; });
        until([&] { return connection->ready(); });
        ASSERT_EQ(connection->monitors().size(), 2U);
    }
    void TearDown() override {
        if (connection && !expect_loss) {
            EXPECT_FALSE(lost) << *lost;
            settle();
        }
    }

    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            if (lost && !expect_loss) {
                throw std::runtime_error(*lost);
            }
            if (Loop::Clock::now() > deadline) {
                throw std::runtime_error("nothing happened");
            }
            loop->turn(50ms);
        }
    }
    void settle() {
        for (int i = 0; i < 3 && !lost; ++i) {
            bool done = false;
            connection->after_sync([&] { done = true; });
            until([&] { return done || lost; });
        }
    }
    // Compositors round a little when a window is between two pixels.
    static bool similar(std::uint32_t a, std::uint32_t b) {
        const auto close = [&](int shift) {
            return std::abs(static_cast<int>(a >> shift & 0xff) -
                            static_cast<int>(b >> shift & 0xff)) <= 8;
        };
        return close(16) && close(8) && close(0);
    }
    // Moves the pointer to a place on the first monitor.
    void move_pointer(int x, int y) {
        const auto *monitor = connection->monitor("HEADLESS-1");
        desktop->move_pointer(monitor->x + x, monitor->y + y);
    }
    // Looks at the screen until it is as expected. Compositors draw when they
    // see fit.
    void expect_color(const std::string &monitor, int x, int y, std::uint32_t color) {
        std::uint32_t seen = 0;
        const auto deadline = Loop::Clock::now() + 10s;
        do {
            loop->turn(20ms);
            seen = desktop->screenshot(monitor).at(x, y);
        } while (!similar(seen, color) && Loop::Clock::now() < deadline);
        EXPECT_TRUE(similar(seen, color))
            << std::hex << seen << monitor << " at " << x << ", " << y;
    }
    static LayerWindow::Options bar(const std::string &monitor = "HEADLESS-1") {
        return {.name = "bar",
                .monitor = monitor,
                .anchors = {.top = true, .left = true, .right = true},
                .size = {0, 30},
                .reserve = 30};
    }
    std::unique_ptr<LayerWindow> show(Owner &owner, LayerWindow::Options options,
                                      std::uint32_t color) {
        auto window = std::make_unique<LayerWindow>(*connection, owner, std::move(options));
        owner.window = window.get();
        owner.background = color;
        const auto shown = window->show();
        EXPECT_TRUE(shown) << shown.error().message;
        until([&] { return owner.painted > 0; });
        settle();
        return window;
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    std::unique_ptr<test::Desktop> desktop;
    std::unique_ptr<Connection> connection;
    std::optional<std::string> lost;
    bool expect_loss = false;
    struct {
        Signal<const Error &>::Listener lost, problem;
    } listeners;
};

TEST_P(DesktopTest, ShowsABarAndChangesIt) {
    const auto *monitor = connection->monitor("HEADLESS-1");
    ASSERT_NE(monitor, nullptr);
    EXPECT_EQ(monitor->size, (Size{1280, 720}));
    Owner owner;
    const auto window = show(owner, bar(), red);
    EXPECT_EQ(window->size(), (Size{1280, 30}));
    expect_color("HEADLESS-1", 0, 0, red);
    expect_color("HEADLESS-1", 1279, 29, red);
    EXPECT_NE(desktop->screenshot("HEADLESS-1").at(5, 31), red);
    EXPECT_NE(desktop->screenshot("HEADLESS-2").at(5, 5), red);
    for (int i = 0; i < 20; ++i) {
        owner.draw({10 * i, 0, 10, 10}, green);
        settle();
    }
    expect_color("HEADLESS-1", 199, 9, green);
    expect_color("HEADLESS-1", 0, 0, green);
    expect_color("HEADLESS-1", 200, 0, red);
    auto options = window->options();
    options.anchors = {.bottom = true, .left = true, .right = true};
    options.size.height = 50;
    EXPECT_TRUE(window->change(options));
    until([&] { return window->size().height == 50; });
    expect_color("HEADLESS-1", 600, 719, red);
    expect_color("HEADLESS-1", 600, 671, red);
    window->hide();
    until([&] { return desktop->screenshot("HEADLESS-1").at(600, 719) != red; });
}

TEST_P(DesktopTest, DoesNothingWhenIdle) {
    Owner owner;
    const auto window = show(owner, bar(), red);
    owner.draw({0, 0, 5, 5}, green);
    settle();
    // The second buffer goes after a few seconds. That is the last wakeup.
    const auto deadline = Loop::Clock::now() + 30s;
    int turns = 0;
    for (;;) {
        ASSERT_LT(Loop::Clock::now(), deadline);
        const auto before = Loop::Clock::now();
        loop->turn(12s);
        if (Loop::Clock::now() - before >= 12s) {
            break;
        }
        ++turns;
    }
    EXPECT_LE(turns, 8);
}

TEST_P(DesktopTest, FollowsTheScale) {
    Owner owner;
    const auto window = show(owner, bar(), red);
    for (const double scale : {1.5, 2.0, 1.25, 1.0}) {
        desktop->set_monitor("HEADLESS-1", true, scale);
        until([&] {
            return window->scale() == scale && connection->monitor("HEADLESS-1")->scale == scale;
        });
        const int width = static_cast<int>(1280 / scale);
        until([&] { return window->size().width == width; });
        settle();
        const auto picture = desktop->screenshot("HEADLESS-1");
        ASSERT_EQ(picture.width, 1280);
        const int bottom = static_cast<int>(30 * scale) - 1;
        expect_color("HEADLESS-1", 0, bottom, red);
        expect_color("HEADLESS-1", 1279, bottom, red);
        // Nothing is stretched: one pixel stays one pixel.
        owner.draw({101, 3, 1, 1}, green);
        expect_color("HEADLESS-1", 101, 3, green);
        expect_color("HEADLESS-1", 100, 3, red);
        expect_color("HEADLESS-1", 102, 3, red);
    }
}

TEST_P(DesktopTest, FollowsMonitorsThatComeAndGo) {
    struct Bar {
        Owner owner;
        std::unique_ptr<LayerWindow> window;
    };
    std::map<std::string, Bar> bars;
    int shown = 0;
    const auto add = [&](const Monitor &monitor) {
        auto &item = bars[monitor.name];
        item.owner.background = blue;
        item.window = std::make_unique<LayerWindow>(*connection, item.owner, bar(monitor.name));
        item.owner.window = item.window.get();
        EXPECT_TRUE(item.window->show());
        ++shown;
    };
    const auto added = connection->on_monitor_added.listen(add);
    const auto removed = connection->on_monitor_removed.listen(
        [&](const Monitor &monitor) { bars.erase(monitor.name); });
    for (const auto &monitor : connection->monitors()) {
        add(*monitor);
    }
    std::mt19937 random(5);
    // The client lags behind by a different amount each time.
    for (int round = 0; round < 60; ++round) {
        desktop->set_monitor("HEADLESS-2", round % 2 != 0);
        for (auto turns = random() % 5; turns > 0; --turns) {
            loop->turn(1ms);
            for (auto &[name, item] : bars) {
                item.window->request_frame();
            }
        }
        ASSERT_FALSE(lost) << *lost;
    }
    until([&] {
        return connection->monitors().size() == 2 && bars.size() == 2 &&
               bars.at("HEADLESS-2").owner.painted > 0;
    });
    expect_color("HEADLESS-2", 640, 15, blue);
    expect_color("HEADLESS-1", 640, 15, blue);
    EXPECT_GT(shown, 2);
}

TEST_P(DesktopTest, TellsWhereThePointerIsAndOpensAMenu) {
    Owner owner, menu_owner;
    const auto window = show(owner, bar(), red);
    Popup menu(*window, menu_owner, {.size = {100, 80}, .anchor = {200, 0, 50, 30}});
    menu_owner.window = &menu;
    menu_owner.background = green;
    owner.on_pointer = [&](const PointerEvent &event) {
        if (event.kind == PointerEvent::Kind::press) {
            auto options = menu.options();
            options.grab = event.action;
            EXPECT_TRUE(menu.change(options));
            EXPECT_TRUE(menu.show());
        }
    };
    move_pointer(210, 10);
    until([&] { return !owner.pointers.empty(); });
    move_pointer(220, 12);
    until([&] { return owner.pointers.back().x == 220 && owner.pointers.back().y == 12; });
    desktop->scroll(15, 1);
    until([&] { return owner.pointers.back().kind == PointerEvent::Kind::scroll; });
    EXPECT_EQ(owner.pointers.back().wheel_y, 120);
    EXPECT_DOUBLE_EQ(owner.pointers.back().scroll_y, 15);
    desktop->press(BTN_LEFT, true);
    desktop->press(BTN_LEFT, false);
    until([&] { return menu_owner.painted > 0; });
    expect_color("HEADLESS-1", 176, 31, green);
    expect_color("HEADLESS-1", 274, 109, green);
    // A click next to it closes it, because it has grabbed the input.
    move_pointer(900, 600);
    desktop->press(BTN_LEFT, true);
    desktop->press(BTN_LEFT, false);
    until([&] { return menu_owner.closes == 1; });
    EXPECT_FALSE(menu.visible());
    until([&] { return desktop->screenshot("HEADLESS-1").at(176, 60) != green; });
    EXPECT_TRUE(window->visible());
}

TEST_P(DesktopTest, LetsClicksThrough) {
    Owner owner, below;
    const auto lower = show(below, bar(), red);
    auto options = bar();
    options.layer = Layer::overlay;
    options.reserve = -1;
    const auto window = show(owner, options, green);
    expect_color("HEADLESS-1", 5, 5, green);
    window->set_input_area(std::vector<Area>{{0, 0, 100, 30}});
    settle();
    move_pointer(50, 5);
    until([&] { return !owner.pointers.empty(); });
    move_pointer(500, 5);
    until([&] { return !below.pointers.empty(); });
    EXPECT_EQ(owner.pointers.back().kind, PointerEvent::Kind::leave);
}

TEST_P(DesktopTest, OpensNormalWindows) {
    Owner owner;
    Toplevel window(*connection, owner, {.title = "Settings", .size = {400, 300}});
    owner.window = &window;
    owner.background = blue;
    EXPECT_TRUE(window.show());
    until([&] { return owner.painted > 0; });
    settle();
    EXPECT_FALSE(window.size().empty());
    const std::string monitors[] = {"HEADLESS-1", "HEADLESS-2"};
    until([&] {
        return std::ranges::any_of(monitors, [&](const auto &name) {
            return desktop->screenshot(name).at(640, 360) == blue;
        });
    });
    window.hide();
    settle();
}

TEST_P(DesktopTest, LocksAndUnlocks) {
    if (!connection->supports(Protocol::session_lock)) {
        GTEST_SKIP() << GetParam() << " has no lock screens";
    }
    bool locked = false, finished = false, unlocked = false;
    auto lock = SessionLock::request(
        *connection, {.locked = [&] { locked = true; }, .finished = [&] { finished = true; }});
    ASSERT_TRUE(lock);
    Owner first_owner, second_owner;
    first_owner.background = second_owner.background = green;
    LockWindow first(**lock, "HEADLESS-1", first_owner);
    LockWindow second(**lock, "HEADLESS-2", second_owner);
    first_owner.window = &first;
    second_owner.window = &second;
    EXPECT_TRUE(first.show());
    EXPECT_TRUE(second.show());
    until([&] { return locked; });
    expect_color("HEADLESS-1", 640, 360, green);
    expect_color("HEADLESS-2", 640, 360, green);
    desktop->set_monitor("HEADLESS-2", false);
    until([&] { return second_owner.closes == 1; });
    desktop->set_monitor("HEADLESS-2", true);
    until([&] { return connection->monitor("HEADLESS-2") != nullptr; });
    EXPECT_TRUE(second.show());
    expect_color("HEADLESS-2", 640, 360, green);
    (*lock)->unlock([&] { unlocked = true; });
    until([&] { return unlocked; });
    until([&] { return desktop->screenshot("HEADLESS-1").at(640, 360) != green; });
    EXPECT_FALSE(finished);
}

TEST_P(DesktopTest, SurvivesACompositorThatHangs) {
    Owner owner;
    const auto window = show(owner, bar(), red);
    desktop->signal(SIGSTOP);
    for (int i = 0; i < 100; ++i) {
        owner.draw({i, 0, 1, 1}, green);
        loop->turn(1ms);
    }
    const int painted = owner.painted;
    const auto before = Loop::Clock::now();
    loop->turn(200ms);
    EXPECT_GE(Loop::Clock::now() - before, 200ms);
    EXPECT_EQ(owner.painted, painted);
    desktop->signal(SIGCONT);
    expect_color("HEADLESS-1", 99, 0, green);
}

TEST_P(DesktopTest, SendsTheRestAsSoonAsThereIsRoom) {
    Owner owner;
    const auto window = show(owner, bar(), red);
    desktop->signal(SIGSTOP);
    // More than a socket holds, and nothing that gets an answer.
    for (int i = 0; i < 100000; ++i) {
        wl_surface_damage_buffer(window->surface(), 0, 0, 1, 1);
    }
    bool answered = false;
    connection->after_sync([&] { answered = true; });
    loop->turn(0ms);
    EXPECT_FALSE(answered);
    desktop->signal(SIGCONT);
    // Only the socket can wake the loop up.
    const auto before = Loop::Clock::now();
    while (!answered && Loop::Clock::now() - before < 10s) {
        loop->turn(10s);
    }
    EXPECT_TRUE(answered);
    EXPECT_LT(Loop::Clock::now() - before, 9s);
}

TEST_P(DesktopTest, NoticesTheEndOfTheCompositor) {
    expect_loss = true;
    for (const int signal : {SIGTERM, SIGKILL}) {
        Owner owner;
        auto window = show(owner, bar(), red);
        owner.draw({0, 0, 5, 5}, green);
        desktop->signal(signal);
        until([&] { return lost.has_value(); });
        EXPECT_FALSE(window->visible());
        window.reset();
        if (signal == SIGTERM) {
            // Another one takes over.
            desktop = test::Desktop::start(GetParam(), 2);
            auto connected = Connection::connect(*loop, desktop->socket());
            ASSERT_TRUE(connected);
            const auto old = std::move(connection);
            connection = std::move(*connected);
            lost.reset();
            listeners.lost =
                connection->on_lost.listen([this](const Error &error) { lost = error.message; });
            until([&] { return connection->ready(); });
        }
    }
}

// The demo is a program of its own.
TEST_P(DesktopTest, TheDemoFollowsThePointer) {
    const pid_t program = fork();
    if (program == 0) {
        setenv("WAYLAND_DISPLAY", desktop->socket(), 1);
        execl(MINNOW_DEMO, MINNOW_DEMO, nullptr);
        _exit(127);
    }
    constexpr std::uint32_t ground = 0xff20242c, box = 0xff4ea1ff;
    expect_color("HEADLESS-1", 640, 16, ground);
    // One bar for each monitor, not two below each other.
    for (const auto *monitor : {"HEADLESS-1", "HEADLESS-2"}) {
        expect_color(monitor, 640, 31, ground);
        EXPECT_NE(desktop->screenshot(monitor).at(640, 32), ground);
    }
    for (const int x : {300, 900, 5, 1279}) {
        move_pointer(x, 16);
        expect_color("HEADLESS-1", x, 16, box);
        expect_color("HEADLESS-1", 640, 16, ground);
    }
    // The box stays inside of the bar.
    expect_color("HEADLESS-1", 1257, 16, box);
    move_pointer(600, 400);
    expect_color("HEADLESS-1", 1279, 16, ground);
    kill(program, SIGTERM);
    int status = 0;
    waitpid(program, &status, 0);
    EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

INSTANTIATE_TEST_SUITE_P(Compositor, DesktopTest, testing::Values("sway", "labwc"),
                         [](const auto &info) { return info.param; });

} // namespace
} // namespace minnow::wayland
