#include "fixture.hpp"

#include <algorithm>

// The message about mistakes in a config, as the config wants it.
namespace minnow::shell {
namespace {

constexpr std::string_view name = "minnow-message";
constexpr std::string_view broken = "this is no Lua";

class MistakesTest : public ShellTest {
  protected:
    MistakesTest() { program = MINNOW; }

    static std::string config(std::string_view mistakes, std::string_view more = "") {
        return "local minnow, ui = require('minnow'), require('minnow.ui')\n"
               "ui.defaults { mistakes = {" +
               std::string(mistakes) + "} }\n" + std::string(more);
    }
    bool reload(std::string_view text) {
        write(text);
        std::optional<bool> result;
        shell->reload([&](bool worked) { result = worked; });
        until([&] { return result.has_value(); });
        settle();
        return *result;
    }
    void start_and_break(std::string_view mistakes) {
        start(config(mistakes));
        ASSERT_EQ(take_messages(), std::vector<std::string>());
        ASSERT_FALSE(reload(broken));
        EXPECT_FALSE(take_messages().empty()) << "mistakes are always in the log";
    }
    void turn_for(Loop::Duration time) {
        for (const auto end = Loop::Clock::now() + time; Loop::Clock::now() < end;) {
            loop->turn(20ms);
        }
        settle();
    }
    std::vector<std::string> take_messages() { return std::exchange(messages, {}); }
    static bool shows(const test::Surface &surface, std::uint32_t color) {
        return std::ranges::contains(surface.content, color);
    }
};

TEST_F(MistakesTest, LookLikeMinnowWantsWithoutAConfig) {
    start(broken);
    EXPECT_FALSE(take_messages().empty());
    const auto &message = window(name);
    EXPECT_EQ(message.pixel(6, message.pixels.height / 2), 0xff2a1c20);
    EXPECT_EQ(message.layer.top, 12);
    EXPECT_EQ(message.layer.right, 12);
    EXPECT_EQ(message.layer.layer, 3U);
}

TEST_F(MistakesTest, LookLikeTheLastConfigThatWorked) {
    start_and_break(R"(position = "bottom_left", margin = 30, layer = "top",
                       background = function() return "#0000ff" end, border_width = 0, radius = 0,
                       width = 300, padding = 5)");
    const auto &message = window(name);
    EXPECT_EQ(message.pixel(1, 1), blue);
    EXPECT_EQ(message.pixels.width, 300);
    EXPECT_EQ(message.layer.bottom, 30);
    EXPECT_EQ(message.layer.left, 30);
    EXPECT_EQ(message.layer.layer, 2U);
    // One that is broken in another way changes nothing about that.
    EXPECT_FALSE(reload(config("background = '#ff0000'", "error('no')")));
    EXPECT_EQ(window(name).pixel(1, 1), blue);
    EXPECT_TRUE(reload(config("")));
    EXPECT_TRUE(windows(name).empty());
    take_messages();
}

TEST_F(MistakesTest, HaveShadows) {
    start_and_break(R"(position = "top_left", margin = 30, background = "#0000ff", border_width = 0,
                       radius = 0, width = 300,
                       shadow = { y = 4, blur = 8, color = "#000000" })");
    const auto &message = window(name);
    EXPECT_EQ(message.pixels.width, 300 + 2 * 13);
    EXPECT_EQ(message.layer.left, 30 - 13);
    EXPECT_EQ(message.layer.top, 30 - 9);
    EXPECT_EQ(message.pixel(13, 9), blue);
    EXPECT_NE(message.pixel(12, 9), blue);
}

TEST_F(MistakesTest, CanBeReadWhateverTheColorOfOtherTextsIs) {
    start("require('minnow.ui').defaults { all = { color = '#202020' }, text = { color = '#202020' "
          "} }");
    EXPECT_FALSE(reload(broken));
    const auto &pixels = window(name).content;
    EXPECT_TRUE(std::ranges::any_of(
        pixels, [](std::uint32_t pixel) { return (pixel >> 8U & 0xffU) > 0xa0; }));
    take_messages();
}

TEST_F(MistakesTest, NeedNotBeShown) {
    start_and_break("visible = false");
    EXPECT_TRUE(windows(name).empty());
    EXPECT_FALSE(shell->problems().empty());
}

TEST_F(MistakesTest, CanGoByThemselves) {
    const auto before = Loop::Clock::now();
    start_and_break("timeout = 0.3");
    until([this] { return windows(name).empty(); });
    EXPECT_GE(Loop::Clock::now() - before, 300ms);
    take_messages();
}

TEST_F(MistakesTest, AppearOnTheMonitorsOfTheConfig) {
    compositor->add_output({.compositor = *compositor, .name = "SECOND", .x = 1920});
    start_and_break("monitor = 'all'");
    ASSERT_EQ(windows(name).size(), 2U);
    click(*windows(name).front(), 20, 20);
    EXPECT_TRUE(windows(name).empty()) << "one click is enough for all";
    EXPECT_TRUE(reload(config("monitor = 'SECOND'")));
    EXPECT_FALSE(reload(broken));
    EXPECT_EQ(windows(name).size(), 1U);
    EXPECT_TRUE(reload(config("monitor = 'NONE'")));
    EXPECT_FALSE(reload(broken));
    EXPECT_EQ(windows(name).size(), 1U) << "better there than nowhere";
    take_messages();
}

TEST_F(MistakesTest, SayWhatTheConfigWants) {
    start(config(R"(content = function(message)
            local first = message.mistakes[1]
            print(message.kind, #message.mistakes, first.file, first.line, message.title)
            return ui.button { width = 90, height = 40, background = "#00ff00",
                               on_click = function() print("clicked") end }
        end, padding = 0, border_width = 0, radius = 0)"));
    EXPECT_FALSE(reload(broken));
    const auto lines = take_messages();
    EXPECT_TRUE(std::ranges::contains(lines, "mistakes\t2\tinit.lua\t1\tThe config has a mistake"))
        << testing::PrintToString(lines);
    auto &message = window(name);
    EXPECT_EQ(message.pixels.width, 90);
    EXPECT_EQ(message.pixel(5, 5), green);
    click(message, 5, 5);
    EXPECT_EQ(take_messages(), std::vector<std::string>{"clicked"});
    EXPECT_TRUE(windows(name).empty());
}

TEST_F(MistakesTest, KeepTheirContentUntilTheNextConfigIsThere) {
    start(R"(
        local minnow, ui = require("minnow"), require("minnow.ui")
        local shared = minnow.state { color = "#00ff00" }
        ui.defaults { mistakes = {
          content = function()
            return ui.box { width = 90, height = 40,
                            background = function() return shared.color end }
          end,
          padding = 0, border_width = 0, radius = 0, leave = { opacity = 0 }, transition = 0.2,
        } }
        minnow.command("blue", function() shared.color = "#0000ff" end)
    )");
    EXPECT_FALSE(reload(broken));
    until([this] { return window(name).pixel(5, 5) == green; });
    command("blue");
    until([this] { return window(name).pixel(5, 5) == blue; });
    EXPECT_TRUE(reload(config("")));
    until([this] { return windows(name).empty(); });
    take_messages();
}

// Mistakes that no check finds, because they depend on the message.
class BrokenContentTest : public MistakesTest, public testing::WithParamInterface<const char *> {};
INSTANTIATE_TEST_SUITE_P(
    Contents, BrokenContentTest,
    testing::Values(
        "if bad then error('oh no') end return ui.text { 'fine' }",
        "return ui.box { width = function() if bad then error('oh no') end return 5 end }",
        "if bad then return nil end return ui.text { 'fine' }"));

TEST_P(BrokenContentTest, IsLeftOut) {
    start(config(std::string("background = '#0000ff', content = function(message) "
                             "local bad = message.text:find('syntax') ") +
                 GetParam() + " end"));
    take_messages();
    for (int i = 0; i < 2; ++i) {
        EXPECT_FALSE(reload(broken));
        const auto &message = window(name);
        EXPECT_GT(message.pixels.width, 100);
        EXPECT_TRUE(shows(message, blue)) << "the rest of it still counts";
        EXPECT_EQ(take_messages().size(), i == 0 ? 3U : 2U) << "its own mistake is said once";
    }
}

// A failed reload makes the content of the message again.
class EndlessContentTest : public MistakesTest, public testing::WithParamInterface<const char *> {};
INSTANTIATE_TEST_SUITE_P(
    Contents, EndlessContentTest,
    testing::Values("minnow.after(0, function() if bad then error('late') end end)",
                    "minnow.after(0, function() minnow.reload() end)", "minnow.reload()"));

TEST_P(EndlessContentTest, IsNotMadeAgainAndAgain) {
    start(config(std::string("content = function(message) print('made') "
                             "local bad = message.text:find('syntax') ") +
                 GetParam() +
                 " return ui.box { width = 90, height = 40 } end, padding = 0, "
                 "border_width = 0"));
    take_messages();
    EXPECT_FALSE(reload(broken));
    const int reloads = shell->reloads();
    turn_for(500ms);
    // The change of the file can cause one more reload, and the content another one.
    EXPECT_LE(std::ranges::count(take_messages(), "made"), 6);
    EXPECT_LE(shell->reloads(), reloads + 2);
    EXPECT_EQ(window(name).pixels.width, 90) << "it is still the one of the config";
}

TEST_F(MistakesTest, AreNotMadeAgainForAReloadThatTheirContentAskedFor) {
    start(config("content = function() print('made') minnow.reload() "
                 "return ui.box { width = 90, height = 40 } end"));
    take_messages();
    EXPECT_FALSE(reload(broken));
    turn_for(500ms); // the change of the file
    const auto made = std::ranges::count(take_messages(), "made");
    EXPECT_GE(made, 1);
    const int reloads = shell->reloads();
    until([&] { return shell->reloads() > reloads; });
    turn_for(1500ms);
    EXPECT_EQ(shell->reloads(), reloads + 1);
    EXPECT_EQ(std::ranges::count(take_messages(), "made"), 0);
    EXPECT_EQ(windows(name).size(), 1U);
}

// The mistake is in a file that Minnow does not watch, but the config does.
TEST_F(MistakesTest, GoWhenAReloadThatTheConfigAskedForWorks) {
    std::filesystem::create_directory(folder / "other");
    write("one", "other/theme");
    start("local minnow = require('minnow')\n"
          "local function read()\n"
          "  local file = io.open('" +
          (folder / "other/theme").string() +
          "')\n"
          "  local text = file:read('a')\n"
          "  file:close()\n"
          "  return text\n"
          "end\n"
          "local theme = read()\n"
          "if theme:find('bad') then error(theme) end\n"
          "print(theme)\n"
          "minnow.every(0.1, function() if read() ~= theme then minnow.reload() end end)\n");
    write("bad blue", "other/theme");
    until([this] { return windows(name).size() == 1; });
    settle();
    // Once the user has closed it, it does not come back for the same mistake.
    click(window(name), 20, 20);
    EXPECT_TRUE(windows(name).empty());
    const int reloads = shell->reloads();
    until([&] { return shell->reloads() > reloads + 1; });
    settle();
    EXPECT_TRUE(windows(name).empty());
    write("bad green", "other/theme");
    until([this] { return windows(name).size() == 1; });
    take_messages();
    write("two", "other/theme");
    until([this] { return std::ranges::contains(messages, "two"); });
    settle();
    EXPECT_TRUE(windows(name).empty());
    EXPECT_TRUE(shell->problems().empty());
    take_messages();
}

// The check is slower than the config asks, as on a slow computer.
TEST_F(MistakesTest, DoNotKeepAConfigThatAsksOftenFromLoading) {
    write("#!/bin/sh\nsleep 0.4\nexec " MINNOW " \"$@\"\n", "check");
    std::filesystem::permissions(folder / "check", std::filesystem::perms::owner_all);
    program = (folder / "check").string();
    start("local minnow = require('minnow')\n"
          "print('loaded')\n"
          "local count = 0\n"
          "minnow.every(0.1, function() count = count + 1\n"
          "  if count < 100 then minnow.reload() end end)\n");
    until([this] { return std::ranges::count(messages, "loaded") >= 3; });
    take_messages();
}

TEST_F(MistakesTest, CheckAgainWhatChangedDuringTheCheck) {
    std::filesystem::create_directory(folder / "other");
    const auto other = (folder / "other").string();
    write("one", "other/theme");
    // The result is old when it comes.
    write("#!/bin/sh\nresult=$(" MINNOW " \"$@\")\ncode=$?\n: > " + other + "/checked\n" +
              "while [ ! -e " + other + "/go ]; do sleep 0.02; done\n" +
              "printf '%s' \"$result\"\nexit $code\n",
          "other/check");
    std::filesystem::permissions(other + "/check", std::filesystem::perms::owner_all);
    program = other + "/check";
    // It asks once for each change.
    start("local minnow = require('minnow')\n"
          "local function read()\n"
          "  local file = io.open('" +
          other +
          "/theme')\n"
          "  local text = file:read('a')\n"
          "  file:close()\n"
          "  return text\n"
          "end\n"
          "local theme = read()\n"
          "if theme:find('bad') then error(theme) end\n"
          "print(theme)\n"
          "minnow.every(0.1, function()\n"
          "  local now = read()\n"
          "  if now ~= '' and now ~= theme then theme = now print('asks') minnow.reload() end\n"
          "end)\n");
    write("bad", "other/theme");
    until([&] { return std::filesystem::exists(other + "/checked"); });
    write("two", "other/theme");
    until([this] { return std::ranges::count(messages, "asks") == 2; });
    write("", "other/go");
    until([this] { return std::ranges::contains(messages, "two"); });
    settle();
    EXPECT_TRUE(windows(name).empty());
    take_messages();
}

// Each reload works, but the mistake comes back, and with it what asks for the next.
TEST_F(MistakesTest, MakeReloadsOfTheConfigWaitLongerEachTime) {
    start(config("content = function() minnow.reload() return ui.text { 'x' } end",
                 "print('loaded')\n"
                 "local count = 0\n"
                 "minnow.every(0.1, function() count = count + 1\n"
                 "  if count == 5 then error('late') end end)")); // the check runs it less often
    const auto loaded = [this] { return std::ranges::count(messages, "loaded"); };
    const auto before = Loop::Clock::now();
    until([&] { return loaded() == 4; });
    EXPECT_GE(Loop::Clock::now() - before, 6900ms) << "1, 2 and 4 seconds";
    // A handler, a command or a changed file does not wait.
    shell->reload();
    until([&] { return loaded() == 5; });
    take_messages();
}

TEST_F(MistakesTest, HaveAButtonToReload) {
    start(config("content = function() return ui.button { width = 90, height = 40, "
                 "on_click = function() minnow.reload() end } end"));
    EXPECT_FALSE(reload(broken));
    // Not the reload that the change of the file can cause.
    turn_for(500ms);
    const int reloads = shell->reloads();
    click(window(name), 20, 20);
    until([&] { return shell->reloads() > reloads; });
    settle();
    EXPECT_EQ(windows(name).size(), 1U);
    take_messages();
}

TEST_F(MistakesTest, OptionsThatFailDoNotCount) {
    start(R"(
        local minnow, ui = require("minnow"), require("minnow.ui")
        local bad = false
        ui.defaults { mistakes = {
          margin = function() return bad and "x" or 30 end,
          position = function() if bad then error("oh no") end return "left" end,
          layer = "top",
        } }
        minnow.command("break", function() bad = true end)
    )");
    command("break");
    EXPECT_FALSE(reload(broken));
    const auto &message = window(name);
    EXPECT_EQ(message.layer.top, 12);
    EXPECT_EQ(message.layer.right, 12);
    EXPECT_EQ(message.layer.layer, 2U);
    const auto lines = take_messages();
    EXPECT_EQ(lines.size(), 4U) << "each is said once: " << testing::PrintToString(lines);
    for (const std::string_view start : {"init.lua:5:", "init.lua:6:"}) {
        EXPECT_TRUE(std::ranges::any_of(
            lines, [&](const std::string &line) { return line.starts_with(start); }))
            << start << " is not in " << testing::PrintToString(lines);
    }
}

TEST_F(MistakesTest, TellThatACheckIsSlow) {
    write("#!/bin/sh\nwhile [ ! -e " + (folder / "go").string() +
              " ]; do sleep 0.02; done\n"
              "exec " MINNOW " \"$@\"\n",
          "check");
    std::filesystem::permissions(folder / "check", std::filesystem::perms::owner_all);
    program = (folder / "check").string();
    start(config(R"(check_time = 0.05, content = function(message)
            print(message.kind, #message.mistakes)
            return ui.text { message.title }
        end)"));
    std::optional<bool> result;
    shell->reload([&](bool worked) { result = worked; });
    until([this] { return windows(name).size() == 1; });
    EXPECT_FALSE(result);
    write("", "go");
    until([&] { return result.has_value(); });
    EXPECT_TRUE(*result);
    settle();
    EXPECT_TRUE(windows(name).empty());
    EXPECT_TRUE(std::ranges::contains(take_messages(), "slow\t0"));
}

} // namespace
} // namespace minnow::shell
