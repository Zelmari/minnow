#include "fixture.hpp"
#include "support/runaway.hpp"
#include "unit/service/notifying_app.hpp"

#include <algorithm>
#include <malloc.h>

namespace minnow::shell {
namespace {

std::string bar(std::string_view color, std::string_view more = "") {
    return R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        ui.bar { id = "main", height = 30, background = ")" +
           std::string(color) + R"(", content = function() return ui.row {} end }
    )" + std::string(more);
}

class ReloadTest : public ShellTest {
  protected:
    ReloadTest() { program = MINNOW; }

    // Waits for the reload that this change causes.
    void change(std::string_view text, const std::string &name = "init.lua") {
        write(text, name);
        until([this] { return shell->reloads() != seen; });
        seen = shell->reloads();
        settle();
    }
    bool reload() {
        std::optional<bool> result;
        shell->reload([&](bool worked) { result = worked; });
        until([&] { return result.has_value(); });
        seen = shell->reloads();
        settle();
        return *result;
    }
    // Messages are part of what these tests expect.
    std::vector<std::string> take_messages() { return std::exchange(messages, {}); }

    int seen = 0;
};

TEST_F(ReloadTest, ChangesTheContentOfTheSameWindow) {
    start(bar("#ff0000"));
    seen = shell->reloads();
    auto &before = window("minnow-main");
    EXPECT_EQ(before.pixel(5, 5), red);
    const int commits = before.painted;
    change(bar("#00ff00"));
    EXPECT_EQ(&window("minnow-main"), &before);
    EXPECT_EQ(before.pixel(5, 5), green);
    EXPECT_EQ(before.painted, commits + 1) << "nothing in between";
    EXPECT_EQ(compositor->surfaces.size(), 1U);
}

class RunawayTest : public ReloadTest, public testing::WithParamInterface<test::Runaway> {};
INSTANTIATE_TEST_SUITE_P(Configs, RunawayTest, testing::ValuesIn(test::runaways));

TEST_P(RunawayTest, DoesNotStopMinnow) {
    start(test::runaway_config(GetParam()));
    if (!GetParam().message.empty()) {
        ASSERT_FALSE(messages.empty());
        EXPECT_TRUE(messages.front().contains(GetParam().message)) << messages.front();
        messages.clear();
    }
    write(bar("#00ff00"));
    EXPECT_TRUE(reload());
    EXPECT_EQ(window("minnow-main").pixel(5, 5), green);
}

TEST_F(ReloadTest, RemovedSettingsGoBackToTheirDefault) {
    const test::Daemon daemon;
    setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address().c_str(), 1);
    setenv("DBUS_SYSTEM_BUS_ADDRESS", daemon.address().c_str(), 1);
    const auto config = [](std::string_view settings) {
        return R"(
            local minnow = require("minnow")
            local n = require("minnow.notifications")
            local system = require("minnow.system")
            local clipboard = require("minnow.clipboard")
            local network = require("minnow.network")
            minnow.command("settings", function()
              return table.concat({ n.timeout, n.resume_timeout, n.popup_limit, n.history_limit,
                n.image_size, tostring(n.paused), tostring(n.shows_links),
                tostring(n.takes_replies), tostring(n.plays_sounds), tostring(n.do_not_disturb),
                system.interval, clipboard.limit, network.scan_interval }, " ")
            end)
        )" + std::string(settings);
    };
    start(config(""));
    const auto usual = command("settings");
    EXPECT_TRUE(usual.starts_with("6")) << usual;
    write(config(R"(
        n.timeout = 3 n.resume_timeout = 4 n.popup_limit = 5 n.history_limit = 7 n.image_size = 32
        n.paused = true n.shows_links = true n.takes_replies = true n.plays_sounds = true
        n.do_not_disturb = true system.interval = 9 clipboard.limit = 11
        network.scan_interval = 60
    )"));
    EXPECT_TRUE(reload());
    const auto changed = command("settings");
    EXPECT_TRUE(changed.contains(" 5 7 32 true true true true true 9")) << changed;
    // One stays, the others go.
    write(config("n.popup_limit = 5"));
    EXPECT_TRUE(reload());
    auto expected_now = usual;
    expected_now.replace(expected_now.find(" 100 "), 5, " 5 ");
    // This one belongs to the user, who switches it with a button.
    expected_now.replace(expected_now.rfind("false"), 5, "true");
    EXPECT_EQ(command("settings"), expected_now);
}

