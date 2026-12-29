#include "script/check.hpp"

#include "base/loop.hpp"
#include "script/binding.hpp"
#include "support/runaway.hpp"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <span>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace minnow::script {

std::span<const Type *const> test_modules() noexcept;

namespace {

class CheckTest : public testing::Test {
  protected:
    Check check(const std::string &text, std::span<const SourceFile> files = {}) {
        return check_text(*loop, text, files, test_modules());
    }
    // "3:14 error message", one line for each.
    std::string problems(const std::string &text) {
        std::string all;
        for (const auto &problem : check(text).problems) {
            all += std::to_string(problem.line) + ":" + std::to_string(problem.column) +
                   (problem.severity == Problem::Severity::error ? " error " : " warning ") +
                   problem.message + "\n";
        }
        return all;
    }
    // Runs a check in another process and gets what that wants to print.
    class Apart {
      public:
        Apart() : file_(std::tmpfile()) {}
        ~Apart() { std::fclose(file_); }
        Apart(const Apart &) = delete;
        Apart &operator=(const Apart &) = delete;
        bool run(const std::function<Check()> &check, ApartLimits limits = {}) {
            return check_apart(
                check, [&](const Check &result) { std::fputs(result.text().c_str(), file_); },
                limits);
        }
        std::string result() const {
            std::rewind(file_);
            std::string text(100'000, '\0');
            text.resize(std::fread(text.data(), 1, text.size(), file_));
            return text;
        }

      private:
        std::FILE *file_;
    };
    std::unique_ptr<Loop> loop = Loop::create().value();
    std::unique_ptr<Reactor> reactor = std::make_unique<Reactor>(*loop);
};

constexpr const char *start = "local minnow, ui, lamp = "
                              "require('minnow'), require('minnow.ui'), require('minnow.lamp')\n";

TEST_F(CheckTest, AcceptsAGoodConfig) {
    const auto result = check(std::string(start) + R"(
local state = minnow.state { open = false }
ui.bar { content = function(monitor)
  return ui.row {
    ui.text { monitor.name },
    ui.text { visible = function() return lamp.available end,
              function() return lamp.percent .. "%" end },
    ui.button { "x", on_click = function(event) state.open = event.x > 1 lamp.blink(2) end },
  }
end }
print("loaded"))");
    EXPECT_EQ(result.text(), "No problems. Tried 1 window with 5 elements.\n");
    EXPECT_EQ(result.output, "loaded\n");
    EXPECT_FALSE(result.failed());
}

TEST_F(CheckTest, FindsMistakesInWhatIsNotShown) {
    EXPECT_EQ(problems(std::string(start) + R"(
local state = minnow.state { open = false }
ui.panel { content = function() return ui.row {
  ui.when { condition = function() return state.open end,
            function() return ui.text { "a", colour = "#ffffff" } end,
            otherwise = function() return ui.text { "b", sise = 3 } end },
  ui.column { visible = function() return false end, ui.text { "c", colr = "#ffffff" } },
  ui.button { on_click = function() state.opne.x = 3 end },
  ui.list { items = function() return { 1 } end, function() return ui.text { "d", widht = 1 } end },
} end }
minnow.after(5, function() lamp.blnk() end)
minnow.command("x", function() lamp.percent = 500 end))"),
              R"(6:46 error Unknown option 'colour' for ui.text. Did you mean 'color'?
7:58 error Unknown option 'sise' for ui.text. Did you mean 'size'?
8:69 error Unknown option 'colr' for ui.text. Did you mean 'color'?
9:0 warning attempt to index a nil value (field 'opne'). The window 'panel' was closed here. If this cannot happen while it is open, all is well
10:83 error Unknown option 'widht' for ui.text. Did you mean 'width'?
12:33 error lamp has no 'blnk'. Did you mean 'blink'?
13:37 error 'percent' must be from 0 to 100, got 500
)");
}

TEST_F(CheckTest, FindsWhatIsForgottenWhenSomethingIsMissing) {
    EXPECT_EQ(
        problems(std::string(start) + R"(
ui.bar { content = function() return ui.text { function() return lamp.percent .. "%" end } end })"),
        R"(3:0 warning lamp.percent can be nil, and then this fails: attempt to concatenate a nil value (field 'percent')
)");
}

TEST_F(CheckTest, KeepsWhatObjectsAlwaysHave) {
    EXPECT_EQ(
        problems(std::string(start) + R"(
local shelf = require('minnow.shelf')
ui.bar { content = function() return ui.row {
  ui.each { items = function() return shelf.books end, key = "id", function(book)
    return ui.text { function() return book.title .. ", " .. book.kind end,
                     tooltip = function() return "by " .. book.author end }
  end },
} end })"),
        R"(7:0 warning book.author can be nil, and then this fails: attempt to concatenate a nil value (field 'author')
)");
}

TEST_F(CheckTest, WarnsAboutValuesThatDoNotUpdate) {
    EXPECT_EQ(
        problems(std::string(start) + R"(
local state = minnow.state { name = "x", list = { 1 } }
local level = lamp.percent
ui.bar { content = function() return ui.row {
  ui.text { state.name },
  ui.text { lamp.color, visible = function() return state.name == "x" end },
} end })"),
        R"(4:0 warning lamp.percent is read only once here, while the config loads, and often before its value is known. Read it inside of a function, so that it stays up to date
6:0 warning 'name' is read while 'content' runs, so the whole content is made again each time it changes. To update only one option, give that option a function: function() return ... end
7:0 warning lamp.color is read while 'content' runs, so the whole content is made again each time it changes. To update only one option, give that option a function: function() return ... end
)");
}

TEST_F(CheckTest, WhatTheCompositorSupportsIsKnownEarly) {
    EXPECT_EQ(
        problems(R"(
local ui, idle = require("minnow.ui"), require("minnow.idle")
if idle.available then idle.watch { after = 60 } end
ui.bar { content = function() return ui.row {
  ui.text { idle.available and "yes" or "no" },
} end })"),
        R"(5:0 warning idle.available is read while 'content' runs, so the whole content is made again each time it changes. To update only one option, give that option a function: function() return ... end
)");
}

TEST_F(CheckTest, WarnsAboutFunctionsWhoseResultChanges) {
    const auto found = problems(std::string(start) + R"(
local time = require("minnow.time")
local windows = require("minnow.windows")
local can = windows.supports("minimize")
minnow.command("now", function() return time.format("%H:%M") end)
ui.bar { content = function() return ui.row {
  ui.text { time.format("%H:%M") },
  ui.text { function() return time.format("%H:%M") end },
  ui.button { "x", on_click = function() print(can, time.format("%H"), windows.supports("close")) end },
} end })");
    EXPECT_TRUE(found.starts_with("5:0 warning windows.supports is read only once here")) << found;
    EXPECT_TRUE(found.contains("\n8:0 warning time.format is read while 'content' runs")) << found;
    EXPECT_EQ(std::ranges::count(found, '\n'), 2) << found;
}

TEST_F(CheckTest, FindsMissingReturnsAndElements) {
    // One that a handler decides later may still be wrong now.
    EXPECT_EQ(problems(std::string(start) + R"(
local state = minnow.state { button = "none" }
ui.popup { attach_to = function() return state.button end,
           content = function() return ui.text { "x" } end })"),
              "");
    EXPECT_EQ(
        problems(std::string(start) + R"(
ui.bar { content = function() ui.row {} end }
ui.popup { attach_to = "nowhere", content = function() return ui.text { "x" } end }
local menu = ui.popup { content = function() return ui.text { "x" } end }
minnow.command("menu", function() menu:open() end))"),
        R"(3:10 error the function for 'content' returned nothing. Is 'return' missing before the element?
4:12 error no element has the id 'nowhere'
6:0 error the popup 'popup-2' appears next to the element whose handler opens it. To open it from anywhere else, set 'attach_to' to the 'id' of an element
)");
}

// Handlers set what the content of a window needs, and then open it.
TEST_F(CheckTest, WindowsWaitUntilTheyAreOpened) {
    EXPECT_EQ(problems(std::string(start) + R"(
local shared = minnow.state { selected = nil, item = nil }
ui.popup { attach_to = "button", open = function() return shared.selected ~= nil end,
  width = function() return shared.selected.width end,
  content = function() return ui.text { function() return shared.selected.name .. "!" end } end }
local panel = ui.panel {
  content = function() return ui.text { function() return shared.item.name .. "!" end } end }
ui.bar { content = function() return ui.button { id = "button", "x", on_click = function()
  shared.selected = { name = "x", width = 100 }
  shared.item = shared.selected
  panel:open()
end, on_right_click = function()
  shared.selected = nil
  shared.item = nil
  panel:close()
end } end })"),
              "");
}

// Nothing in the config opens these while it is checked.
class ClosedWindowTest : public CheckTest {
  protected:
    // What is found in a panel with this content, without the common part.
    std::string found(const std::string &content) {
        auto text = problems(std::string(start) + R"(
local shared = minnow.state { selected = nil, wide = false }
local current
local names = {}
local item = minnow.computed(function() return shared.selected end)
ui.panel { id = "panel", open = function() return shared.selected ~= nil end,
)" + content + " }");
        constexpr std::string_view hint = " The window 'panel' was closed here. If this cannot "
                                          "happen while it is open, all is well\n";
        while (text.contains(hint)) {
            text.replace(text.find(hint), hint.size(), " (closed) ");
        }
        return text;
    }
    std::string found_in_text(const std::string &function) {
        return found("content = function() return ui.text { " + function + " } end");
    }
};

TEST_F(ClosedWindowTest, MayLackWhatOpensThem) {
    for (const auto &[function, message] : std::vector<std::pair<std::string, std::string>>{
             {"function() return shared.selected.name end",
              "attempt to index a nil value (field 'selected')."},
             {"function() local s = shared.selected; return s.name end",
              "attempt to index a nil value (local 's')."},
             {"function() return item().name end", "attempt to index a nil value."},
             {"function() return current.name end",
              "attempt to index a nil value (upvalue 'current')."},
             {"function() return names[1].title end",
              "attempt to index a nil value (field 'integer index')."},
             {"function() return shared.wide.name end",
              "attempt to index a boolean value (field 'wide')."},
             {"function() return shared.count > 1 and 'a' or 'b' end",
              "attempt to compare number with nil."},
             {"function() return string.upper(shared.label) end",
              "bad argument #1 to 'upper' (string expected, got nil)."},
             {"function() for i = 1, shared.count do end return '' end",
              "bad 'for' limit (number expected, got nil)."},
             {"function() assert(shared.selected, 'nothing chosen') return '' end",
              "nothing chosen."},
             {"function() return shared.wide end",
              "the function for 'text' returned a wrong value: it must be a string, got false."},
         }) {
        EXPECT_EQ(found_in_text(function), "8:0 warning " + message + " (closed) ") << function;
    }
    EXPECT_EQ(found("width = function() return shared.selected.width end, "
                    "content = function() return ui.text { 'x' } end"),
              "8:0 warning attempt to index a nil value (field 'selected'). (closed) ");
    EXPECT_EQ(found("content = function() if item() then return ui.text { 'x' } end end"),
              "8:1 warning the function for 'content' returned nothing. Is 'return' missing before "
              "the element? (closed) ");
    EXPECT_EQ(found_in_text("'x', on_click = function() names[1].go() end"),
              "8:0 warning attempt to index a nil value (field 'integer index'). (closed) ");
}

TEST_F(ClosedWindowTest, HaveMistakesToo) {
    for (const auto &[function, message] : std::vector<std::pair<std::string, std::string>>{
             {"'x', colour = '#ffffff'",
              "Unknown option 'colour' for ui.text. Did you mean 'color'?"},
             {"'x', size = function() return 'nil' end",
              "the function for 'size' returned a wrong value: it must be a number, got 'nil'"},
             {"'x', size = function() return tostring(nil) end",
              "the function for 'size' returned a wrong value: it must be a number, got 'nil'"},
             {"function() return string.uper('b') end",
              "there is no 'string.uper'. Did you mean 'upper'?"},
             {"'x', on_click = function() lamp.blnk() end",
              "lamp has no 'blnk'. Did you mean 'blink'?"},
             {"function() return ('a')() end", "attempt to call a string value"},
             {"function() return {} .. 'a' end", "attempt to concatenate a table value"},
             {"function() for i = 1, 'a' do end return 'a' end",
              "bad 'for' limit (number expected"},
             {"function() return string.format('%y', 1) end",
              "invalid conversion '%y' to 'format'"},
             {"function() return (string.gsub('a', '%', '')) end", "malformed pattern"},
             {"function() return string.find('a', '(') end", "unfinished capture"},
             {"function() return (string.gsub('a', 'a', '%2')) end", "invalid capture index"},
         }) {
        // The content reads what opens the window, but that is not the reason.
        const auto text = found("content = function() return ui.column { ui.text { function() "
                                "return shared.selected and 'a' or 'b' end }, ui.text { " +
                                function + " } } end");
        EXPECT_TRUE(text.contains(" error " + message)) << function << "\n" << text;
        EXPECT_FALSE(text.contains("(closed)")) << function << "\n" << text;
    }
    const std::vector<SourceFile> files{{"other.lua", "local x = = 3"}};
    const auto result = check(std::string(start) + R"(
ui.panel { open = function() return lamp.percent > 1000 end,
  content = function() return require("other") end })",
                              files);
    ASSERT_EQ(result.problems.size(), 1U) << result.text();
    EXPECT_TRUE(result.failed()) << result.text();
}

// The button that the popup belongs to was never made.
TEST_F(ClosedWindowTest, MayHaveElementsForPopups) {
    const std::string popup = R"( }
ui.popup { attach_to = "button", content = function() return ui.text { "x" } end)";
    EXPECT_EQ(found("content = function() return ui.button { id = 'button', current.name } "
                    "end" +
                    popup),
              "8:0 warning attempt to index a nil value (upvalue 'current'). (closed) ");
    EXPECT_TRUE(found_in_text("'x'").empty());
    EXPECT_TRUE(found("content = function() return ui.text { 'x' } end" + popup)
                    .contains("error no element has the id 'button'"));
}

// Without the lamp, it is never on screen.
TEST_F(CheckTest, SkipsWindowsThatStayClosedWithoutAModule) {
    const std::string panel = R"(
ui.panel { open = function() return lamp.available end,
  content = function() return ui.text { function() return lamp.percent .. "%" end } end })";
    EXPECT_EQ(problems(std::string(start) + panel), "");
}

