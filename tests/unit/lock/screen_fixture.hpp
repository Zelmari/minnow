#pragma once

#include "ext-session-lock-v1-server.h"
#include "fixture.hpp"
#include "lock/screen.hpp"
#include "support/compositor.hpp"

#include <algorithm>
#include <csignal>
#include <functional>
#include <linux/input-event-codes.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <wayland-server-protocol.h>
#include <xkbcommon/xkbcommon.h>

namespace minnow::lock {

// A lock screen on a compositor that does what the test says.
class ScreenTest : public LoopTest {
  protected:
    void SetUp() override {
        std::signal(SIGPIPE, SIG_IGN);
        play("hPassword: |read|expect abc|y|exit 0");
        seat().keymap = american();
    }
    void TearDown() override {
        screen.reset();
        connection.reset();
        EXPECT_EQ(compositor.faults, std::vector<std::string>());
    }

    static std::string american() {
        const xkb_rule_names names{.rules = "evdev",
                                   .model = "pc105",
                                   .layout = "us",
                                   .variant = nullptr,
                                   .options = nullptr};
        auto *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        auto *keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
        char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
        std::string result = text;
        std::free(text); // NOLINT(cppcoreguidelines-no-malloc)
        xkb_keymap_unref(keymap);
        xkb_context_unref(context);
        return result;
    }
    test::Seat &seat() { return *compositor.seats.at(0); }

    // Asks for the lock. The compositor has not granted it yet.
    void start() {
        auto connected = wayland::Connection::connect(*loop, compositor.connect());
        ASSERT_TRUE(connected);
        connection = std::move(*connected);
        Screen::Options options{
            .auth_program = auth,
            .locked = [this] { ++locked; },
            .ended =
                [this](Screen::End end) {
                    ended = end;
                    unlocked_at_end = compositor.lock.unlocked;
                },
            .problem = [this](const Error &error) { problems.push_back(error.message); }};
        options.look = look;
        screen = std::make_unique<Screen>(*connection, std::move(options));
    }
    void lock() {
        start();
        until([&] { return shown() == compositor.outputs.size(); });
        compositor.lock.locked = true;
        ext_session_lock_v1_send_locked(compositor.lock.resource);
        until([&] { return locked > 0; });
        seat().focus(*compositor.window());
        seat().modifiers(0);
        settle();
    }
    // Lock windows with something on them.
    std::size_t shown() const {
        return static_cast<std::size_t>(
            std::ranges::count_if(compositor.surfaces, [](const auto &item) {
                return item->role == test::Surface::Role::lock && item->mapped;
            }));
    }
    void settle() {
        for (int i = 0; i < 5; ++i) {
            bool done = false;
            connection->after_sync([&] { done = true; });
            until([&] { return done || ended == Screen::End::lost; });
        }
    }
    void pass(Loop::Duration time) {
        const auto end = Loop::Clock::now() + time;
        while (Loop::Clock::now() < end) {
            loop->turn(5ms);
        }
    }
    void type(const std::vector<std::uint32_t> &keys) {
        for (const auto key : keys) {
            seat().key(key, true);
            seat().key(key, false);
        }
        settle();
    }

    test::Compositor compositor{*loop};
    std::unique_ptr<wayland::Connection> connection;
    std::function<std::unique_ptr<Look>(shell::Toolkit &)> look;
    std::string auth = MINNOW_FAKE;
    std::unique_ptr<Screen> screen;
    int locked = 0;
    std::optional<Screen::End> ended;
    bool unlocked_at_end = false;
    std::vector<std::string> problems;
};

} // namespace minnow::lock
