#include "base/picture.hpp"
#include "shell/shot.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <png.h>

namespace minnow::shell {
namespace {

constexpr std::uint32_t red = 0xffff0000, green = 0xff00ff00, blue = 0xff0000ff;

class ShotTest : public testing::Test {
  protected:
    ShotTest() {
        std::string name = (std::filesystem::temp_directory_path() / "minnow-shot-XXXXXX").string();
        folder = mkdtemp(name.data());
    }
    ~ShotTest() override { std::filesystem::remove_all(folder); }

    Shot take(std::string_view config, ShotOptions options = {}) {
        std::ofstream(folder / "init.lua") << config;
        options.config = {.folder = folder.string()};
        auto shot = take_shot(*loop, options);
        EXPECT_TRUE(shot) << shot.error().message;
        return shot ? std::move(*shot) : Shot{};
    }
    static std::uint32_t at(const Shot &shot, int x, int y) {
        return shot.pixels.at(static_cast<std::size_t>(y * shot.width + x));
    }

    std::filesystem::path folder;
    std::unique_ptr<Loop> loop = std::move(*Loop::create());
};

constexpr const char *desktop = R"(
    local ui = require("minnow.ui")
    ui.bar { id = "top", height = 30, background = "#ff0000", content = function()
      return ui.row { ui.box { id = "place", width = 40, height = 30, margin_left = 200 } }
    end }
    ui.bar { id = "side", position = "left", width = 50, background = "#0000ff",
             content = function() return ui.row {} end }
    ui.panel { id = "wallpaper", layer = "background", width = "fill", height = "fill", open = true,
               background = "#00ff00", content = function() return ui.row {} end }
    ui.panel { id = "corner", position = "bottom_right", margin = 10, open = true,
               background = "#ff0000", content = function() return ui.box { width = 20, height = 20 } end }
    ui.popup { id = "menu", attach_to = "place", open = true, background = "#0000ff",
               content = function() return ui.box { width = 100, height = 60 } end }
    ui.panel { id = "launcher", width = 60, height = 40, background = "#0000ff",
               content = function() return ui.row {} end }
)";

TEST_F(ShotTest, HasWhatTheUserWantsBehindIt) {
    const auto usual = take("");
    EXPECT_NE(at(usual, 0, 0), at(usual, 16, 0));
    const auto plain = take("", {.background = paint::Color{0x33, 0x66, 0x99}});
    EXPECT_TRUE(std::ranges::all_of(plain.pixels, [](auto pixel) { return pixel == 0xff336699; }));
}

TEST_F(ShotTest, WindowsHaveNoPictures) {
    const auto shot = take(R"(
        local ui = require("minnow.ui")
        ui.bar { height = 20, content = function()
          return ui.image { source = "picture:1", width = 40, height = 20, refresh_every = 1,
                            fallback = { background = "#ff0000", width = 60 } }
        end })");
    EXPECT_TRUE(shot.problems.empty());
    EXPECT_EQ(at(shot, 5, 10), red);
    EXPECT_EQ(at(shot, 55, 10), red);
}

TEST_F(ShotTest, PutsWindowsWhereACompositorWould) {
    const auto shot = take(desktop, {.monitor = {800, 600}});
    EXPECT_EQ(shot.width, 800);
    EXPECT_EQ(shot.height, 600);
    EXPECT_TRUE(shot.problems.empty());
    EXPECT_EQ(at(shot, 0, 0), red);
    EXPECT_EQ(at(shot, 799, 29), red);
    EXPECT_EQ(at(shot, 0, 30), blue) << "below the first bar";
    EXPECT_EQ(at(shot, 49, 599), blue);
    EXPECT_EQ(at(shot, 50, 30), green);
    EXPECT_EQ(at(shot, 789, 589), red);
    EXPECT_EQ(at(shot, 790, 589), green);
    EXPECT_EQ(at(shot, 769, 580), green);
    // Centered below its element: 220 - 50, and 4 away.
    EXPECT_EQ(at(shot, 170, 34), blue);
    EXPECT_EQ(at(shot, 269, 93), blue);
    EXPECT_EQ(at(shot, 169, 34), green);
    EXPECT_EQ(at(shot, 170, 33), green);
    EXPECT_EQ(shot.closed, (std::vector<std::string>{"launcher"}));
}

TEST_F(ShotTest, DrawsOneWindow) {
    const auto shot = take(desktop, {.window = "launcher", .scale = 2});
    EXPECT_EQ(shot.width, 120);
    EXPECT_EQ(shot.height, 80);
    EXPECT_EQ(at(shot, 119, 79), blue);
    ShotOptions options{.window = "nothing"};
    options.config = {.folder = folder.string()};
    const auto missing = take_shot(*loop, options);
    ASSERT_FALSE(missing);
    EXPECT_TRUE(missing.error().message.contains("launcher")) << missing.error().message;
}

TEST_F(ShotTest, DrawsTheLockScreen) {
    constexpr const char *lock = R"(
        local ui = require("minnow.ui")
        local lock_screen = require("minnow.lock_screen")
        ui.lock_screen { background = "#0000ff", align = "end", content = function()
            return ui.box { width = 20, height = 20,
                background = function()
                    return lock_screen.problem and "#ff0000" or "#00ff00"
                end }
        end }
    )";
    for (const char *window : {"", "lock_screen"}) {
        const auto shot = take(lock, {.window = window, .monitor = {800, 600}});
        EXPECT_TRUE(shot.problems.empty());
        EXPECT_EQ(shot.width, 800);
        EXPECT_EQ(shot.height, 600);
        EXPECT_EQ(at(shot, 0, 599), blue);
        EXPECT_EQ(at(shot, 799, 0), red);
    }
}