// The click on a tray icon can raise the event.
TEST_F(CheckTest, TriesTheMessageAboutMistakes) {
    EXPECT_EQ(problems(std::string(start) + R"(
        ui.defaults { mistakes = { content = function(message)
          return ui.text { message.mistakes[1].text }
        end } }
    )"),
              "4:0 error attempt to index a nil value (field 'integer index')\n")
        << "there are none in the one about a slow check";
    EXPECT_EQ(problems(std::string(start) + R"(
        ui.defaults { mistakes = { contnt = 1, timeout = -1, content = "text" } }
    )"),
              "3:36 error ui.defaults: 'mistakes' has no option 'contnt'. Did you mean 'content'?\n"
              "3:48 error ui.defaults: 'timeout' must be from 0 to 86400, got -1\n"
              "3:62 error ui.defaults: 'content' of 'mistakes' must be a function, got 'text'\n");
}

TEST_F(CheckTest, TriesTheOptionsOfTheMessageAboutMistakes) {
    EXPECT_EQ(problems(R"(
        local ui = require("minnow.ui")
        ui.defaults { mistakes = {
          visible = function() local t; return t.x end,
          margin = function() return 5 end,
          timeout = function() return "x" end,
        } })"),
              "4:0 error attempt to index a nil value (local 't')\n"
              "6:11 error 'timeout' must be a number, got 'x'\n");
}