TEST_F(ReloadTest, APopupBelowThePointerDoesNotStayForever) {
    const test::Daemon daemon;
    setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address().c_str(), 1);
    test::App app(*loop, daemon.address());
    const auto config = [](std::string_view more) {
        return R"(
            local minnow = require("minnow")
            local ui = require("minnow.ui")
            local n = require("minnow.notifications")
            n.resume_timeout = 0
            ui.bar { id = "main", height = 30, content = function()
              return ui.row { ui.each { items = function() return n.popups end, key = "id",
                function(item)
                  return ui.button { width = 50, height = 30, text = item.title,
                                     on_enter = function() item.paused = true end,
                                     on_leave = function() item.paused = false end }
                end } }
            end }
            minnow.command("state", function()
              return #n.popups .. " " .. tostring(n.all[1] and n.all[1].paused)
            end)
            minnow.command("ready", function() return tostring(n.available) end)
        )" + std::string(more);
    };
    start(config(""));
    until([&] { return command("ready") == "true"; });
    app.send_note({.title = "mail", .timeout = 1000});
    until([&] { return command("state") == "1 false"; });
    seat().enter(window("minnow-main"), 10, 10);
    until([&] { return command("state") == "1 true"; });
    // The pointer is still there, and the new config notices it too.
    EXPECT_TRUE(reload());
    until([&] { return command("state") == "1 true"; });
    // This one has no place for it that could tell.
    write(R"(
        local minnow = require("minnow")
        local n = require("minnow.notifications")
        minnow.command("state", function() return #n.popups .. " " .. tostring(n.all[1].paused) end)
        minnow.watch(function() return n.popups end)
    )");
    EXPECT_TRUE(reload());
    until([&] { return command("state") == "0 false"; });
}

