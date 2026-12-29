#include "ext-idle-notify-v1-server.h"
#include "fixture.hpp"

#include <algorithm>
#include <atomic>
#include <thread>

namespace minnow::shell {
namespace {

// minnow.idle and minnow.monitors in a config. The compositor of the test says when
// the user is away.
class IdleTest : public ShellTest {
  protected:
    void TearDown() override {
        ShellTest::TearDown();
        unsetenv("DBUS_SESSION_BUS_ADDRESS");
    }
    test::Idle &timer(std::uint32_t after) const {
        const auto found = std::ranges::find_if(
            compositor->idles, [&](const auto &idle) { return idle->timeout == after; });
        if (found == compositor->idles.end()) {
            throw std::runtime_error("no timer for " + std::to_string(after));
        }
        return **found;
    }
    void leave(std::uint32_t after) {
        ext_idle_notification_v1_send_idled(timer(after).resource);
        settle();
    }
    void come_back(std::uint32_t after) {
        ext_idle_notification_v1_send_resumed(timer(after).resource);
        settle();
    }
    // What the config has printed since the last time.
    std::string log() {
        std::string text;
        for (const auto &message : std::exchange(messages, {})) {
            text += message + "|";
        }
        return text;
    }
    void reload(std::string_view text) {
        write(text);
        const int seen = shell->reloads();
        shell->reload();
        until([&] { return shell->reloads() != seen; });
        settle();
    }
    static std::string usual(const std::string &name) {
        return R"(
            local minnow = require("minnow")
            local idle = require("minnow.idle")
            local monitors = require("minnow.monitors")
            local function say(text) return function() print(")" +
               name + R"( " .. text) end end
            local dim = idle.watch { after = 300, on_idle = say("dim"), on_return = say("bright") }
            idle.watch { after = 600, on_idle = say("lock") }
            local off = idle.watch { after = 900 }
            minnow.watch(function() monitors.asleep = off.idle end)
            minnow.watch(function() print("dim.idle", dim.idle) end)
        )";
    }
};

TEST_F(IdleTest, CostsNothingUnlessItIsUsed) {
    start(R"(
        local idle, monitors, lock =
          require("minnow.idle"), require("minnow.monitors"), require("minnow.lock")
        require("minnow").command("look", function() print(idle.available, monitors.can_sleep) end)
    )");
    EXPECT_TRUE(compositor->idles.empty());
    command("look");
    EXPECT_EQ(log(), "true\ttrue|");
    EXPECT_TRUE(compositor->idles.empty());
    EXPECT_TRUE(compositor->powers.empty());
    EXPECT_EQ(compositor->power_requests, 0);
    EXPECT_EQ(compositor->window_count(), 0U);
}

TEST_F(IdleTest, SeveralTimesAtOnce) {
    start(usual("a"));
    EXPECT_EQ(compositor->idles.size(), 3U);
    EXPECT_EQ(log(), "dim.idle\tfalse|");
    leave(300'000);
    EXPECT_EQ(log(), "a dim|dim.idle\ttrue|");
    leave(600'000);
    EXPECT_EQ(log(), "a lock|");
    EXPECT_FALSE(compositor->asleep["TEST-1"]);
    leave(900'000);
    EXPECT_TRUE(compositor->asleep["TEST-1"]);
    come_back(900'000);
    come_back(600'000);
    come_back(300'000);
    EXPECT_FALSE(compositor->asleep["TEST-1"]);
    EXPECT_EQ(log(), "a bright|dim.idle\tfalse|");
}

TEST_F(IdleTest, AReloadKeepsTheTime) {
    start(usual("a"));
    leave(300'000);
    leave(900'000);
    log();
    const auto *before = timer(300'000).resource;
    const int requests = compositor->power_requests;
    reload(usual("b"));
    EXPECT_EQ(timer(300'000).resource, before);
    EXPECT_EQ(compositor->idles.size(), 3U);
    EXPECT_EQ(log(), "dim.idle\ttrue|") << "on_idle does not run again";
    EXPECT_TRUE(compositor->asleep["TEST-1"]) << "the monitors stay off";
    EXPECT_EQ(compositor->power_requests, requests);
    come_back(900'000);
    come_back(300'000);
    EXPECT_EQ(log(), "b bright|dim.idle\tfalse|");
    EXPECT_FALSE(compositor->asleep["TEST-1"]);
}

// Nobody would turn them on.
TEST_F(IdleTest, AConfigWithoutItLeavesNothingBehind) {
    start(usual("a") + "idle.keep_awake = true");
    leave(900'000);
    log();
    EXPECT_TRUE(compositor->asleep["TEST-1"]);
    EXPECT_EQ(compositor->inhibitors.size(), 1U);
    reload("");
    EXPECT_FALSE(compositor->asleep["TEST-1"]);
    EXPECT_TRUE(compositor->idles.empty());
    EXPECT_TRUE(compositor->inhibitors.empty());
}

TEST_F(IdleTest, TheEndOfMinnowTurnsTheMonitorsOn) {
    start(usual("a"));
    leave(900'000);
    log();
    EXPECT_TRUE(compositor->asleep["TEST-1"]);
    // Requests that a compositor has not read by the end of a program are lost.
    std::atomic<bool> over = false;
    std::thread other([&] {
        std::this_thread::sleep_for(100ms);
        while (!over) {
            compositor->read_requests();
            std::this_thread::sleep_for(1ms);
        }
    });
    shell.reset();
    over = true;
    other.join();
    EXPECT_FALSE(compositor->asleep["TEST-1"]);
}

TEST_F(IdleTest, CanIgnoreWhoKeepsItAwake) {
    start(R"(
        local idle = require("minnow.idle")
        idle.watch { after = 60 }
        idle.watch { after = 60 }
        idle.watch { after = 60, ignore_keep_awake = true }
        idle.watch { after = 0.5 }
    )");
    ASSERT_EQ(compositor->idles.size(), 3U) << "those with the same time share a timer";
    EXPECT_FALSE(compositor->idles[0]->input_only);
    EXPECT_TRUE(compositor->idles[1]->input_only);
    EXPECT_EQ(compositor->idles[2]->timeout, 500U);
}

TEST_F(IdleTest, FunctionsMayStopAnyWatch) {
    start(R"(
        local minnow, idle = require("minnow"), require("minnow.idle")
        local first, second
        first = idle.watch { after = 60, on_idle = function()
          print("first")
          first:stop()
          second:stop()
          print(first.idle, second.idle, first.exists)
        end }
        second = idle.watch { after = 60, on_idle = function() print("second") end,
                              on_return = function() print("back") end }
        minnow.watch(function() print("second.idle", second.idle) end)
        minnow.command("stop", function() first:stop() end)
    )");
    log();
    leave(60'000);
    EXPECT_EQ(log(), "first|false\tfalse\ttrue|second.idle\tfalse|");
    EXPECT_TRUE(compositor->idles.empty());
    command("stop"); // once more
}

TEST_F(IdleTest, EndsWithItsPartOfTheConfig) {
    start(R"(
        local minnow, ui, idle = require("minnow"), require("minnow.ui"), require("minnow.idle")
        local kept
        local popup = ui.window { id = "w", open = false, content = function()
          kept = idle.watch { after = 60, on_idle = function() print("idle") end }
          return ui.box {}
        end }
        minnow.command("open", function() popup:open() end)
        minnow.command("reload", function() minnow.reload() end)
        minnow.command("exists", function() print(kept.exists) end)
    )");
    EXPECT_TRUE(compositor->idles.empty());
    command("open");
    EXPECT_EQ(compositor->idles.size(), 1U);
    leave(60'000);
    EXPECT_EQ(log(), "idle|");
    reload("print('new')");
    EXPECT_EQ(log(), "new|");
    EXPECT_TRUE(compositor->idles.empty());
}

TEST_F(IdleTest, InputDevicesComeAndGo) {
    compositor =
        std::make_unique<test::Compositor>(*loop, test::Compositor::Options{.seat = false});
    start(R"(
        require("minnow.idle").watch { after = 60, on_idle = function() print("idle") end,
                                       on_return = function() print("return") end }
    )");
    EXPECT_TRUE(compositor->idles.empty());
    auto &first = compositor->add_seat(WL_SEAT_CAPABILITY_POINTER);
    until([&] { return compositor->idles.size() == 1; });
    leave(60'000);
    EXPECT_EQ(log(), "idle|");
    // Nobody can come back to this one.
    compositor->remove_seat(first);
    until([&] { return !messages.empty(); });
    EXPECT_EQ(log(), "return|");
    settle();
    EXPECT_TRUE(compositor->idles.empty());
    compositor->add_seat(WL_SEAT_CAPABILITY_POINTER);
    until([&] { return compositor->idles.size() == 1; });
    leave(60'000);
    EXPECT_EQ(log(), "idle|");
}

TEST_F(IdleTest, SaysWhatTheCompositorLacks) {
    compositor = std::make_unique<test::Compositor>(
        *loop,
        test::Compositor::Options{.without = {"ext_idle_notifier_v1", "zwp_idle_inhibit_manager_v1",
                                              "zwlr_output_power_manager_v1"}});
    start(R"(
        local minnow = require("minnow")
        local idle, monitors = require("minnow.idle"), require("minnow.monitors")
        print(idle.available, monitors.can_sleep)
        monitors.asleep = false
        idle.keep_awake = false
        minnow.command("fail", function()
          for _, action in ipairs {
            function() idle.watch { after = 60 } end,
            function() idle.keep_awake = true end,
            function() monitors.asleep = true end,
          } do
            local worked, problem = pcall(action)
            print(worked, tostring(problem))
          end
          print(idle.keep_awake, monitors.asleep)
        end)
    )");
    EXPECT_EQ(log(), "false\tfalse|");
    command("fail");
    const auto text = log();
    for (const char *name : {"ext_idle_notifier_v1", "zwp_idle_inhibit_manager_v1",
                             "zwlr_output_power_manager_v1", "false\tfalse|"}) {
        EXPECT_TRUE(text.contains(name)) << text;
    }
}

TEST_F(IdleTest, KeepsAwakeWhileTheConfigSaysSo) {
    start(R"(
        local minnow, idle = require("minnow"), require("minnow.idle")
        minnow.watch(function() print(idle.keep_awake) end)
        minnow.command("set", function(value) idle.keep_awake = value == "on" end)
    )");
    command("set", "on");
    until([&] { return compositor->inhibitors.size() == 1; });
    command("set", "on");
    EXPECT_EQ(compositor->inhibitors.size(), 1U);
    command("set", "off");
    EXPECT_TRUE(compositor->inhibitors.empty());
    EXPECT_EQ(compositor->window_count(), 0U);
    EXPECT_EQ(log(), "false|true|false|");
}

} // namespace
} // namespace minnow::shell