TEST_F(CheckTest, PopupsMayOpenInEvents) {
    EXPECT_EQ(problems(std::string(start) + R"(
local menu = ui.popup { content = function() return ui.text { "x" } end }
require("minnow.tray").on_menu(function() menu:open() end))"),
              "");
}

TEST_F(CheckTest, StopsConfigsThatNeverEnd) {
    const auto result = check(std::string(start) + "while true do end");
    ASSERT_EQ(result.problems.size(), 1U) << result.text();
    EXPECT_NE(result.problems[0].message.find("a loop that never ends"), std::string::npos)
        << result.text();
}

TEST_F(CheckTest, GivesUpOnConfigsThatNeedTooMuchTime) {
    // Each of them is stopped, but there are many.
    const auto result = check(std::string(start) + R"(
for i = 1, 100 do minnow.command("c" .. i, function() while true do end end) end)");
    ASSERT_FALSE(result.problems.empty());
    EXPECT_LT(result.problems.size(), 10U) << result.text();
    EXPECT_TRUE(result.text().contains("the check stopped after 3 seconds")) << result.text();
}

TEST_F(CheckTest, StopsWhatOnceNeverEnded) {
    for (const auto &runaway : test::runaways) {
        const auto text = test::runaway_config(runaway);
        Apart apart;
        EXPECT_EQ(apart.run([&] { return check(text); }), runaway.message.empty()) << text;
        if (runaway.message.empty()) {
            EXPECT_TRUE(apart.result().starts_with("No problems.")) << text << apart.result();
        } else {
            EXPECT_TRUE(apart.result().contains(runaway.message)) << text << apart.result();
            EXPECT_TRUE(apart.result().contains("1 error, 0 warnings.")) << text << apart.result();
        }
    }
}