TEST_F(ReloadTest, WindowsComeAndGo) {
    start(bar("#ff0000", R"(
        ui.bar { id = "old", height = 20, content = function() return ui.row {} end }
    )"));
    ASSERT_EQ(windows("minnow-old").size(), 1U);
    write(bar("#ff0000", R"(
        ui.bar { id = "new", height = 20, content = function() return ui.row {} end }
    )"));
    EXPECT_TRUE(reload());
    EXPECT_EQ(windows("minnow-old").size(), 0U);
    EXPECT_EQ(windows("minnow-new").size(), 1U);
    EXPECT_EQ(windows("minnow-main").size(), 1U);
    // Another size and place, but the same window.
    auto &before = window("minnow-main");
    write(R"(
        local ui = require("minnow.ui")
        ui.bar { id = "main", position = "bottom", height = 50, background = "#0000ff",
                 content = function() return ui.row {} end }
    )");
    EXPECT_TRUE(reload());
    EXPECT_EQ(&window("minnow-main"), &before);
    EXPECT_EQ(before.pixels.height, 50);
    EXPECT_EQ(before.pixel(5, 45), blue);
}

TEST_F(ReloadTest, AnotherKindOfWindowIsANewOne) {
    const auto config = [](const std::string &kind) {
        return bar("#ff0000",
                   "ui." + kind + R"( { id = "side", open = true, width = 50, height = 50,
                                 content = function() return ui.row {} end })");
    };
    start(config("panel"));
    EXPECT_EQ(windows("minnow-side").size(), 1U);
    write(config("window"));
    EXPECT_TRUE(reload());
    EXPECT_EQ(windows("minnow-side").size(), 0U);
    EXPECT_EQ(compositor->window_count(), 2U) << "the bar and a normal window";
}

TEST_F(ReloadTest, KeepsWhatTheUserHasOpened) {
    const auto config = [](std::string_view color) {
        return bar(color, R"(
            local side = ui.panel { id = "side", width = 50, height = 50,
                                    content = function() return ui.row {} end }
            local start = ui.panel { id = "start", width = 50, height = 50, open = true,
                                     content = function() return ui.row {} end }
            minnow.command("toggle", function() side:toggle() start:toggle() end)
        )");
    };
    start(config("#ff0000"));
    EXPECT_EQ(windows("minnow-side").size(), 0U);
    EXPECT_EQ(windows("minnow-start").size(), 1U);
    command("toggle");
    EXPECT_EQ(windows("minnow-side").size(), 1U);
    EXPECT_EQ(windows("minnow-start").size(), 0U);
    write(config("#00ff00"));
    EXPECT_TRUE(reload());
    EXPECT_EQ(windows("minnow-side").size(), 1U);
    EXPECT_EQ(windows("minnow-start").size(), 0U);
}

TEST_F(ReloadTest, ABrokenConfigChangesNothing) {
    start(bar("#ff0000"));
    seen = shell->reloads();
    auto &before = window("minnow-main");
    const int commits = before.painted;
    for (const std::string &broken : {
             std::string("this is not Lua"),
             bar("#0000ff", "ui.nonsense()"),
             bar("no color"),
             // Only a check of closed windows finds this one.
             bar("#0000ff", R"(
                 ui.panel { id = "p", content = function() return ui.text { colour = 1 } end }
             )"),
             std::string("while true do end"),
             std::string("error('stop')"),
             std::string("local ui = require('minnow.ui')\n"
                         "ui.lock_screen { content = function() return ui.row {} end }"),
         }) {
        change(broken);
        EXPECT_EQ(&window("minnow-main"), &before) << broken;
        EXPECT_EQ(before.painted, commits) << broken;
        EXPECT_FALSE(shell->problems().empty()) << broken;
        EXPECT_EQ(windows("minnow-message").size(), 1U) << broken;
        EXPECT_FALSE(take_messages().empty()) << broken;
    }
    change(bar("#00ff00"));
    EXPECT_EQ(before.pixel(5, 5), green);
    EXPECT_EQ(windows("minnow-message").size(), 0U);
    // An empty file is not broken.
    change("");
    EXPECT_EQ(compositor->window_count(), 0U);
}

// The check tries the panel, although it is closed and has nothing to show.
TEST_F(ReloadTest, ClosedWindowsMayWaitForTheirValues) {
    start(bar("#ff0000"));
    seen = shell->reloads();
    write(bar("#00ff00", R"(
        local shared = minnow.state { selected = nil }
        local current
        ui.panel { open = function() return shared.selected ~= nil end,
          content = function() return ui.column {
            ui.text { function() local s = shared.selected; return s.name end },
            ui.text { function() return current.name end },
          } end }
        minnow.command("choose", function(name)
          if name == "lamp" then
            current = { name = name }
            shared.selected = current
          end
        end)
    )"));
    EXPECT_TRUE(reload());
    EXPECT_EQ(window("minnow-main").pixel(5, 5), green);
    EXPECT_EQ(windows("minnow-message").size(), 0U);
}

// A program that takes the place of "minnow check".
class FakeCheckTest : public ReloadTest {
  protected:
    void check_with(std::string_view script) {
        const auto path = folder / "check";
        std::ofstream(path) << "#!/bin/sh\n" << script << "\n";
        std::filesystem::permissions(path, std::filesystem::perms::owner_all);
        program = path;
    }
    // Reloads a config that is fine itself.
    void expect_refusal(std::string_view script, std::string_view reason) {
        check_with(script);
        start(bar("#ff0000"));
        seen = shell->reloads();
        auto &before = window("minnow-main");
        write(bar("#00ff00"));
        EXPECT_FALSE(reload());
        EXPECT_EQ(before.pixel(5, 5), red);
        ASSERT_EQ(shell->problems().size(), 1U);
        const auto &problem = shell->problems().front();
        EXPECT_TRUE(problem.message.contains(reason)) << problem.message;
        EXPECT_EQ(problem.file, "init.lua");
        EXPECT_EQ(windows("minnow-message").size(), 1U);
    }
};

TEST_F(FakeCheckTest, ThatHangsKeepsTheOldConfig) {
    expect_refusal("exec sleep 60", "took too long");
    const auto lines = take_messages();
    ASSERT_EQ(lines.size(), 2U);
    EXPECT_TRUE(lines.front().contains("longer than usual")) << lines.front();
}

TEST_F(FakeCheckTest, ThatCrashesKeepsTheOldConfig) {
    expect_refusal("kill -SEGV $$", "crashed");
    take_messages();
}

TEST_F(FakeCheckTest, ThatMakesNoSenseKeepsTheOldConfig) {
    expect_refusal("echo nonsense; echo 'no memory left' >&2; exit 3", "no memory left");
    take_messages();
}

TEST_F(FakeCheckTest, ThatCannotStartIsLeftOut) {
    program = folder / "nothing";
    start(bar("#ff0000"));
    write(bar("#00ff00"));
    EXPECT_TRUE(reload());
    EXPECT_EQ(window("minnow-main").pixel(5, 5), green);
    EXPECT_EQ(take_messages().size(), 1U);
}

TEST_F(ReloadTest, WaitsForAFixAtTheStart) {
    start("local ui = require('missing')");
    seen = shell->reloads();
    EXPECT_EQ(shell->config(), nullptr);
    EXPECT_FALSE(take_messages().empty());
    auto &message = window("minnow-message");
    EXPECT_GT(message.pixels.width, 100);
    // The user has read it.
    click(message, 20, 20);
    EXPECT_EQ(compositor->window_count(), 0U);
    change("return 1", "missing.lua");
    EXPECT_NE(shell->config(), nullptr);
    change(bar("#00ff00"));
    EXPECT_EQ(window("minnow-main").pixel(5, 5), green);
}

TEST_F(ReloadTest, FollowsAllFilesOfTheConfig) {
    write("return '#ff0000'", "colors.lua");
    const std::string config = R"(
        local ui = require("minnow.ui")
        local color = require("colors")
        ui.bar { id = "main", height = 30, background = color,
                 content = function() return ui.row {} end }
    )";
    start(config);
    seen = shell->reloads();
    change("return '#00ff00'", "colors.lua");
    EXPECT_EQ(window("minnow-main").pixel(5, 5), green);
    // The way many editors save: a new file takes the place of the old one.
    write("return '#0000ff'", "colors.lua~");
    std::filesystem::rename(folder / "colors.lua~", folder / "colors.lua");
    until([this] { return shell->reloads() != seen; });
    settle();
    EXPECT_EQ(window("minnow-main").pixel(5, 5), blue);
}

TEST_F(ReloadTest, ForgetsFilesThatAreNoLongerUsed) {
    write("return '#00ff00'", "colors.lua");
    const std::string config = R"(
        local ui = require("minnow.ui")
        ui.bar { id = "main", height = 30, background = require("colors"),
                 content = function() return ui.row {} end }
    )";
    start(config);
    seen = shell->reloads();
    change(bar("#ff0000"));
    // Neither the old file nor one that was never used matters now.
    write("return '#0000ff'", "colors.lua");
    write("return 1", "notes.lua");
    for (const auto end = Loop::Clock::now() + 1s; Loop::Clock::now() < end;) {
        loop->turn(50ms);
    }
    EXPECT_EQ(shell->reloads(), seen);
    change(config);
    EXPECT_EQ(window("minnow-main").pixel(5, 5), blue);
}