// Every computer gives the same picture, whatever its graphics card.
TEST_F(ShotTest, NeverUsesTheGraphicsCard) {
    const auto shot = take(R"(
        local ui = require("minnow.ui")
        ui.panel { id = "main", open = true, content = function() return ui.row {
          ui.shader { width = 20, height = 20, code = "vec4 color(vec2 p) { return vec4(1); }",
                      fallback = { background = "#ff0000" } },
          ui.box { width = 20, height = 20, blur = 4, fallback = { background = "#00ff00" } },
          ui.image { width = 20, height = 20, source = "window:1", fallback = { background = "#0000ff" } },
        } end })",
                           {.window = "main"});
    EXPECT_TRUE(shot.problems.empty());
    EXPECT_EQ(at(shot, 10, 10), red);
    EXPECT_EQ(at(shot, 30, 10), green);
    EXPECT_EQ(at(shot, 50, 10), blue);
}

TEST_F(ShotTest, DrawsShadows) {
    constexpr const char *config = R"(
        local ui = require("minnow.ui")
        local shadow = { y = 4, blur = 8, color = "#000000" }
        ui.panel { id = "back", layer = "background", width = "fill", height = "fill", open = true,
                   background = "#00ff00", content = function() return ui.row {} end }
        ui.bar { id = "top", height = 30, margin = 20, background = "#ff0000", shadow = shadow,
                 content = function() return ui.box { id = "place", width = 40, height = 30 } end }
        ui.popup { id = "menu", attach_to = "place", open = true, distance = 40, width = 40, height = 20,
                   background = "#0000ff", shadow = shadow, content = function() return ui.row {} end }
    )";
    const auto shot = take(config, {.monitor = {400, 200}});
    EXPECT_EQ(at(shot, 20, 20), red);
    EXPECT_EQ(at(shot, 379, 49), red);
    EXPECT_NE(at(shot, 200, 51), green);
    EXPECT_NE(at(shot, 200, 51), red);
    EXPECT_EQ(at(shot, 200, 68), green);
    EXPECT_EQ(at(shot, 20, 90), blue);
    EXPECT_EQ(at(shot, 59, 109), blue);
    EXPECT_NE(at(shot, 40, 111), green);
    const auto one = take(config, {.window = "menu", .monitor = {400, 200}});
    EXPECT_EQ(one.width, 40 + 2 * 13);
    EXPECT_EQ(one.height, 9 + 20 + 17);
    EXPECT_EQ(at(one, 13, 9), blue);
}

TEST_F(ShotTest, ShowsWhatClickingAndTypingDoes) {
    constexpr const char *config = R"(
        local ui = require("minnow.ui")
        local state = require("minnow").state { text = "" }
        local menu = ui.popup { id = "menu", background = "#0000ff", content = function()
          return ui.entry { width = 50, height = 40, autofocus = true, color = "#0000ff00",
                            on_change = function(text) state.text = text end }
        end }
        ui.bar { id = "bar", height = 30, background = function()
          return state.text == "red" and "#ff0000" or "#00ff00" end, content = function()
          return ui.row { ui.button { id = "open", width = 50, height = 30,
                                      on_click = function() menu:toggle() end } }
        end }
    )";
    using enum ShotOptions::Action::Kind;
    EXPECT_EQ(at(take(config), 25, 60), at(take(config), 25, 90));
    const auto open = take(config, {.actions = {{click, "open"}}});
    EXPECT_EQ(at(open, 5, 40), blue);
    EXPECT_TRUE(open.closed.empty());
    EXPECT_EQ(at(open, 200, 5), green);
    EXPECT_EQ(at(take(config, {.actions = {{click, "open"}, {type, "red"}}}), 200, 5), red);
    const auto closed = take(config, {.actions = {{click, "open"}, {click, "open"}}});
    EXPECT_EQ(closed.closed, (std::vector<std::string>{"menu"}));
    EXPECT_NE(at(closed, 5, 40), blue);
    for (const auto &[action, word] :
         {std::pair{ShotOptions::Action{click, "other"}, "'other'"},
          std::pair{ShotOptions::Action{type, "x"}, "no entry with the focus"}}) {
        ShotOptions options{.config = {.folder = folder.string()}, .actions = {action}};
        const auto failed = take_shot(*loop, options);
        ASSERT_FALSE(failed);
        EXPECT_TRUE(failed.error().message.contains(word)) << failed.error().message;
    }
}

