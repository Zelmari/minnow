#pragma once

#include "base/loop.hpp"
#include "support/desktop.hpp"
#include "support/owner.hpp"
#include "wayland/connection.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace minnow::wayland {

using namespace std::chrono_literals;

inline constexpr std::uint32_t red = 0xffff0000, green = 0xff00ff00, blue = 0xff0000ff;

// Runs each test on a real compositor that has two monitors and no screen.
class DesktopTest : public testing::TestWithParam<const char *> {
  protected:
    virtual std::string compositor() const { return GetParam(); }

    void SetUp() override {
        // The programs here are quick. A test that hangs should say so.
        desktop = test::Desktop::start(compositor(), 2, nullptr, false, drawing);
        if (desktop == nullptr) {
            GTEST_SKIP() << compositor() << " is not installed";
        }
        auto connected = Connection::connect(*loop, desktop->socket());
        ASSERT_TRUE(connected) << connected.error().message;
        connection = std::move(*connected);
        listeners.lost =
            connection->on_lost.listen([this](const Error &error) { lost = error.message; });
        listeners.problem = connection->on_problem.listen(
            [this](const Error &error) { EXPECT_EQ(error.message, expected_problem); });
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
    std::string expected_problem;
    test::Desktop::Drawing drawing = test::Desktop::Drawing::cpu;
    struct {
        Signal<const Error &>::Listener lost, problem;
    } listeners;
};

} // namespace minnow::wayland
