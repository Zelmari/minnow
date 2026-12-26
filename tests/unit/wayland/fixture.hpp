#pragma once

#include "support/compositor.hpp"
#include "support/owner.hpp"
#include "text-input-unstable-v3-server.h"
#include "wayland/connection.hpp"
#include "wayland/window.hpp"
#include "xdg-shell-server.h"

#include <algorithm>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace minnow::wayland {

using namespace std::chrono_literals;

class WaylandTest : public testing::Test {
  protected:
    void SetUp() override { start({}); }

    void start(test::Compositor::Options options) {
        connection.reset();
        compositor = std::make_unique<test::Compositor>(*loop, std::move(options));
        connect();
    }
    void connect() {
        lost.reset();
        auto connected = Connection::connect(*loop, compositor->connect());
        ASSERT_TRUE(connected) << connected.error().message;
        connection = std::move(*connected);
        listeners.lost =
            connection->on_lost.listen([this](const Error &error) { lost = error.message; });
        listeners.problem = connection->on_problem.listen(
            [this](const Error &error) { problems.push_back(error.message); });
        until([this] { return connection->ready() || lost; });
        ASSERT_TRUE(connection->ready());
    }

    void TearDown() override {
        if (connection && !expect_loss) {
            EXPECT_FALSE(lost) << *lost;
            if (!lost) {
                settle();
                EXPECT_EQ(compositor->surfaces.size(), 0U) << "a window was left behind";
            }
        }
        connection.reset();
        EXPECT_EQ(compositor->faults, std::vector<std::string>());
        EXPECT_EQ(problems, expected_problems);
    }

    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            if (Loop::Clock::now() > deadline) {
                throw std::runtime_error("nothing happened");
            }
            loop->turn(50ms);
        }
    }
    // Runs until both sides have handled everything the other one said.
    void settle() {
        for (int i = 0; i < 3 && !lost; ++i) {
            bool done = false;
            connection->after_sync([&] { done = true; });
            until([&] { return done || lost; });
        }
    }

    // A bar at the top of the monitor.
    static LayerWindow::Options bar(int height = 30) {
        return {.name = "bar",
                .anchors = {.top = true, .left = true, .right = true},
                .size = {0, height},
                .reserve = height};
    }
    std::unique_ptr<LayerWindow> show(Owner &owner, LayerWindow::Options options) {
        auto window = std::make_unique<LayerWindow>(*connection, owner, std::move(options));
        owner.window = window.get();
        const auto shown = window->show();
        EXPECT_TRUE(shown) << shown.error().message;
        settle();
        return window;
    }
    // What is on the screen is what the owner drew.
    static void expect_picture(const test::Surface &surface, const Owner &owner) {
        EXPECT_EQ(surface.pixels, owner.size);
        EXPECT_TRUE(surface.content == owner.picture);
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    std::unique_ptr<test::Compositor> compositor;
    std::unique_ptr<Connection> connection;
    std::optional<std::string> lost;
    bool expect_loss = false;
    std::vector<std::string> problems, expected_problems;
    struct {
        Signal<const Error &>::Listener lost, problem;
    } listeners;
};

} // namespace minnow::wayland