TEST_F(ShotTest, ClicksOnPartsOfATextToo) {
    constexpr const char *config = R"(
        local ui = require("minnow.ui")
        local state = require("minnow").state { color = "#00ff00" }
        ui.bar { id = "bar", height = 60, background = function() return state.color end,
          content = function() return ui.row { ui.text { id = "t", width = 120, wrap = true,
            "some words, then ", { "site", link = "https://x.org" }, " and ",
            { "more", on_click = function() state.color = "#0000ff" end },
            on_link = function(link)
              state.color = link == "https://x.org" and "#ff0000" or "#ffffff"
            end } } end }
    )";
    using enum ShotOptions::Action::Kind;
    for (const auto &[action, color] : {
             std::pair{ShotOptions::Action{click, "t:site"}, red},
             std::pair{ShotOptions::Action{click, "t:https://x.org"}, red},
             std::pair{ShotOptions::Action{click, "t:more"}, blue},
             std::pair{ShotOptions::Action{hover, "t:more"}, green},
         }) {
        EXPECT_EQ(at(take(config, {.actions = {action}}), 400, 5), color) << action.value;
    }
    const ShotOptions options{.config = {.folder = folder.string()},
                              .actions = {{click, "t:some words"}}};
    const auto failed = take_shot(*loop, options);
    ASSERT_FALSE(failed);
    EXPECT_TRUE(failed.error().message.contains("'some words'")) << failed.error().message;
}

TEST_F(ShotTest, RunsOnlyWhatTheUserDoes) {
    constexpr const char *config = R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local state = minnow.state { touched = "", names = { "a" } }
        local function touch(name) return function() state.touched = state.touched .. name end end
        minnow.command("one", touch("command "))
        minnow.after(1, touch("after "))
        minnow.watch(function() return state.names end, touch("watch "))
        ui.bar { height = 30, content = function()
          return ui.row {
            ui.button { id = "shown", width = 20, height = 20, on_click = touch("shown ") },
            ui.when { condition = function() return false end, function()
              touch("when ")()
              return ui.button { on_click = touch("hidden ") }
            end },
            ui.row { visible = function() return false end, ui.button { on_click = touch("invisible ") } },
            ui.list { items = function() return state.names end, width = 20, height = 20, row_height = 20,
                      function() return ui.button { on_click = touch("row ") } end },
          }
        end }
        ui.bar { id = "result", height = 30,
                 background = function() return state.touched == "" and "#00ff00"
                   or state.touched == "shown " and "#0000ff" or "#ff0000" end,
                 content = function() return ui.row {} end }
    )";
    EXPECT_EQ(at(take(config, {.window = "result"}), 5, 5), green);
    EXPECT_EQ(at(take(config), 200, 40), green);
    EXPECT_EQ(at(take(config, {.actions = {{ShotOptions::Action::Kind::click, "shown"}}}), 200, 40),
              blue);
}

TEST_F(ShotTest, FindsTheRealElements) {
    constexpr const char *config = R"(
        local ui = require("minnow.ui")
        local state = require("minnow").state { good = false }
        ui.bar { height = 30, keyboard = "on_click",
                 background = function() return state.good and "#00ff00" or "#ff0000" end,
                 content = function()
          return ui.row {
            ui.entry { id = "entry", width = 50, autofocus = true },
            ui.button { id = "button", width = 20, height = 20, on_click = function()
              local entry = ui.find("entry")
              local before = entry.text
              entry:clear()
              state.good = before == "word" and entry.text == "" and ui.find("other") == nil
            end },
          }
        end }
    )";
    using enum ShotOptions::Action::Kind;
    EXPECT_EQ(at(take(config, {.actions = {{type, "word"}}}), 200, 5), red);
    EXPECT_EQ(at(take(config, {.actions = {{type, "word"}, {click, "button"}}}), 200, 5), green);
}

