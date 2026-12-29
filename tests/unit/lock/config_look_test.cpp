#include "lock/config_look.hpp"

#include "screen_fixture.hpp"
#include "script/problem.hpp"
#include "support/memory_search.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace minnow::lock {
namespace {

class ConfigLookTest : public ScreenTest {
  protected:
    void SetUp() override {
        ScreenTest::SetUp();
        auto pattern =
            (std::filesystem::temp_directory_path() / "minnow-lock-look-XXXXXX").string();
        ASSERT_NE(mkdtemp(pattern.data()), nullptr);
        folder = pattern;
        look = [this](shell::Toolkit &toolkit) {
            auto result = config_look(
                toolkit,
                {.folder = folder.string(),
                 .problem =
                     [this](const script::Problem &item) { mistakes.push_back(item.text()); },
                 .print = [this](std::string_view text) { output += std::string(text) + "\n"; },
                 .broken =
                     [this] {
                         ++broken;
                         screen->use_built_in_look();
                     }});
            loaded = result != nullptr;
            return result;
        };
    }
    void TearDown() override {
        if (HasFailure()) {
            for (const auto &item : mistakes) {
                std::printf("%s\n", item.c_str());
            }
            std::printf("%s\n", output.c_str());
        }
        ScreenTest::TearDown();
        std::filesystem::remove_all(folder);
    }
    void write(const std::string &text, const std::string &name = "lock.lua") const {
        std::ofstream(folder / name) << "local minnow = require('minnow')\n"
                                        "local ui = require('minnow.ui')\n"
                                        "local time = require('minnow.time')\n"
                                        "local lock_screen = require('minnow.lock_screen')\n"
                                     << text;
    }
    void expect_unlocks() {
        type({KEY_ESC, KEY_A, KEY_B, KEY_C, KEY_ENTER});
        until([&] { return ended.has_value(); });
        EXPECT_EQ(ended, Screen::End::unlocked);
    }

