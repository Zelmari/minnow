#include "fixture.hpp"
#include "support/runaway.hpp"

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

TEST_F(ReloadTest, StaysAliveWithConfigsThatNeverEnd) {
    for (const auto &runaway : test::runaways) {
        messages.clear();
        start(test::runaway_config(runaway));
        if (runaway.message.empty()) {
            EXPECT_EQ(messages, expected) << runaway.text;
        } else {
            ASSERT_FALSE(messages.empty()) << runaway.text;
            EXPECT_TRUE(messages.front().contains(runaway.message)) << messages.front();
        }
        messages.clear();
        // It still works, and a better config replaces this one.
        write(bar("#00ff00"));
        EXPECT_TRUE(reload()) << runaway.text;
        EXPECT_EQ(window("minnow-main").pixel(5, 5), green) << runaway.text;
        messages.clear();
        shell.reset();
    }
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