TEST_F(ShotTest, RemembersSettingsAndWhatWasPrinted) {
    constexpr const char *config = R"(
        local ui = require("minnow.ui")
        local settings = require("minnow.settings")
        print("loaded", settings.get("dark"), #settings.names)
        ui.bar { height = 30, content = function()
          return ui.row { ui.button { id = "dark", width = 20, height = 20, on_click = function()
            settings.set("dark", { on = not settings.get("dark", { on = false }).on })
            print("now", settings.get("dark").on, settings.names[1])
          end }, ui.button { id = "forget", width = 20, height = 20,
                             on_click = function() settings.remove("dark") end } }
        end, background = function()
          return settings.get("dark", { on = false }).on and "#0000ff" or "#00ff00"
        end }
    )";
    using enum ShotOptions::Action::Kind;
    const auto before = take(config);
    EXPECT_EQ(at(before, 200, 5), green);
    EXPECT_EQ(before.output, "loaded\tnil\t0\n");
    const auto after = take(config, {.actions = {{click, "dark"}}});
    EXPECT_EQ(at(after, 200, 5), blue);
    EXPECT_EQ(after.output, "loaded\tnil\t0\nnow\ttrue\tdark\n");
    EXPECT_EQ(at(take(config, {.actions = {{click, "dark"}, {click, "forget"}}}), 200, 5), green);
    const auto samples = (folder / "samples.lua").string();
    std::ofstream(samples) << "return { settings = { get = function() return { on = true } end } }";
    EXPECT_EQ(at(take(config, {.samples = samples}), 200, 5), blue);
}

std::string problems_of(const Shot &shot) {
    std::string text;
    for (const auto &problem : shot.problems) {
        text += problem.text() + "\n";
    }
    return text;
}

TEST_F(ShotTest, SettingsWorkAsInTheShell) {
    constexpr const char *config = R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local settings = require("minnow.settings")
        minnow.watch(function() return settings.get("tasks", {}) end, function(tasks)
          print("tasks", #tasks)
          settings.set("count", #tasks)
        end)
        ui.bar { height = 30, content = function() return ui.row {
          ui.button { id = "add", width = 20, height = 20,
                      on_click = function() settings.set("tasks", { "one" }) end },
          ui.button { id = "fill", width = 20, height = 20, on_click = function()
            local text = ("x"):rep(400000)
            for i = 1, 2 do settings.set("text", text) end
            settings.set("more", text)
            settings.remove("more")
            settings.set("more", text)
            print(pcall(settings.set, "most", text))
            print(settings.get("most"), #settings.names)
          end },
        } end }
    )";
    using enum ShotOptions::Action::Kind;
    const auto added = take(config, {.actions = {{click, "add"}}});
    EXPECT_EQ(problems_of(added), "");
    EXPECT_EQ(added.output, "tasks\t1\n");
    const auto filled = take(config, {.actions = {{click, "fill"}}}).output;
    EXPECT_TRUE(filled.contains("too many settings")) << filled;
    EXPECT_TRUE(filled.ends_with("\nnil\t2\n")) << filled;
}

TEST_F(ShotTest, OpensTheMenuOfATrayIcon) {
    constexpr const char *config = R"(
        local ui = require("minnow.ui")
        local tray = require("minnow.tray")
        local state = require("minnow").state { item = nil }
        local menu = ui.popup { id = "menu", attach_to = "steam", content = function()
          return ui.box { width = 50, height = 50,
                          background = state.item.app_id == "steam" and "#0000ff" or "#ff0000" }
        end }
        tray.on_menu(function(item) state.item = item menu:open() end)
        ui.bar { height = 30, content = function()
          return ui.row { ui.button { id = "steam", width = 50, height = 30,
            on_right_click = function() tray.items[2]:click("right") end } }
        end }
    )";
    using enum ShotOptions::Action::Kind;
    EXPECT_EQ(take(config, {.actions = {{click, "steam"}}}).closed.size(), 1U);
    const auto open = take(config, {.actions = {{right_click, "steam"}}});
    EXPECT_TRUE(open.closed.empty());
    EXPECT_EQ(at(open, 20, 60), blue);
}

TEST_F(ShotTest, WindowsCanBeMadeByContent) {
    constexpr const char *config = R"(
        local ui = require("minnow.ui")
        local outer
        outer = ui.panel { id = "outer", open = true, content = function()
          local inner = ui.popup { id = "inner", content = function()
            return ui.button { id = "close", width = 20, height = 20, on_click = function() outer:close() end }
          end }
          return ui.button { id = "open", width = 20, height = 20, on_click = function() inner:open() end }
        end }
        ui.panel { id = "last", open = true, position = "top", content = function() return ui.row {} end }
    )";
    using enum ShotOptions::Action::Kind;
    EXPECT_TRUE(take(config, {.actions = {{click, "open"}}}).closed.empty());
    const auto closed = take(config, {.actions = {{click, "open"}, {click, "close"}}});
    EXPECT_EQ(closed.closed, (std::vector<std::string>{"outer"}));
}