    std::filesystem::path folder;
    std::vector<std::string> mistakes;
    std::string output;
    bool loaded = false;
    int broken = 0;
};

// Whoever finds the computer locked must not see what is open.
TEST_F(ConfigLookTest, NeverShowsPicturesOfWindows) {
    auto &mail =
        compositor.add_program({.identifier = "mail", .size = {80, 40}, .color = 0xff00ff00});
    write(R"(
        ui.lock_screen { background = "#0000ff", content = function()
            return ui.box { width = "100%", height = "100%",
                ui.image { position = "absolute", left = 0, top = 0, width = 80, height = 40,
                           source = "picture:mail", refresh_every = 1,
                           fallback = { background = "#ff0000" } },
                ui.entry { width = 300 },
            }
        end })");
    lock();
    EXPECT_TRUE(loaded);
    const auto &pixels = compositor.window()->content;
    EXPECT_TRUE(std::ranges::contains(pixels, 0xffff0000));
    EXPECT_FALSE(std::ranges::contains(pixels, 0xff00ff00));
    EXPECT_EQ(mail.asked, 0);
    EXPECT_EQ(compositor.program_lists(), 0U);
    expect_unlocks();
}

TEST_F(ConfigLookTest, ShowsWhatHappens) {
    std::ofstream(folder / "theme.lua") << "return { background = '#ff0000' }";
    write(R"(
        local theme = require("theme")
        minnow.watch(function()
            print(lock_screen.typed, lock_screen.checking, lock_screen.problem,
                  lock_screen.message, lock_screen.caps_lock, lock_screen.layout)
        end)
        ui.lock_screen {
            background = theme.background,
            content = function(monitor)
                print(monitor.name, monitor.width, monitor.height, monitor.scale)
                return ui.column {
                    ui.text { function() return time.format("%H:%M") end },
                    ui.entry { width = 300 },
                }
            end,
        })");
    lock();
    EXPECT_TRUE(loaded);
    EXPECT_EQ(compositor.window()->pixel(1900, 1000), 0xffff0000);
    EXPECT_TRUE(output.contains("TEST-1\t1920\t1080\t1")) << output;
    EXPECT_TRUE(output.contains("0\tfalse\tnil\tnil\tfalse\tEnglish (US)\n")) << output;
    output.clear();
    type({KEY_X});
    seat().modifiers(0, 2);
    settle();
    EXPECT_TRUE(output.contains("1\tfalse\tnil\tnil\ttrue\tEnglish (US)\n")) << output;
    type({KEY_ENTER});
    until([&] { return output.contains("0\tfalse\tWrong password\tnil\ttrue"); });
    EXPECT_TRUE(output.contains("0\ttrue\tnil\tnil\ttrue")) << output;
    seat().modifiers(0);
    play("hPassword: |read|iTouch the key|hang");
    type({KEY_A, KEY_ENTER});
    until([&] { return output.contains("Touch the key"); });
    type({KEY_ESC});
    play("hPassword: |read|expect abc|y|exit 0");
    expect_unlocks();
    EXPECT_EQ(mistakes, std::vector<std::string>());
}

TEST_F(ConfigLookTest, HasDefaultsOfItsOwn) {
    write(R"(
        ui.defaults { lock_screen = { background = "#ff0000", blur = false } }
        ui.lock_screen { content = function() return ui.row {} end })");
    lock();
    EXPECT_TRUE(loaded);
    EXPECT_EQ(compositor.window()->pixel(1900, 1000), 0xffff0000);
    expect_unlocks();
}

TEST_F(ConfigLookTest, NeverGetsThePassword) {
    write(R"(
        local function tell(...) print("event", ...) end
        local function look()
            for _, id in ipairs { "one", "two" } do
                local entry = ui.find(id)
                if entry then
                    print("text", entry.text)
                    entry:select_all()
                end
            end
        end
        minnow.watch(function() return lock_screen.typed end, look)
        ui.lock_screen {
            on_key = tell,
            content = function()
                return ui.column {
                    on_key = tell,
                    ui.entry { id = "one", width = 300, autofocus = true, password = false,
                               on_change = tell, on_submit = tell, on_key = tell },
                    ui.entry { id = "two", width = 300, on_change = tell, tooltip = "Look",
                               password = function() return lock_screen.typed % 2 == 0 end },
                    ui.button { "Unlock", on_click = tell },
                }
            end,
        })");
    // Typed letter by letter from here, so that the test itself has no copy.
    const std::string backwards = "yreuqzxjvk";
    const std::vector<std::uint32_t> keys{KEY_K, KEY_V, KEY_J, KEY_X, KEY_Z,
                                          KEY_Q, KEY_U, KEY_E, KEY_R, KEY_Y};
    lock();
    ASSERT_TRUE(loaded);
    type(keys);
    EXPECT_FALSE(output.contains("event")) << output;
    EXPECT_FALSE(output.contains("kv")) << output;
    EXPECT_TRUE(output.contains("text")) << output;
    if (test::can_search_memory) {
        EXPECT_EQ(test::count_in_memory(backwards), 1);
    }
    expect_unlocks();
    EXPECT_FALSE(output.contains("event")) << output;
    EXPECT_FALSE(output.contains("abc")) << output;
}

TEST_F(ConfigLookTest, AMistakeGivesThePlainLook) {
    const std::vector<std::pair<std::string, std::string>> cases{
        {"ui.lock_screen {", "expected"},
        {"error('no')", "no"},
        {"print('nothing')", "ui.lock_screen"},
        {"ui.bar { content = function() return ui.text { 'x' } end }", "only ui.lock_screen"},
        {"for i = 1, 2 do ui.lock_screen { content = function() return ui.text { 'x' } end } end",
         "already a lock screen"},
        {"ui.lock_screen { colour = 'red', content = function() return ui.text { 'x' } end }",
         "colour"},
        {"require('minnow.battery')", "no module"},
        {"while true do end", "never ends"},
    };
    const auto fonts = std::move(*text::Engine::create());
    for (const auto &[text, message] : cases) {
        write(text);
        shell::Toolkit tools(*loop, *fonts, {}, {});
        mistakes.clear();
        EXPECT_EQ(look(tools), nullptr) << text;
        ASSERT_FALSE(mistakes.empty()) << text;
        EXPECT_TRUE(mistakes.at(0).contains(message)) << text << "\n" << mistakes.at(0);
    }
    std::filesystem::remove(folder / "lock.lua");
    shell::Toolkit tools(*loop, *fonts, {}, {});
    EXPECT_EQ(look(tools), nullptr);
}

TEST_F(ConfigLookTest, APlainLookReplacesOneThatBreaks) {
    write(R"(
        ui.lock_screen {
            background = "#ff0000",
            content = function()
                return ui.column {
                    ui.entry { width = 300 },
                    ui.text { function()
                        if lock_screen.problem then error('broken') end
                        return ""
                    end },
                }
            end,
        })");
    lock();
    EXPECT_TRUE(loaded);
    EXPECT_EQ(compositor.window()->pixel(1900, 1000), 0xffff0000);
    type({KEY_X, KEY_ENTER});
    until([&] { return broken > 0 && compositor.window()->pixel(1900, 1000) != 0xffff0000; });
    EXPECT_EQ(mistakes.size(), 1U);
    expect_unlocks();
}

TEST_F(ConfigLookTest, ContentThatFailsIsReplaced) {
    write("ui.lock_screen { content = function() error('broken') end }");
    lock();
    until([&] { return broken > 0; });
    expect_unlocks();
}

TEST_F(ConfigLookTest, NothingRunsWhileTheMonitorIsOff) {
    write(R"(
        ui.lock_screen {
            content = function()
                return ui.text { function() print("tick") return time.format("%H:%M:%S") end }
            end,
        })");
    lock();
    output.clear();
    until([&] { return output.contains("tick"); });
    compositor.hold_frames = true;
    pass(6s);
    output.clear();
    pass(2s);
    EXPECT_EQ(output, "");
    compositor.hold_frames = false;
    compositor.finish_frames();
    until([&] { return output.contains("tick"); });
    expect_unlocks();
}

} // namespace
} // namespace minnow::lock