TEST_F(ReloadTest, NoticesChangesWhileItReads) {
    // The config itself changes a file that it has just read.
    write("return '#ff0000'", "colors.lua");
    start(R"(
        local ui = require("minnow.ui")
        local color = require("colors")
        if color == "#ff0000" then
          local file = io.open(")" +
          (folder / "colors.lua").string() + R"(", "w")
          file:write("return '#00ff00'")
          file:close()
        end
        ui.bar { id = "main", height = 30, background = color,
                 content = function() return ui.row {} end }
    )");
    until([this] { return window("minnow-main").pixel(5, 5) == green; });
}

TEST_F(ReloadTest, NoticesChangesWhileItChecks) {
    // A new file, and one in a folder that nothing has been loaded from so far.
    // The first check ends with a mistake, but by then it is corrected.
    std::filesystem::create_directory(folder / "parts");
    write("nonsense", "parts/color.lua");
    write("#!/bin/sh\n" MINNOW " \"$@\"\n"
          "cd " +
              folder.string() +
              "\n"
              "for file in color.lua parts/color.lua; do\n"
              "  grep -qs 00ff00 $file || echo 'return \"#00ff00\"' > $file\n"
              "done\n",
          "check");
    std::filesystem::permissions(folder / "check", std::filesystem::perms::owner_all);
    program = (folder / "check").string();
    start(bar("#ff0000"));
    for (const std::string name : {"parts.color", "color"}) {
        std::filesystem::remove(folder / "color.lua");
        write(bar("#ff0000", "ui.bar { id = 'new', height = 30, background = require('" + name +
                                 "'), content = function() return ui.row {} end }"));
        until([this] { return windows("minnow-new").size() == 1; });
        settle();
        EXPECT_EQ(window("minnow-new").pixel(5, 5), green);
        change(bar("#ff0000"));
        until([this] { return windows("minnow-new").empty(); });
    }
    take_messages();
}