TEST_F(ShotTest, KeysNeedAWindowThatGetsThem) {
    const auto attempt = [&](const std::string &panel, std::vector<ShotOptions::Action> actions) {
        std::ofstream(folder / "init.lua") << R"(
            local ui = require("minnow.ui")
            local panel
            ui.bar { height = 30, content = function()
              return ui.row { ui.button { id = "menu", width = 20, height = 20,
                                          on_click = function() panel:toggle() end } }
            end }
            panel = ui.panel { id = "panel", content = function()
              return ui.entry { width = 50, autofocus = true, on_change = print }
            end, )" + panel + " }";
        return take_shot(*loop,
                         {.config = {.folder = folder.string()}, .actions = std::move(actions)});
    };
    using enum ShotOptions::Action::Kind;
    const auto open =
        attempt("keyboard = 'on_click'", {{click, "menu"}, {type, "a"}, {key, "escape"}});
    ASSERT_TRUE(open) << open.error().message;
    EXPECT_EQ(open->output, "a\n");
    EXPECT_EQ(open->closed.size(), 1U) << "the button in the bar does not get the key";
    for (const auto &action :
         {ShotOptions::Action{type, "a"}, ShotOptions::Action{key, "escape"}}) {
        const auto shot = attempt("open = true", {action});
        ASSERT_FALSE(shot);
        EXPECT_TRUE(shot.error().message.contains("keyboard = \"always\"")) << shot.error().message;
    }
}

TEST_F(ShotTest, PopupsGetKeysAfterAClick) {
    const auto attempt = [&](const std::string &keyboard, const std::string &open,
                             const std::vector<ShotOptions::Action> &actions,
                             const std::string &window = {}) {
        std::ofstream(folder / "init.lua") << R"(
            local ui = require("minnow.ui")
            local popup
            ui.bar { height = 30, content = function()
              return ui.row { ui.button { id = "menu", width = 20, height = 20,
                                          on_click = function() popup:open() end,
                                          on_enter = function() )" +
                                                  open + R"( end } }
            end }
            popup = ui.popup { id = "popup", attach_to = "menu", content = function()
              return ui.text { "Menu" }
            end, )" + keyboard + " }";
        return take_shot(
            *loop, {.config = {.folder = folder.string()}, .window = window, .actions = actions});
    };
    using enum ShotOptions::Action::Kind;
    const std::vector<ShotOptions::Action> click_first{{click, "menu"}, {key, "escape"}};
    const std::vector<ShotOptions::Action> hover_first{{hover, "menu"}, {key, "escape"}};
    for (const auto *keyboard : {"", "keyboard = 'on_click'", "keyboard = 'always'"}) {
        const auto shot = attempt(keyboard, "", click_first);
        ASSERT_TRUE(shot) << keyboard << shot.error().message;
        EXPECT_EQ(shot->closed.size(), 1U) << keyboard;
    }
    EXPECT_FALSE(attempt("keyboard = 'none'", "", click_first));
    EXPECT_FALSE(attempt("", "popup:open()", hover_first));
    EXPECT_TRUE(attempt("keyboard = 'always'", "popup:open()", hover_first));
    EXPECT_TRUE(attempt("", "", {{key, "down"}}, "popup"));
}

TEST_F(ShotTest, HoversAndPressesKeys) {
    constexpr const char *config = R"(
        local ui = require("minnow.ui")
        ui.bar { height = 30, content = function()
          return ui.row { ui.button { id = "button", width = 50, height = 30, radius = 0,
                                      background = "#00ff00", hover = { background = "#0000ff" } } }
        end }
        ui.panel { id = "launcher", open = true, keyboard = "always",
                   on_key = function(event) if event.key == "down" then print("down") return true end end,
                   content = function()
          return ui.entry { width = 50, autofocus = true, on_submit = function(text) print(text) end }
        end }
    )";
    using enum ShotOptions::Action::Kind;
    EXPECT_EQ(at(take(config), 5, 5), green);
    EXPECT_EQ(at(take(config, {.actions = {{hover, "button"}}}), 5, 5), blue);
    const auto typed = take(
        config, {.actions = {{type, "hello"}, {key, "backspace"}, {key, "down"}, {key, "enter"}}});
    EXPECT_EQ(typed.output, "down\nhell\n");
    EXPECT_TRUE(typed.closed.empty());
    EXPECT_EQ(take(config, {.actions = {{key, "escape"}}}).closed,
              (std::vector<std::string>{"launcher"}));
    ShotOptions options{.config = {.folder = folder.string()}, .actions = {{key, "x"}}};
    const auto wrong = take_shot(*loop, options);
    ASSERT_FALSE(wrong);
    EXPECT_TRUE(wrong.error().message.contains("no key 'x'")) << wrong.error().message;
}

TEST_F(ShotTest, TakesOtherSampleValues) {
    const auto samples = (folder / "samples.lua").string();
    constexpr const char *config = R"(
        local ui = require("minnow.ui")
        local battery = require("minnow.battery")
        ui.bar { height = 30, content = function() return ui.row {} end,
                 background = function() return battery.percent < 10 and "#ff0000" or "#00ff00" end }
    )";
    EXPECT_EQ(at(take(config), 5, 5), green);
    std::ofstream(samples) << "return { battery = { percent = 5 } }";
    EXPECT_EQ(at(take(config, {.samples = samples}), 5, 5), red);
    std::ofstream(samples) << "return { battery = { precent = 5 } }";
    const auto wrong = take(config, {.samples = samples});
    EXPECT_TRUE(wrong.pixels.empty());
    ASSERT_EQ(wrong.problems.size(), 1U);
    EXPECT_TRUE(wrong.problems.front().message.contains("precent"));
}