TEST_F(CheckTest, NamesThePlaceOfWhatEndsTheProcess) {
    // print() gets here from the second line.
    const auto check_with = [&](const std::function<void()> &work, ApartLimits limits = {}) {
        Apart apart;
        EXPECT_FALSE(apart.run(
            [&] {
                const auto engine = Engine::create({.log = [&](Engine::Level, std::string_view) {
                                        work();
                                    }}).value();
                engine->run_text("local function show()\n  print('x')\nend\nshow()", "bar.lua");
                return Check{};
            },
            limits));
        return apart.result();
    };
    const auto starts_with = [](const std::string &text, const std::string &expected) {
        return text.starts_with(expected) ? testing::AssertionSuccess()
                                          : testing::AssertionFailure() << text;
    };
    std::atomic<bool> forever = true;
    EXPECT_TRUE(
        starts_with(check_with([] { std::abort(); }), "bar.lua:2: error: Minnow crashed here."));
    EXPECT_TRUE(starts_with(check_with([] { ::raise(SIGSEGV); }),
                            "bar.lua:2: error: Minnow crashed here."));
    EXPECT_TRUE(starts_with(check_with(
                                [&] {
                                    while (forever) {
                                    }
                                },
                                {.processor_time = std::chrono::seconds(1)}),
                            "bar.lua:2: error: Minnow did not get to an end with this"));
    EXPECT_TRUE(starts_with(check_with([] { pause(); }, {.time = std::chrono::seconds(1)}),
                            "bar.lua:2: error: Minnow did not get to an end with this"));
#ifndef __SANITIZE_ADDRESS__
    EXPECT_TRUE(starts_with(check_with([] {
                                std::vector<std::vector<char>> all;
                                for (;;) {
                                    all.emplace_back(std::size_t{1} << 24);
                                }
                            }),
                            "bar.lua:2: error: Minnow needed too much memory for this"));
#endif
}