TEST_F(ReloadTest, MistakesWhileRunningAreShown) {
    start(bar("#ff0000", R"(
        minnow.command("fail", function() minnow.after(0.01, function() error("oh no") end) end)
    )"));
    command("fail");
    until([this] { return !shell->problems().empty(); });
    settle();
    EXPECT_EQ(windows("minnow-message").size(), 1U);
    const auto lines = take_messages();
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_TRUE(lines.front().contains("oh no")) << lines.front();
}

TEST_F(ReloadTest, InputGoesOnWithoutNewEvents) {
    // The compositor doesn't know about reloads, so it doesn't say again where
    // the pointer and the keyboard are.
    const auto config = [](const std::string &name) {
        return bar("#ff0000", R"(
            local state = minnow.state { said = "", clicks = 0 }
            ui.panel { id = "side", width = 100, height = 60, open = true, keyboard = "on_click",
              content = function()
                return ui.column {
                  ui.entry { height = 30, autofocus = true, color = "#00ff00",
                             on_change = function(text) state.said = ")" +
                                  name + R"( " .. text end },
                  ui.button { height = 30, width = 100, hover = { background = "#0000ff" },
                              on_click = function() state.clicks = state.clicks + 1 end },
                }
              end }
            minnow.command("said", function() return state.said end)
            minnow.command("clicks", function() return tostring(state.clicks) end)
        )");
    };
    start(config("old"));
    auto &side = window("minnow-side");
    seat().focus(side);
    settle();
    const auto has_caret = [&] { return std::ranges::contains(side.content, green); };
    EXPECT_TRUE(has_caret());
    tap_key(KEY_A);
    EXPECT_EQ(command("said"), "old a");
    seat().enter(side, 50, 45);
    settle();
    EXPECT_EQ(side.pixel(50, 45), blue);

    write(config("new"));
    EXPECT_TRUE(reload());
    EXPECT_EQ(&window("minnow-side"), &side);
    EXPECT_TRUE(has_caret());
    tap_key(KEY_B);
    EXPECT_EQ(command("said"), "new b");
    EXPECT_EQ(side.pixel(50, 45), blue) << "the pointer is still there";
    press();
    EXPECT_EQ(command("clicks"), "1");
}

TEST_F(ReloadTest, TooltipsBelongToTheirElement) {
    const std::string config = R"(
        local ui = require("minnow.ui")
        ui.bar { id = "main", height = 30, content = function()
          return ui.row { ui.box { width = 50, height = 30, tooltip = "Explains it" } }
        end }
    )";
    // The bar, and a tooltip if there is one.
    const auto shown = [this] { return compositor->window_count(); };
    start(config);
    seat().enter(window("minnow-main"), 10, 10);
    until([&] { return shown() == 2; });
    // The new element is below the pointer too, but the pointer leaves it.
    EXPECT_TRUE(reload());
    until([&] { return shown() == 2; });
    EXPECT_TRUE(reload());
    seat().leave(window("minnow-main"));
    until([&] { return shown() == 1; });

    seat().enter(window("minnow-main"), 10, 10);
    until([&] { return shown() == 2; });
    write(bar("#ff0000"));
    EXPECT_TRUE(reload());
    EXPECT_EQ(shown(), 1U) << "the element is gone";
}

TEST_F(ReloadTest, TheConfigCanReload) {
    start(bar("#ff0000", "minnow.command('again', minnow.reload)"));
    auto &before = window("minnow-main");
    seen = shell->reloads();
    command("again");
    until([this] { return shell->reloads() != seen; });
    settle();
    EXPECT_EQ(&window("minnow-main"), &before);
}

TEST_F(ReloadTest, DoesNotGrow) {
    program.clear(); // the check is another program
    start(bar("#ff0000", R"(
        ui.panel { id = "side", width = 200, height = 100, open = true, content = function()
            return ui.column { ui.text { "Hello" }, ui.button { "Press", on_click = print } }
        end }
    )"));
    const auto used = [] { return mallinfo2().uordblks; };
    std::size_t before = 0;
    for (int i = 0; i < 300; ++i) {
        EXPECT_TRUE(reload());
        if (i == 50) {
            before = used();
        }
    }
    EXPECT_LT(used(), before + 20'000);
    EXPECT_EQ(compositor->surfaces.size(), 2U);
}

} // namespace
} // namespace minnow::shell