// A config that asserts something about the values that its windows get.
std::string asserting(std::string_view statements) {
    return R"(
        local ui = require("minnow.ui")
        local names = { "apps", "audio", "battery", "clipboard", "media", "network", "notifications",
                        "settings", "windows", "workspaces" }
        local all = {}
        for _, name in ipairs(names) do all[name] = require("minnow." .. name) end
        ui.bar { height = 30, content = function(monitor)
          return ui.text { function() )" +
           std::string(statements) + R"( return "" end }
        end }
    )";
}

TEST_F(ShotTest, SampleValuesFitEachOther) {
    EXPECT_EQ(problems_of(take(asserting(R"(
        for _, one in ipairs(all.windows.all) do
          assert(one.monitors[1] == monitor.name and one.workspace)
          assert(all.apps.find(one.app_id), one.app_id)
        end
        assert(#all.windows.on(all.workspaces.all[1]) == 2)
        assert(all.workspaces.all[1].monitors[1] == monitor.name)
        assert(all.apps.find("firefox").name == "Firefox" and not all.apps.find("nothing"))
        assert(#all.apps.search("") > 2 and #all.apps.search("", 1) == 1)
        assert(#all.apps.search("fire") == 1 and #all.apps.search("zzz") == 0)
        local pictures = 0
        for _, entry in ipairs(all.clipboard.entries) do
          assert((entry.text == nil) ~= (entry.picture == nil))
          pictures = pictures + (entry.picture and 1 or 0)
        end
        assert(pictures == 1)
        for _, group in ipairs(all.notifications.groups) do
          for _, one in ipairs(group.notifications) do assert(one.app_name == group.name) end
        end
        assert(all.notifications.available and not all.notifications.blocked_by)
        assert(all.audio.input ~= all.audio.output and all.audio.input == all.audio.inputs[1])
        assert(all.settings.get("any", 5) == 5)
    )"))),
              "");
}

TEST_F(ShotTest, SamplesCanDifferInEveryPart) {
    const auto samples = (folder / "samples.lua").string();
    std::ofstream(samples) << R"(return {
        battery = { available = false },
        windows = { active = false, all = { { title = "A" }, { workspace = false }, {}, {}, {} } },
        network = { wifi_networks = { { name = "a" }, {}, {}, { name = "d" } } },
        apps = { search = function(text) return { text } end, all = { { name = "Only" } } },
        media = { active = { title = "Long" } },
        clipboard = { entries = {} },
    })";
    EXPECT_EQ(problems_of(take(asserting(R"(
        assert(not all.battery.available and all.battery.percent == nil)
        local windows = all.windows.all
        assert(#windows == 5 and not all.windows.active)
        assert(windows[1].title == "A" and windows[1].app_id and not windows[2].workspace)
        local seen = {}
        for _, one in ipairs(windows) do assert(not seen[one.id]) seen[one.id] = true end
        local networks = all.network.wifi_networks
        assert(#networks == 4 and networks[1].name == "a" and networks[4].name == "d")
        assert(networks[1].id ~= networks[4].id and networks[4].signal)
        assert(all.apps.search("x")[1] == "x")
        assert(#all.apps.all == 1 and all.apps.all[1].name == "Only" and all.apps.all[1].id)
        assert(all.media.active.title == "Long" and all.media.active.artist)
        assert(#all.clipboard.entries == 0)
    )"),
                               {.samples = samples})),
              "");
    for (const auto &[text, message] : {
             std::pair{"5", "must return a table"},
             {"{ batery = {} }", "no samples for 'batery'"},
             {"{ battery = 5 }", "battery must be a table"},
             {"{ battery = { percent = 'x' } }", "battery.percent must be a number, got string"},
             {"{ windows = { all = 5 } }", "windows.all must be a table"},
             {"{ windows = { all = { 5 } } }", "windows.all[1] must be a table"},
             {"{ windows = { all = { { titel = 'x' } } } }", "Did you mean 'title'"},
             {"{ apps = { all = { { nme = 'x' } } } }", "apps.all[1] has no 'nme'"},
             {"{ apps = { search = 5 } }", "apps.search is a function"},
         }) {
        std::ofstream(samples) << "return " << text;
        const auto problems = problems_of(take("", {.samples = samples}));
        EXPECT_TRUE(problems.contains(message)) << text << ": " << problems;
    }
}

TEST_F(ShotTest, TellsWhatIsWrong) {
    const auto broken = take("nonsense");
    EXPECT_FALSE(broken.problems.empty());
    EXPECT_TRUE(broken.pixels.empty());
    const auto partly = take(R"(
        local ui = require("minnow.ui")
        ui.bar { height = 30, background = "#ff0000", content = function() return ui.nonsense() end }
    )");
    EXPECT_EQ(partly.problems.size(), 1U);
    EXPECT_EQ(at(partly, 5, 5), red) << "the rest is drawn";
}

TEST_F(ShotTest, WarnsWhenElementsCoverEachOther) {
    const auto warnings = [&](std::string_view elements) {
        const auto shot = take(R"(
            local ui = require("minnow.ui")
            local function square(more) return ui.progress { style = more, width = 60, shrink = 0 } end
            ui.bar { id = "bar", height = 30, content = function() return )" +
                                   std::string(elements) + " end }",
                               {.monitor = {200, 100}});
        std::string all;
        for (const auto &problem : shot.problems) {
            all += problem.message;
        }
        return all;
    };
    const auto sides = warnings(R"(ui.row {
        ui.row { grow = 1, basis = 0, square() },
        ui.text { "A long title that takes all of the room there is" },
        ui.row { grow = 1, basis = 0, ui.text { "" }, square { id = "second" } },
    })");
    EXPECT_TRUE(sides.contains("in the window 'bar', the progress and the text 'A long title"))
        << sides;
    EXPECT_TRUE(sides.contains("shrink = 0")) << sides;
    const auto later = warnings(R"(ui.column { ui.row { ui.row { width = 20, square { id = "a" } },
                                                        ui.row { square { id = "b" } } } })");
    EXPECT_TRUE(later.contains("the progress with the id 'a' and the progress with the id 'b'"))
        << later;

    for (const auto *fine : {
             "ui.row { ui.row { grow = 1, basis = 0, shrink = 0, square() }, "
             "ui.text { 'A long title that takes all of the room there is' }, square() }",
             "ui.box { square(), square() }",
             "ui.row { square(), square { margin_left = -20 } }",
             "ui.row { square(), ui.row { square { margin = { x = -20 } } } }",
             "ui.row { square(), square { translate_x = -20 } }",
             "ui.row { square(), square { position = 'absolute', left = 10 } }",
             "ui.row { square(), square { left = -10 } }",
             "ui.row { ui.row { width = 20, overflow = 'hidden', square() }, square() }",
             "ui.row { ui.scroll { width = 20, horizontal = true, square() }, square() }",
             "ui.row { ui.row { width = 20, opacity = 0, square() }, square() }",
             "ui.row { ui.row { width = 20, square() }, ui.spacer(), ui.text { '' } }",
             "ui.row { square(), square(), square(), square(), square() }",
         }) {
        EXPECT_EQ(warnings(fine), "") << fine;
    }
}

TEST_F(ShotTest, ModulesCanBeMissing) {
    const auto samples = (folder / "samples.lua").string();
    std::ofstream(samples) << R"(return {
        audio = { available = false }, battery = { available = false }, media = { available = false },
        network = { available = false }, notifications = { available = false, waiting = 1 },
        workspaces = { available = false }, windows = { available = false },
    })";
    EXPECT_EQ(problems_of(take(asserting(R"(
        assert(not all.audio.available and all.audio.output.percent == nil)
        assert(all.audio.output.name == "" and all.audio.input.percent == nil)
        assert(all.battery.state == "unknown" and all.battery.plugged_in)
        assert(all.media.active == nil and #all.media.players == 0)
        assert(all.network.kind == "none" and all.network.state == "disconnected")
        assert(not all.network.wifi_enabled and all.network.scan_interval == 15)
        assert(#all.workspaces.all == 0 and #all.workspaces.on("DP-1") == 0)
        assert(#all.windows.all == 0 and not all.windows.supports("minimize"))
        assert(all.notifications.waiting == 1 and not all.notifications.do_not_disturb)
    )"),
                               {.samples = samples})),
              "");
}

TEST_F(ShotTest, ShowsTheFirstIconThatExists) {
    for (const auto &[name, color] : {std::pair{"red", red}, std::pair{"blue", blue}}) {
        std::ofstream(folder / (std::string(name) + ".png"), std::ios::binary)
            << to_png(8, 8, std::vector<std::uint32_t>(64, color));
    }
    const auto show = [&](const std::string &name) {
        return take("local ui = require('minnow.ui') local app = {}\n"
                    "local folder = '" +
                        folder.string() +
                        "/'\n"
                        "ui.bar { height = 8, content = function() return ui.row {\n"
                        "  ui.icon { size = 8, name = " +
                        name + " } } end }",
                    {.images = {.helper = MINNOW_IMAGE}});
    };
    for (const auto *name : {
             "folder .. 'blue.png'",
             "{ folder .. 'blue.png', folder .. 'red.png' }",
             "{ 'no-such-icon', folder .. 'none.png', folder .. 'blue.png', 'nor-this' }",
             "{ app.icon, false, '', folder .. 'blue.png' }",
             "function() return { 'no-such-icon', folder .. 'blue.png' } end",
         }) {
        const auto shot = show(name);
        EXPECT_EQ(at(shot, 4, 4), blue) << name;
        EXPECT_EQ(problems_of(shot), "") << name;
    }
    const auto none = show("{ 'no-such-icon', 'nor-this' }");
    ASSERT_EQ(none.problems.size(), 1U);
    EXPECT_TRUE(none.problems[0].message.contains("'nor-this'")) << none.problems[0].message;
    EXPECT_TRUE(problems_of(show("{ {} }")).contains("must have names of icons"));
    EXPECT_EQ(problems_of(show("{}")), "");
}

TEST_F(ShotTest, WaitsForPictures) {
    const std::vector<std::uint32_t> pixels(64, blue);
    std::ofstream(folder / "blue.png", std::ios::binary) << to_png(8, 8, pixels);
    const auto shot = take(R"(
        local ui = require("minnow.ui")
        ui.bar { background = "#ff0000", content = function()
          return ui.row { ui.image { source = "blue.png" }, ui.image { source = "none.png" } }
        end }
    )",
                           {.images = {.helper = MINNOW_IMAGE}});
    EXPECT_EQ(at(shot, 7, 7), blue);
    EXPECT_EQ(at(shot, 8, 7), red);
    EXPECT_NE(at(shot, 8, 8), red) << "the bar is as high as the picture";
    ASSERT_EQ(shot.problems.size(), 1U);
    EXPECT_TRUE(shot.problems.front().message.contains("none.png"));
}

TEST_F(ShotTest, ShowsPicturesFromOtherPrograms) {
    const auto pixels = [](std::uint32_t color) {
        return std::make_shared<const Pixels>(
            Pixels{.width = 8, .height = 8, .data = std::vector<std::uint32_t>(64, color)});
    };
    const auto file = to_png(8, 8, std::vector<std::uint32_t>(64, red));
    const auto sent = Picture::create({.pixels = pixels(blue)});
    const auto encoded = Picture::create({.file = {file.begin(), file.end()}});
    const auto gone = Picture::create({.pixels = pixels(blue)})->name();
    const auto shot = take(R"(
        local ui = require("minnow.ui")
        ui.bar { background = "#00ff00", content = function()
          return ui.row {
            ui.image { source = ")" +
                               sent->name() + R"(" },
            ui.image { source = ")" +
                               encoded->name() + R"(" },
            ui.icon { name = ")" +
                               sent->name() + R"(", size = 8 },
            ui.image { source = ")" +
                               gone + R"(", width = 8, height = 8 },
          }
        end }
    )",
                           {.images = {.helper = MINNOW_IMAGE}});
    EXPECT_EQ(at(shot, 4, 4), blue);
    EXPECT_EQ(at(shot, 12, 4), red);
    EXPECT_EQ(at(shot, 20, 4), blue);
    EXPECT_EQ(at(shot, 28, 4), green);
    EXPECT_TRUE(shot.problems.empty()) << "a program may leave at any time";
}

TEST_F(ShotTest, StarterConfigHasItsTextInTheMiddle) {
    ShotOptions options{.monitor = {800, 600}};
    options.config = {.folder = MINNOW_STARTER};
    const auto shot = take_shot(*loop, options);
    ASSERT_TRUE(shot) << shot.error().message;
    EXPECT_TRUE(shot->problems.empty());
    constexpr int height = 32;
    const auto back = at(*shot, 1, 1);
    EXPECT_EQ(at(*shot, 798, height - 1), back);
    // The name on the left and the time on the right.
    for (const auto &[from, to] : {std::pair(0, 400), std::pair(400, 800)}) {
        int first = height;
        int last = -1;
        for (int y = 0; y < height; ++y) {
            for (int x = from; x < to; ++x) {
                if (at(*shot, x, y) != back) {
                    first = std::min(first, y);
                    last = y;
                }
            }
        }
        ASSERT_LT(first, last);
        // Letters are not quite in the middle of their line.
        EXPECT_NEAR((first + last + 1) / 2.0, height / 2.0, 3);
    }
}

TEST_F(ShotTest, WritesPngFiles) {
    const std::vector<std::uint32_t> pixels{red, green, blue, 0xff123456, 0xffffffff, 0xff000000};
    const auto file = to_png(3, 2, pixels);
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    ASSERT_NE(png_image_begin_read_from_memory(&image, file.data(), file.size()), 0);
    EXPECT_EQ(image.width, 3U);
    EXPECT_EQ(image.height, 2U);
    image.format = PNG_FORMAT_BGRA;
    std::vector<std::uint32_t> read(6);
    ASSERT_NE(png_image_finish_read(&image, nullptr, read.data(), 0, nullptr), 0);
    EXPECT_EQ(read, pixels);
}

} // namespace
} // namespace minnow::shell