TEST_F(CheckTest, FindsMistakesInOtherFiles) {
    const std::vector<SourceFile> files{{"parts/theme.lua", "local theme = {}\nreturn thme"}};
    const auto result = check("local theme = require('parts.theme')", files);
    ASSERT_EQ(result.problems.size(), 1U) << result.text();
    EXPECT_EQ(result.problems[0].file, "parts/theme.lua");
    EXPECT_EQ(result.problems[0].line, 2);
    EXPECT_EQ(result.problems[0].suggestion, "theme");
}

// minnow-lock shows it, and that program has only a few modules.
TEST_F(CheckTest, KnowsWhatALockScreenCannotDo) {
    const std::string lock_screen = "local ui = require('minnow.ui')\n"
                                    "ui.lock_screen { content = function() return ui.row {} end }";
    EXPECT_EQ(problems(lock_screen), "");
    EXPECT_TRUE(problems(lock_screen + "\nrequire('minnow.battery')")
                    .contains("error there is no module 'minnow.battery'"));
    EXPECT_EQ(problems(lock_screen + "\nui.bar { content = function() return ui.row {} end }"),
              "3:0 error the lock screen shows only ui.lock_screen\n");
    EXPECT_EQ(
        problems(lock_screen + "\nui.lock_screen { content = function() return ui.row {} end }"),
        "3:0 error there is already a lock screen. It covers every monitor\n");

    // The name of the file says what it should be.
    auto folder = testing::TempDir() + "minnow-check-XXXXXX";
    ASSERT_NE(mkdtemp(folder.data()), nullptr);
    std::ofstream(folder + "/init.lua") << lock_screen;
    std::ofstream(folder + "/lock.lua") << "local ui = require('minnow.ui')";
    const auto shell = check_file(*loop, folder, "init.lua");
    const auto lock = check_file(*loop, folder, "lock.lua");
    std::filesystem::remove_all(folder);
    ASSERT_EQ(shell.problems.size(), 1U);
    EXPECT_EQ(shell.problems[0].line, 2);
    EXPECT_TRUE(shell.problems[0].message.contains("a file of its own"));
    ASSERT_EQ(lock.problems.size(), 1U);
    EXPECT_TRUE(lock.problems[0].message.contains("describes no lock screen"));
}

// The driver costs more memory than the rest of a simple bar, so nobody should have to
// guess what loads it.
TEST_F(CheckTest, NamesWhatNeedsTheGraphicsCard) {
    const std::string config = std::string(start) + R"(
ui.defaults { button = { blur = 4 } }
ui.bar { content = function() return ui.row {
  ui.shader { code = "vec4 color(vec2 position) { return vec4(1); }" },
  ui.box { blur = 0 },
  ui.box { blur = function() return lamp.percent end },
  ui.when { condition = function() return false end, function()
    return ui.image { source = "window:abc" }
  end },
} end })";
    const auto result = check(config);
    EXPECT_FALSE(result.failed()) << result.text();
    EXPECT_FALSE(result.lock_screen);
    EXPECT_TRUE(result.text().contains(
        R"(Minnow loads the graphics driver while one of these is shown:
    init.lua:3: blur inside a window
    init.lua:5: a shader
    init.lua:7: blur inside a window
    init.lua:9: a live picture of a window
)")) << result.text();
    EXPECT_TRUE(result.json().contains(
        R"("gpu": [{"file": "init.lua", "line": 3, "need": "blur inside a window"}, {"file")"))
        << result.json();
    EXPECT_TRUE(check(config + "\nui.defaults { gpu = { enabled = false } }").gpu.empty());
    const auto lock = check(R"(local ui = require('minnow.ui')
ui.lock_screen { content = function() return ui.column { ui.entry { password = true },
  ui.box { blur = 3 } } end })");
    EXPECT_TRUE(lock.text().contains("The lock screen does not use the graphics card, so these "
                                     "show their fallback:\n    init.lua:3: blur"))
        << lock.text();
}

TEST_F(CheckTest, WritesJson) {
    const auto json = check("print('a\"\\n\\xff')\nlocal x = lampp.y").json();
    EXPECT_EQ(json, R"({"ok": false, "problems": [
  {"severity": "error", "file": "init.lua", "line": 2, "column": 11, "message": "'lampp' is not declared.", "suggestion": null, "trace": []}
], "gpu": [], "output": ""}
)");
    EXPECT_EQ(
        check("print('a\"\\n\\xff')").json(),
        "{\"ok\": true, \"problems\": [\n], \"gpu\": [], \"output\": \"a\\\"\\n\uFFFD\\n\"}\n");
    EXPECT_EQ(check("print(1)").json(),
              "{\"ok\": true, \"problems\": [\n], \"gpu\": [], \"output\": \"1\\n\"}\n");
}

// Otherwise nobody would notice before a program asks for a password.
TEST_F(CheckTest, FindsPasswordsThatCouldGoAnywhere) {
    const auto config = [&](const std::string &option, const std::string &use) {
        return std::string(start) +
               "local admin, network = require('minnow.admin'), require('minnow.network')\n"
               "ui.panel { id = 'a', open = true, content = function() return ui.column { ui.each "
               "{\n"
               "items = function() return { admin.prompt } end, function(prompt)\n"
               "return ui.entry { password = true, " +
               option + " on_submit = function(it) " + use + " end } end } } end }";
    };
    EXPECT_EQ(problems(config("password_for = prompt,", "prompt:answer(it)")), "");
    EXPECT_EQ(
        problems(config("password_for = function() return admin.prompt end,", "prompt:answer(it)")),
        "");
    EXPECT_NE(problems(config("", "prompt:answer(it)")).find("password_for = THE_ADMIN_PROMPT"),
              std::string::npos);
    const auto wrong = problems(
        config("password_for = prompt,", "network.wifi_networks[1]:connect { password = it }"));
    EXPECT_NE(wrong.find("is for something else"), std::string::npos) << wrong;
}

} // namespace
} // namespace minnow::script
