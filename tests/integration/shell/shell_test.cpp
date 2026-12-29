#include "support/desktop.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <linux/input-event-codes.h>
#include <source_location>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

// The real programs on real compositors: minnow and minnowctl.
namespace minnow::test {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr std::uint32_t red = 0xffff0000, green = 0xff00ff00, blue = 0xff0000ff;

struct Outcome {
    int code = -1;
    std::string output;
};

class ShellTest : public testing::TestWithParam<const char *> {
  protected:
    void SetUp() override {
        if (std::string_view(GetParam()) == "niri") {
            outer = Desktop::start("sway", 1);
            desktop = outer ? Desktop::start("niri", 1, outer.get(), focus_follows_mouse) : nullptr;
        } else {
            desktop = Desktop::start(GetParam(), monitors, nullptr, focus_follows_mouse);
        }
        if (!desktop) {
            GTEST_SKIP() << GetParam() << " is not installed";
        }
        folder = desktop->folder() / "minnow-test";
        std::filesystem::create_directories(folder / "config" / "minnow");
        std::filesystem::create_directories(folder / "run");
        std::filesystem::permissions(folder / "run", std::filesystem::perms::owner_all);
        setenv("WAYLAND_DISPLAY", desktop->socket(), 1);
        setenv("XDG_RUNTIME_DIR", (folder / "run").c_str(), 1);
        setenv("MINNOW_DATA", MINNOW_DATA, 1);
        setenv("XDG_CONFIG_HOME", (folder / "config").c_str(), 1);
    }
    void TearDown() override {
        if (minnow > 0) {
            kill(minnow, SIGTERM);
            EXPECT_EQ(wait(), 0);
        }
        unsetenv("SWAYSOCK");
    }

    // As in every program that Sway starts.
    void name_sway() const {
        for (const auto &file : std::filesystem::directory_iterator(desktop->folder())) {
            if (file.path().filename().string().starts_with("sway-ipc.")) {
                setenv("SWAYSOCK", file.path().c_str(), 1);
            }
        }
    }

    static pid_t spawn(std::vector<std::string> arguments, int output) {
        std::vector<char *> list;
        for (auto &argument : arguments) {
            list.push_back(argument.data());
        }
        list.push_back(nullptr);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, output, 1);
        posix_spawn_file_actions_adddup2(&actions, output, 2);
        pid_t pid = -1;
        const int failed = posix_spawn(&pid, list.front(), &actions, nullptr, list.data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        if (failed != 0) {
            throw std::runtime_error("could not start " + arguments.front());
        }
        return pid;
    }
    static Outcome run(std::vector<std::string> arguments) {
        int ends[2];
        if (pipe2(ends, O_CLOEXEC) != 0) {
            throw std::runtime_error("no pipe");
        }
        const pid_t pid = spawn(std::move(arguments), ends[1]);
        close(ends[1]);
        Outcome outcome;
        std::array<char, 4096> buffer{};
        for (ssize_t size = 0; (size = read(ends[0], buffer.data(), buffer.size())) > 0;) {
            outcome.output.append(buffer.data(), static_cast<std::size_t>(size));
        }
        close(ends[0]);
        int status = 0;
        waitpid(pid, &status, 0);
        outcome.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        return outcome;
    }
    static Outcome ctl(std::vector<std::string> arguments) {
        arguments.insert(arguments.begin(), MINNOWCTL);
        return run(std::move(arguments));
    }

    void write(const std::string &text) const {
        std::ofstream(folder / "config" / "minnow" / "init.lua") << text;
    }
    void start(const std::string &config) {
        write(config);
        start_minnow();
    }
    void start_minnow() {
        const int log = open((folder / "log").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
        minnow = spawn({MINNOW}, log);
        close(log);
        until([] { return ctl({"status"}).code == 0; });
    }
    std::string log() const {
        std::ifstream file(folder / "log");
        return {std::istreambuf_iterator(file), {}};
    }
    // The exit code of Minnow.
    int wait() {
        int status = 0;
        until([&] { return waitpid(minnow, &status, WNOHANG) == minnow; });
        minnow = -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

    static void until(const std::function<bool()> &condition,
                      std::source_location where = std::source_location::current()) {
        const auto deadline = Clock::now() + 20s;
        while (!condition()) {
            if (Clock::now() > deadline) {
                throw std::runtime_error("nothing happened in 20 s, waiting in line " +
                                         std::to_string(where.line()));
            }
            std::this_thread::sleep_for(20ms);
        }
    }
    static bool similar(std::uint32_t a, std::uint32_t b) {
        const auto close = [&](int shift) {
            return std::abs(static_cast<int>(a >> shift & 0xff) -
                            static_cast<int>(b >> shift & 0xff)) <= 8;
        };
        return close(16) && close(8) && close(0);
    }
    void expect_color(const std::string &monitor, int x, int y, std::uint32_t color) const {
        std::uint32_t seen = 0;
        const auto deadline = Clock::now() + 10s;
        do {
            std::this_thread::sleep_for(20ms);
            seen = desktop->screenshot(monitor).at(x, y);
        } while (!similar(seen, color) && Clock::now() < deadline);
        EXPECT_TRUE(similar(seen, color))
            << std::hex << seen << " on " << monitor << std::dec << " at " << x << ", " << y;
    }

    int monitors = 2; // niri has one
    bool focus_follows_mouse = false;
    std::unique_ptr<Desktop> outer, desktop; // the first only for niri
    std::filesystem::path folder;
    pid_t minnow = -1;
};

std::string bar(const std::string &color) {
    return R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local state = minnow.state { on = false }
        ui.bar { id = "main", height = 30, background = ")" +
           color + R"(", content = function()
          return ui.button { width = 100, height = 30, id = "button",
            background = function() return state.on and "#00ff00" or "#0000ff" end,
            on_click = function() state.on = not state.on end }
        end }
        minnow.command("get", function() return tostring(state.on) end)
    )";
}

TEST_P(ShellTest, ShowsTheBarAndReactsToClicks) {
    start(bar("#ff0000"));
    for (const auto *monitor : {"HEADLESS-1", "HEADLESS-2"}) {
        expect_color(monitor, 50, 15, blue);
        expect_color(monitor, 500, 29, red);
    }
    const auto tree = ctl({"tree"});
    EXPECT_EQ(tree.code, 0);
    EXPECT_TRUE(tree.output.contains("\"button\"")) << tree.output;
    desktop->move_pointer(50, 15);
    desktop->press(BTN_LEFT, true);
    desktop->press(BTN_LEFT, false);
    expect_color("HEADLESS-1", 50, 15, green);
    EXPECT_EQ(ctl({"call", "get"}).output, "true\n");
    EXPECT_EQ(log(), "");
}

TEST_P(ShellTest, FollowsTheMonitors) {
    start(bar("#ff0000"));
    expect_color("HEADLESS-2", 500, 29, red);
    desktop->set_monitor("HEADLESS-2", true, 1.5);
    expect_color("HEADLESS-2", 500, 44, red);
    expect_color("HEADLESS-2", 149, 44, blue);
    for (int i = 0; i < 3; ++i) {
        desktop->set_monitor("HEADLESS-2", false);
        until([] { return !ctl({"status"}).output.contains("HEADLESS-2"); });
        desktop->set_monitor("HEADLESS-2", true);
        expect_color("HEADLESS-2", 500, 29, red);
        expect_color("HEADLESS-1", 500, 29, red);
    }
    EXPECT_EQ(log(), "");
}

TEST_P(ShellTest, ReloadsWhenTheConfigChanges) {
    start(bar("#ff0000"));
    expect_color("HEADLESS-1", 500, 15, red);
    write(bar("#00ff00"));
    expect_color("HEADLESS-1", 500, 15, green);
    write("broken");
    until([this] { return !log().empty(); });
    const auto reload = ctl({"reload"});
    EXPECT_EQ(reload.code, 1);
    EXPECT_TRUE(reload.output.contains("init.lua:1")) << reload.output;
    expect_color("HEADLESS-1", 500, 15, green);
    // The message is in the corner, below the bar.
    std::uint32_t color = 0;
    until([&] {
        color = desktop->screenshot("HEADLESS-1").at(1260, 60);
        const auto other = desktop->screenshot("HEADLESS-2").at(1260, 60);
        return similar(color, 0xff2a1c20) || similar(other, 0xff2a1c20);
    });
    write(bar("#ff0000"));
    EXPECT_EQ(ctl({"reload"}).code, 0);
    expect_color("HEADLESS-1", 500, 15, red);
    EXPECT_FALSE(ctl({"status"}).output.contains("Problem"));
}

TEST_P(ShellTest, ProgramsEndWithTheRightCode) {
    EXPECT_EQ(ctl({"status"}).code, 3);
    EXPECT_EQ(ctl({}).code, 2);
    EXPECT_EQ(ctl({"nonsense"}).code, 2);
    EXPECT_EQ(ctl({"--help"}).code, 0);
    const auto none = run({MINNOW});
    EXPECT_EQ(none.code, 1);
    EXPECT_TRUE(none.output.contains("minnow/init.lua") && none.output.contains("minnow init"))
        << none.output;
    EXPECT_EQ(run({MINNOW, "--nonsense"}).code, 2);

    start(bar("#ff0000"));
    EXPECT_EQ(ctl({"call", "nothing"}).code, 1);
    EXPECT_EQ(ctl({"tree", "nothing"}).code, 1);
    const auto second = run({MINNOW});
    EXPECT_EQ(second.code, 1);
    EXPECT_TRUE(second.output.contains("already running")) << second.output;
    expect_color("HEADLESS-1", 500, 15, red);
    EXPECT_EQ(ctl({"quit"}).code, 0);
    EXPECT_EQ(wait(), 0);
    EXPECT_EQ(ctl({"status"}).code, 3);
}

TEST_P(ShellTest, ACommandDoesNotWaitForeverIfMinnowHangs) {
    start(bar("#ff0000"));
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    for (const auto &file : std::filesystem::directory_iterator(folder / "run" / "minnow")) {
        if (file.is_socket()) {
            file.path().string().copy(address.sun_path, sizeof(address.sun_path) - 1);
        }
    }
    kill(minnow, SIGSTOP);
    // Others wait already, as many as there is room for.
    std::vector<int> others;
    do {
        others.push_back(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    } while (
        connect(others.back(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0);
    const auto answer = ctl({"status"});
    EXPECT_EQ(answer.code, 1);
    EXPECT_TRUE(answer.output.contains("does not answer")) << answer.output;
    std::ranges::for_each(others, close);
    kill(minnow, SIGCONT);
    until([] { return ctl({"status"}).code == 0; });
}

// Pictures of three windows of its own, also of those that nobody can see.
TEST_P(ShellTest, ShowsPicturesOfWindows) {
    name_sway();
    start(R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local windows = require("minnow.windows")
        local state = minnow.state { color = "#0000ff", shown = true }
        ui.bar { id = "main", height = 40, background = "#000000", content = function()
          return ui.row { align = "start", visible = function() return state.shown end,
            ui.each { items = function() return { "one", "two", "three" } end, function(name)
              local function window()
                for _, window in ipairs(windows.all) do
                  if window.title == name then return window end
                end
              end
              return ui.image { width = 80, height = 40, fit = "fill", shrink = 0,
                source = function() return window() and window().picture or "" end,
                refresh_every = name == "one" and 0.2 or 0,
                fallback = { background = "#ff0000" } }
            end },
          }
        end }
        for _, name in ipairs { "one", "two", "three" } do
          ui.window { id = name, title = name, width = 300, height = 200, open = true,
            background = function() return name == "one" and state.color or "#00ff00" end,
            content = function() return ui.row {} end }
        end
        minnow.command("color", function(color) state.color = color end)
        minnow.command("show", function(on) state.shown = on == "yes" end)
        minnow.command("count", function()
          local count = 0
          for _, window in ipairs(windows.all) do count = count + (window.picture and 1 or 0) end
          return tostring(count)
        end)
        minnow.command("hide", function(name)
          if not windows.supports("minimize") then return "no" end
          for _, window in ipairs(windows.all) do
            if window.title == name then window.minimized = true end
          end
        end)
        minnow.command("gone", function(name)
          for _, window in ipairs(windows.all) do
            if window.title == name then
              return tostring(window.minimized or (window.workspace and not window.workspace.active))
            end
          end
        end)
        minnow.command("take", function()
          for _, window in ipairs(windows.all) do window:take_picture() end
        end)
        minnow.command("close", function(name)
          for _, window in ipairs(windows.all) do
            if window.title == name then window:close() end
          end
        end)
    )");
    until([] { return ctl({"call", "count"}).output == "3\n"; });
    expect_color("HEADLESS-1", 40, 20, blue);
    expect_color("HEADLESS-1", 120, 20, green);
    expect_color("HEADLESS-1", 200, 20, green);
    // It follows the window, slowly.
    EXPECT_EQ(ctl({"call", "color", "#ff00ff"}).code, 0);
    expect_color("HEADLESS-1", 40, 20, 0xffff00ff);
    // One that is hidden still has a picture, also a new one. Sway cannot minimize.
    const auto hidden = ctl({"call", "hide", "two"});
    EXPECT_EQ(hidden.code, 0) << hidden.output;
    if (hidden.output == "no\n") {
        ASSERT_EQ(run({"/usr/bin/env", "swaymsg", "[title=two] move to workspace second"}).code, 0);
    }
    until([] { return ctl({"call", "gone", "two"}).output == "true\n"; });
    EXPECT_EQ(ctl({"call", "show", "no"}).code, 0);
    expect_color("HEADLESS-1", 120, 20, 0xff000000);
    EXPECT_EQ(ctl({"call", "show", "yes"}).code, 0);
    expect_color("HEADLESS-1", 120, 20, green);
    EXPECT_EQ(ctl({"call", "take"}).code, 0);
    expect_color("HEADLESS-1", 120, 20, green);
    // A closed window has no picture any more, and nothing asks for one.
    EXPECT_EQ(ctl({"call", "close", "three"}).code, 0);
    expect_color("HEADLESS-1", 200, 20, 0xff000000);
    EXPECT_EQ(log(), "");
}

// Green buttons are active, blue ones are not. The workspaces come first.
constexpr const char *taskbar = R"(
    local minnow = require("minnow")
    local ui = require("minnow.ui")
    local windows = require("minnow.windows")
    local workspaces = require("minnow.workspaces")
    local function button(item, click)
      return ui.button { width = 100, height = 30, on_click = click,
        background = function() return item.active and "#00ff00" or "#0000ff" end }
    end
    ui.bar { id = "taskbar", height = 30, background = "#000000", content = function(monitor)
      return ui.row {
        ui.each { items = function() return workspaces.on(monitor.name) end, key = "id",
          function(workspace)
            return button(workspace, function() workspace:activate() end)
          end },
        ui.each { items = function() return windows.all end, key = "id",
          function(window) return button(window, function() window:focus() end) end },
      }
    end }
    local apps = {}
    for _, name in ipairs { "one", "two" } do
      apps[name] = ui.window { id = name, title = name, width = 100, height = 100,
                               content = function() return ui.row {} end }
    end
    minnow.command("open", function(name) apps[name]:open() end)
    minnow.command("windows", function()
      local names = {}
      for _, window in ipairs(windows.all) do
        local place = window.workspace and window.workspace.name or "?"
        names[#names + 1] = window.title .. " on " .. place
      end
      return table.concat(names, ", ")
    end)
    minnow.command("workspaces", function(monitor)
      local names = {}
      for _, workspace in ipairs(workspaces.on(monitor)) do
        names[#names + 1] = workspace.name .. (workspace.active and "*" or "")
      end
      return table.concat(names, " ")
    end)
)";

// The compositor is a real one, but its monitors are not.
TEST_P(ShellTest, MonitorsSleepWhileNobodyIsThere) {
    desktop->move_pointer(100, 100);
    // Awake lasts only half a second, too short to ask for on a slow computer. So the
    // config notes each change, in the order in which the compositor tells.
    start(R"(
        local minnow = require("minnow")
        local idle, monitors = require("minnow.idle"), require("minnow.monitors")
        local notes = {}
        local function note(text) return function() notes[#notes + 1] = text end end
        local away = idle.watch { after = 0.5, on_idle = note("away"), on_return = note("back") }
        -- The same clock, which also runs while the computer is kept awake.
        idle.watch { after = 1, ignore_keep_awake = true, on_idle = note("later") }
        minnow.watch(function() monitors.asleep = away.idle end)
        minnow.command("asleep", function() return tostring(monitors.asleep) end)
        minnow.command("notes", function()
            local text = table.concat(notes, " ")
            notes = {}
            return text
        end)
        minnow.command("awake", function(value) idle.keep_awake = value == "yes" end)
    )");
    const auto asleep = [] { return ctl({"call", "asleep"}).output; };
    std::string notes;
    const auto note = [&](std::string_view text) {
        until([&] { return (notes += ctl({"call", "notes"}).output + " ").contains(text); });
    };
    const auto off = [&] {
        if (std::string_view(GetParam()) != "sway") {
            return -1L; // only Sway tells
        }
        const auto text = run({"/usr/bin/env", "swaymsg", "-r", "-t", "get_outputs"}).output;
        long count = 0;
        for (std::size_t at = 0; (at = text.find("\"power\": false", at)) != std::string::npos;) {
            ++at;
            ++count;
        }
        return count;
    };
    const auto expect_off = [&](long count) {
        if (std::string_view(GetParam()) == "sway") {
            until([&] { return off() == count; });
        }
    };
    name_sway();
    until([&] { return asleep() == "true\n"; });
    expect_off(2);
    ctl({"call", "notes"});
    desktop->move_pointer(200, 200);
    note("back");
    // Sway turns the monitors on first. Should this take longer, or the computer be slow,
    // they are off again, which the test allows too.
    std::this_thread::sleep_for(100ms);
    ctl({"call", "awake", "yes"});
    ctl({"call", "notes"});
    notes.clear();
    desktop->move_pointer(100, 100);
    note("later");
    EXPECT_FALSE(notes.contains("away")) << notes;
    // On a slow computer, the second move may come after that.
    until([&] { return asleep() == "false\n"; });
    expect_off(0);
    ctl({"call", "awake", "no"});
    until([&] { return asleep() == "true\n"; });
    expect_off(2);
    // Nobody else would turn them on.
    kill(minnow, SIGTERM);
    EXPECT_EQ(wait(), 0);
    expect_off(0);
}

TEST_P(ShellTest, TheLockScreenDoesNotNeedMinnow) {
    const auto auth = folder / "auth";
    std::ofstream(auth)
        << "#!/bin/sh\nMINNOW_FAKE_AUTH='hPassword:|read|expect secret|y|exit 0' exec " MINNOW_FAKE
        << "\n";
    std::filesystem::permissions(auth, std::filesystem::perms::owner_all);
    setenv("MINNOW_TEST_AUTH", auth.c_str(), 1);
    setenv("MINNOW_IMAGE", MINNOW_IMAGE, 1);
    setenv("MINNOW_LOCK", MINNOW_LOCK, 1);
    desktop->add_keyboard();
    const std::string config = R"(
        local minnow = require("minnow")
        local lock = require("minnow.lock")
        local result = "nothing"
        minnow.command("lock", function()
          lock.lock(function(problem, message) result = problem and message or "locked" end)
        end)
        minnow.command("result", function() return result end)
        minnow.command("locked", function() return tostring(lock.locked) end)
        minnow.watch(function() print(lock.available, lock.locked) end)
    )";
    const auto says = [](const char *command, const std::string &answer) {
        std::string last;
        const auto deadline = Clock::now() + 20s;
        while ((last = ctl({"call", command}).output) != answer + "\n" && Clock::now() < deadline) {
            std::this_thread::sleep_for(20ms);
        }
        ASSERT_EQ(last, answer + "\n") << "of " << command;
    };
    start(config);
    EXPECT_EQ(ctl({"call", "locked"}).output, "false\n");
    ctl({"call", "lock"});
    ctl({"call", "lock"});
    says("result", "locked");
    says("locked", "true");
    kill(minnow, SIGKILL);
    wait();
    start(config);
    EXPECT_EQ(ctl({"call", "locked"}).output, "true\n");
    desktop->type("secret");
    desktop->tap(KEY_ENTER);
    says("locked", "false");
    unsetenv("MINNOW_LOCK");
    unsetenv("MINNOW_IMAGE");
    unsetenv("MINNOW_TEST_AUTH");
}

TEST_P(ShellTest, ShowsWindowsAndSwitchesWorkspaces) {
    // Sway makes workspaces when they are needed. labwc has two, shares them
    // between the monitors, and does not tell which windows are on them.
    const bool sway = std::string_view(GetParam()) == "sway";
    const auto expect = [](std::vector<std::string> command, std::string expected) {
        command.insert(command.begin(), "call");
        expected += expected.empty() ? "" : "\n";
        std::string answer;
        const auto deadline = Clock::now() + 10s;
        do {
            answer = ctl(command).output;
        } while (answer != expected && Clock::now() < deadline);
        EXPECT_EQ(answer, expected) << command[1];
    };
    const auto click = [this](int x) {
        desktop->move_pointer(x, 15);
        desktop->press(BTN_LEFT, true);
        desktop->press(BTN_LEFT, false);
    };
    if (sway) {
        name_sway();
        ASSERT_EQ(
            run({"/usr/bin/env", "swaymsg", "focus output HEADLESS-1; rename workspace to first"})
                .code,
            0);
    }
    start(taskbar);
    expect({"windows"}, "");
    expect({"workspaces", "HEADLESS-1"}, sway ? "first*" : "first* second");
    EXPECT_EQ(ctl({"call", "workspaces", "HEADLESS-2"}).output.contains("first"), !sway);

    ctl({"call", "open", "one"});
    expect({"windows"}, sway ? "one on first" : "one on ?");
    ctl({"call", "open", "two"});
    expect({"windows"}, sway ? "one on first, two on first" : "one on ?, two on ?");
    const int one = sway ? 150 : 250, two = one + 100;
    expect_color("HEADLESS-1", one, 15, blue);
    expect_color("HEADLESS-1", two, 15, green);
    click(one);
    expect_color("HEADLESS-1", one, 15, green);
    expect_color("HEADLESS-1", two, 15, blue);

    if (sway) {
        ASSERT_EQ(run({"/usr/bin/env", "swaymsg", "workspace second"}).code, 0);
    } else {
        click(150);
    }
    expect({"workspaces", "HEADLESS-1"}, "first second*");
    expect_color("HEADLESS-1", 50, 15, blue);
    expect_color("HEADLESS-1", 150, 15, green);
    click(50);
    expect({"workspaces", "HEADLESS-1"}, sway ? "first*" : "first* second");
    expect_color("HEADLESS-1", 50, 15, green);
    EXPECT_EQ(log(), "");
}

TEST_P(ShellTest, StartsWithTheConfigThatItWrites) {
    const auto written = run({MINNOW, "init"});
    EXPECT_EQ(written.code, 0) << written.output;
    const auto file = folder / "config" / "minnow" / "init.lua";
    ASSERT_TRUE(std::filesystem::exists(file)) << written.output;
    const auto checked = run({MINNOW, "check"});
    EXPECT_EQ(checked.code, 0);
    EXPECT_TRUE(checked.output.starts_with("No problems")) << checked.output;
    const auto picture = folder / "picture.png";
    EXPECT_EQ(run({MINNOW, "shot", picture}).code, 0);
    EXPECT_GT(std::filesystem::file_size(picture), 1000U);

    start_minnow();
    expect_color("HEADLESS-1", 600, 16, 0xff1e1e2e);
    const auto tree = ctl({"tree"}).output;
    EXPECT_TRUE(tree.contains(R"("type": "button")")) << "no workspaces: " << tree;
    EXPECT_EQ(log(), "");

    // It never overwrites what the user has.
    write("-- mine");
    EXPECT_EQ(run({MINNOW, "init"}).code, 0);
    EXPECT_EQ(std::filesystem::file_size(file), 7U);
}

TEST_P(ShellTest, ToolsTellWhetherTheyWorked) {
    write("local ui = require('minnow.ui')\nui.baar {}");
    const auto checked = run({MINNOW, "check"});
    EXPECT_EQ(checked.code, 1);
    EXPECT_TRUE(checked.output.contains("init.lua:2")) << checked.output;
    const auto picture = (folder / "picture.png").string();
    EXPECT_EQ(run({MINNOW, "shot", picture}).code, 1);
    EXPECT_FALSE(std::filesystem::exists(picture));
    EXPECT_EQ(run({MINNOW, "shot"}).code, 2);
    const auto word = run({MINNOW, "doc", "workspaces"});
    EXPECT_EQ(word.code, 0);
    EXPECT_TRUE(word.output.contains("minnow.workspaces")) << word.output;
    EXPECT_EQ(run({MINNOW, "doc", "xyzzyx"}).code, 1);
}

TEST_P(ShellTest, AConfigThatNeverEndsIsNotLoaded) {
    start(bar("#ff0000"));
    expect_color("HEADLESS-1", 500, 15, red);
    // Each function is stopped, but together they take too long.
    write(bar("#00ff00") +
          "for i = 1, 100 do minnow.after(1, function() while true do end end) end");
    const auto reload = ctl({"reload"});
    EXPECT_EQ(reload.code, 1);
    EXPECT_TRUE(reload.output.contains("init.lua")) << reload.output;
    EXPECT_EQ(ctl({"call", "get"}).output, "false\n");
    expect_color("HEADLESS-1", 500, 15, red);
}

TEST_P(ShellTest, NoticesTheEndOfTheCompositor) {
    start(bar("#ff0000"));
    desktop->signal(SIGKILL);
    EXPECT_EQ(wait(), 1);
    EXPECT_FALSE(log().empty());
}

// Two buttons of 100x40 at the top left open a menu and a panel, and a normal
// window belongs to somebody else. "log" tells what happened.
std::string windows(const std::string &bar_keyboard, const std::string &panel_keyboard) {
    return R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local state = minnow.state { log = "", over = false }
        local function log(word) state.log = state.log .. word .. " " end
        local function entry(name)
          return ui.entry { width = 200, height = 40, autofocus = true,
                            on_change = function(text) log(name .. "=" .. text) end }
        end
        local function window(name, options)
          options.id, options.background, options.padding = name, "#0000ff", 10
          options.on_open = function() log(name) end
          options.on_close = function() log("no-" .. name) end
          options.content = options.content or function() return entry(name) end
          return options
        end
        local menu = ui.popup(window("menu", { attach_to = "button" }))
        local held = ui.popup(window("held", { attach_to = "button", keyboard = "always" }))
        local panel = ui.panel(window("panel", { position = "right", keyboard = ")" +
           panel_keyboard + R"(", close_on_click_outside = true }))
        local app = ui.window(window("app", { width = 300, height = 200 }))
        ui.bar { id = "main", height = 40, background = "#ff0000", keyboard = ")" +
           bar_keyboard + R"(", content = function()
          return ui.row { gap = 0,
            ui.button { id = "button", width = 100, height = 40,
                        on_click = function() menu:toggle() end },
            ui.button { width = 100, height = 40, on_click = function() panel:toggle() end },
          }
        end }
        minnow.command("app", function() app:open() end)
        minnow.command("held", function() held:toggle() end)
        minnow.command("log", function() local log = state.log; state.log = ""; return log end)
    )";
}

// The first button opens a menu without an entry.
std::string menus(const std::string &options = "") {
    auto config = windows("none", "none");
    const std::string_view opens = "on_click = function() menu:toggle() end";
    config.replace(config.find(opens), opens.size(), "on_click = function() plain:toggle() end");
    const std::string_view place = "local app = ";
    return config.insert(config.find(place), R"(
        local plain = ui.popup(window("plain", { attach_to = "button", )" +
                                                 options + R"(
          content = function() return ui.button { width = 200, height = 40,
            on_click = function() log("clicked") end } end }))
        )");
}

class KeyboardTest : public ShellTest {
  protected:
    KeyboardTest() { monitors = 1; }
    void SetUp() override {
        ShellTest::SetUp();
        if (desktop && on_sway()) {
            name_sway();
        }
    }
    // Clicks before the bar is there would go to the desktop, where labwc opens a
    // menu that takes all the next ones.
    void start(const std::string &config) {
        ShellTest::start(config);
        expect_color(monitor(), 700, 20, red);
    }
    void stop() {
        kill(minnow, SIGTERM);
        EXPECT_EQ(wait(), 0);
        until([&] { return !similar(desktop->screenshot(monitor()).at(700, 20), red); });
    }
    static bool on_sway() { return std::string_view(GetParam()) == "sway"; }
    void click(int x, int y) {
        desktop->move_pointer(x, y);
        desktop->press(BTN_LEFT, true);
        desktop->press(BTN_LEFT, false);
    }
    // Waits until this much was logged since the last time.
    static void expect_log(const std::string &expected) {
        std::string seen;
        const auto deadline = Clock::now() + 10s;
        do {
            const auto more = ctl({"call", "log"}).output;
            seen += more.substr(0, more.find('\n'));
        } while (seen.size() < expected.size() && Clock::now() < deadline);
        EXPECT_EQ(seen, expected);
    }
    // It draws once it can have the keyboard.
    void expect_popup(const std::string &name) const {
        expect_log(name + " ");
        expect_color(monitor(), 5, 47, blue);
    }
    static const char *monitor() {
        return std::string_view(GetParam()) == "niri" ? "winit" : "HEADLESS-1";
    }
    // Types into the normal window until it has the keyboard.
    void type_into_app() {
        std::string seen;
        until([&] {
            desktop->tap(KEY_A);
            seen += ctl({"call", "log"}).output;
            return seen.contains("app=");
        });
        // Letters that came too late for the last answer.
        until([] { return ctl({"call", "log"}).output.empty(); });
    }
    void click_twice(const std::string &panel_keyboard) {
        start(windows("none", panel_keyboard));
        for (int i = 0; i < 3; ++i) {
            click(150, 20);
            expect_log("panel ");
            click(150, 20);
            expect_log("no-panel ");
        }
        // Nothing follows later.
        ctl({"status"});
        EXPECT_EQ(ctl({"call", "log"}).output, "");
        EXPECT_EQ(log(), "");
    }
    void open_app() {
        ctl({"call", "app"});
        expect_log("app ");
        type_into_app();
    }
};

TEST_P(KeyboardTest, PopupsGetTheKeysAndGiveThemBack) {
    start(windows("none", "none"));
    open_app();
    for (int i = 0; i < 2; ++i) {
        click(50, 20);
        expect_popup("menu");
        desktop->tap(KEY_B);
        desktop->tap(KEY_C);
        expect_log("menu=b menu=bc ");
        desktop->tap(KEY_ESC);
        expect_log("no-menu ");
        type_into_app();
    }
    // A command opens it, and it wants the keyboard anyway.
    ctl({"call", "held"});
    expect_popup("held");
    desktop->tap(KEY_B);
    expect_log("held=b ");
    desktop->tap(KEY_ESC);
    expect_log("no-held ");
    EXPECT_EQ(log(), "");
}

TEST_P(KeyboardTest, PopupsGetTheKeysOfABarThatHasThem) {
    start(windows("on_click", "none"));
    open_app();
    click(50, 20);
    expect_popup("menu");
    desktop->tap(KEY_B);
    expect_log("menu=b ");
    desktop->tap(KEY_ESC);
    expect_log("no-menu ");
    EXPECT_EQ(log(), "");
}

// Sway forgets the window with the keyboard after a click in a popup that has it.
TEST_P(KeyboardTest, AClickInAMenuLeavesTheKeyboardToTheWindow) {
    start(menus());
    open_app();
    for (int i = 0; i < 2; ++i) {
        click(50, 20);
        expect_popup("plain");
        click(50, 70);
        expect_log("clicked ");
        if (on_sway()) {
            desktop->tap(KEY_ESC); // for the window
            click(50, 20);
        } else {
            desktop->tap(KEY_ESC);
        }
        expect_log("no-plain ");
        type_into_app();
    }
    EXPECT_EQ(log(), "");
}

TEST_P(KeyboardTest, AMenuGetsTheKeyboardIfTheConfigSaysSo) {
    for (const std::string setting : {"menu", "defaults"}) {
        start(setting == "menu" ? menus(R"(keyboard = "on_click",)")
                                : R"(require("minnow.ui").defaults {
                                      popup = { keyboard = "on_click" } })" +
                                      menus());
        open_app();
        click(50, 20);
        expect_popup("plain");
        desktop->tap(KEY_ESC);
        expect_log("no-plain ");
        type_into_app();
        EXPECT_EQ(log(), "");
        stop();
    }
}

TEST_P(KeyboardTest, ASecondClickOnTheButtonClosesAPanel) {
    click_twice("on_click");
}

TEST_P(KeyboardTest, ASecondClickClosesAPanelThatAlwaysHasTheKeyboard) {
    click_twice("always");
}

// A panel with close_on_click_outside, next to windows of another program.
TEST_P(KeyboardTest, OpensLinksInATextThatWasClicked) {
    // Backgrounds tell where the parts are.
    const std::string config = R"(
local ui = require("minnow.ui")
ui.bar { height = 30, background = "#ff0000", content = function() return ui.row {
  ui.text { "see ", { "website", link = "there", background = "#00ff00" }, " or ",
            { "stop", background = "#0000ff", on_click = function() print("stopped") end },
            size = 20, color = "#00000000", on_link = function(link) print("to " .. link) end },
} end }
)";
    start(config);
    const auto find = [&](std::uint32_t color) {
        const auto picture = desktop->screenshot(monitor());
        for (int x = 0; x < 600; ++x) {
            if (similar(picture.at(x, 15), color)) {
                return x;
            }
        }
        return -1;
    };
    until([&] { return find(green) > 0 && find(blue) > 0; });
    const int website = find(green) + 5, stop = find(blue) + 5;
    click(website, 15);
    until([&] { return log().contains("to there"); });
    click(stop, 15);
    until([&] { return log().contains("stopped"); });
    EXPECT_EQ(log(), "minnow: to there\nminnow: stopped\n");

    // A click that began before a reload opens nothing after it.
    desktop->press(BTN_LEFT, true);
    auto changed = config;
    changed.replace(changed.find("#ff0000"), 7, "#ff00ff");
    write(changed);
    expect_color(monitor(), 700, 20, 0xffff00ff);
    desktop->press(BTN_LEFT, false);
    click(website, 15);
    until([&] { return log().ends_with("stopped\nminnow: to there\n"); });
    EXPECT_EQ(log(), "minnow: to there\nminnow: stopped\nminnow: to there\n");
}

class PanelTest : public KeyboardTest {
  protected:
    void SetUp() override {
        KeyboardTest::SetUp();
        if (IsSkipped()) {
            return;
        }
        desktop->tap(KEY_A); // without a keyboard, no window gets it
        other = folder / "other";
        std::filesystem::create_directories(other / "minnow");
        std::filesystem::create_directories(other / "run");
        std::filesystem::permissions(other / "run", std::filesystem::perms::owner_all);
        std::ofstream(other / "minnow" / "init.lua") << R"(
            local ui = require("minnow.ui")
            local typed = ""
            for _, name in ipairs { "first", "second" } do
              local window = ui.window { id = name, width = 800, height = 400,
                background = "#00ff00", content = function()
                  return ui.entry { width = 200, autofocus = true,
                                    on_change = function(text) typed = text end }
                end }
              require("minnow").command(name, function() window:toggle() end)
            end
            local launcher = ui.panel { id = "launcher", keyboard = "always", content = function()
              return ui.entry { width = 200, autofocus = true,
                                on_change = function(text) typed = text end }
            end }
            require("minnow").command("launcher", function() launcher:toggle() end)
            require("minnow").command("typed", function()
              local text = typed
              typed = ""
              return text
            end)
        )";
        in_other([&] {
            const int log = open((other / "log").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
            program = spawn({MINNOW}, log);
            close(log);
            until([] { return ctl({"status"}).code == 0; });
        });
    }
    void TearDown() override {
        if (program > 0) {
            kill(program, SIGTERM);
            waitpid(program, nullptr, 0);
        }
        KeyboardTest::TearDown();
    }
    // Runs this with the folders of the other program.
    void in_other(const std::function<void()> &action) const {
        setenv("XDG_RUNTIME_DIR", (other / "run").c_str(), 1);
        setenv("XDG_CONFIG_HOME", other.c_str(), 1);
        action();
        setenv("XDG_RUNTIME_DIR", (folder / "run").c_str(), 1);
        setenv("XDG_CONFIG_HOME", (folder / "config").c_str(), 1);
    }
    void toggle_window(const std::string &name) const {
        in_other([&] { EXPECT_EQ(ctl({"call", name}).code, 0); });
    }
    void start_panel(const std::string &keyboard, const std::string &layer = "top") {
        auto config = windows("none", keyboard);
        config.insert(config.find("close_on_click_outside = true"), "layer = \"" + layer + "\", ");
        config.insert(config.find("close_on_click_outside = true"), R"(content = function()
            return ui.button { width = 200, height = 40, on_click = function() log("in") end,
              on_enter = function() state.over = true end,
              on_leave = function() state.over = false end }
          end, )");
        start(config + R"(minnow.command("over", function() return tostring(state.over) end)
            minnow.command("panel", function() panel:toggle() end))");
    }
    static void expect_over(const std::string &expected) {
        until([&] { return ctl({"call", "over"}).output.starts_with(expected); });
    }
    void open_panel() {
        click(150, 20);
        expect_log("panel ");
        expect_color(monitor(), 1064, 380, blue);
    }
    // Clicks arrive in it after the pointer, so it is still open. Twice, because
    // Minnow counts on the keyboard only once it has had it for a moment.
    void use_panel() {
        desktop->move_pointer(1160, 380);
        expect_over("true");
        for (int i = 0; i < 2; ++i) {
            click(1160, 380);
            expect_log("in ");
        }
    }
    void close_panel() {
        click(150, 20);
        expect_log("no-panel ");
    }
    void expect_closed(bool closed) {
        if (closed) {
            expect_log("no-panel ");
        } else {
            desktop->move_pointer(600, 400);
            expect_over("false");
            use_panel();
            close_panel();
        }
    }
    void try_panel(const std::string &keyboard) {
        // Only Sway tells a window that always has the keyboard about clicks elsewhere.
        const bool notices = keyboard == "on_click" || (keyboard == "always" && on_sway());
        const bool follows = keyboard == "on_click" && focus_follows_mouse;
        start_panel(keyboard);
        // Without any other window.
        open_panel();
        use_panel();
        if (follows && std::string_view(GetParam()) == "niri") {
            desktop->move_pointer(150, 20); // niri takes the keyboard away here too
            expect_log("no-panel ");
        } else {
            close_panel();
        }

        toggle_window("first");
        expect_color(monitor(), 600, 400, green);
        open_panel();
        if (!follows) {
            desktop->move_pointer(600, 400); // on the way from the button
            ctl({"status"});
        }
        use_panel();
        desktop->move_pointer(600, 400);
        if (follows) {
            expect_log("no-panel "); // the other program has the keyboard now
        } else {
            expect_over("false");
            use_panel();
            click(600, 400);
            expect_closed(notices);
        }

        open_panel();
        use_panel();
        toggle_window("second");
        expect_closed(notices);
        // Nothing follows later.
        ctl({"status"});
        EXPECT_EQ(ctl({"call", "log"}).output, "");
        EXPECT_EQ(log(), "");
    }

    // The panel and the menu have an entry, and below it a button that makes them
    // higher and lower again, from 100 to 160 pixels.
    void start_growing(const std::string &keyboard, bool closes = true) {
        auto config = windows("none", keyboard);
        const auto replace = [&](std::string_view from, const std::string &to) {
            config.replace(config.find(from), from.size(), to);
        };
        replace("function() return entry(name) end", R"(function()
            return ui.column { gap = 0, entry(name),
              ui.button { width = 200, height = 40,
                          on_click = function() state.more = not state.more end },
              ui.box { width = 200, height = function() return state.more and 60 or 0 end } }
          end)");
        replace("over = false", "more = false");
        if (!closes) {
            replace("close_on_click_outside = true", "close_on_click_outside = false");
        }
        start(config + R"(
            minnow.command("more", function() state.more = not state.more end))");
        toggle_window("first");
        expect_color(monitor(), 600, 400, green);
    }
    // Whether the window reaches down or up to this place.
    void expect_blue(int x, int y, bool expected) const {
        until([&] { return similar(desktop->screenshot(monitor()).at(x, y), blue) == expected; });
    }
    void open_growing() {
        click(150, 20);
        expect_log("panel ");
        expect_blue(1064, 335, true);
        // The first click in it already changes the size.
        click(1160, 385); // where the button is in both sizes
        expect_blue(1064, 305, true);
        desktop->tap(KEY_A);
        expect_log("panel=a ");
        ctl({"call", "more"});
        expect_blue(1064, 305, false);
        desktop->tap(KEY_B);
        expect_log("panel=ab ");
        ctl({"call", "more"});
        expect_blue(1064, 305, true);
        desktop->tap(KEY_C);
        expect_log("panel=abc ");
    }
    void type_into_other() const {
        in_other([&] {
            ctl({"call", "typed"}); // forgets what came before
            until([&] {
                desktop->tap(KEY_X);
                return ctl({"call", "typed"}).output.starts_with("x");
            });
        });
    }

    void try_growing() {
        for (const std::string keyboard : {"on_click", "always"}) {
            SCOPED_TRACE(keyboard);
            start_growing(keyboard);
            open_growing();
            click(600, 400);
            if (keyboard == "on_click" || on_sway()) {
                expect_log("no-panel ");
                type_into_other();
            } else {
                close_panel();
            }
            EXPECT_EQ(ctl({"call", "log"}).output, "");
            EXPECT_EQ(log(), "");
            toggle_window("first");
            stop();
        }
        // It stays open, but the click still gives the keyboard away.
        start_growing("on_click", false);
        open_growing();
        click(600, 400);
        type_into_other();
        // Neither does it keep it from a launcher.
        toggle_window("launcher");
        type_into_other();
        toggle_window("launcher");
        click(1160, 385); // where the button is in both sizes
        expect_blue(1064, 305, false);
        toggle_window("launcher");
        type_into_other();
        ctl({"call", "log"}); // the first letters may have come before that
        close_panel();
        EXPECT_EQ(log(), "");
    }

    std::filesystem::path other;
    pid_t program = -1;
};

class PanelMouseFocusTest : public PanelTest {
  protected:
    PanelMouseFocusTest() { focus_follows_mouse = true; }
};

TEST_P(PanelTest, APanelWithoutTheKeyboardStaysOpen) {
    try_panel("none");
}

TEST_P(PanelTest, APanelClosesWhenAnotherProgramGetsTheKeyboard) {
    try_panel("on_click");
}

TEST_P(PanelTest, OnlyAClickElsewhereClosesAPanelThatAlwaysHasTheKeyboard) {
    try_panel("always");
}

TEST_P(PanelMouseFocusTest, APanelWithoutTheKeyboardStaysOpen) {
    try_panel("none");
}

TEST_P(PanelMouseFocusTest, APanelClosesWhenAnotherProgramGetsTheKeyboard) {
    try_panel("on_click");
}

TEST_P(PanelMouseFocusTest, OnlyAClickElsewhereClosesAPanelThatAlwaysHasTheKeyboard) {
    try_panel("always");
}

// niri would give it the keyboard as soon as it appears, at least on the overlay layer.
TEST_P(PanelTest, APanelThatACommandOpensLeavesTheKeyboardAlone) {
    start_panel("on_click", "overlay");
    ctl({"call", "log"});
    toggle_window("first");
    expect_color(monitor(), 600, 400, green);
    type_into_other();
    ctl({"call", "panel"});
    expect_log("panel ");
    expect_color(monitor(), 1064, 380, blue);
    type_into_other();
    // A click still gives it the keyboard.
    use_panel();
    close_panel();
    EXPECT_EQ(log(), "");
}

TEST_P(PanelTest, APanelKeepsTheKeyboardWhenItsSizeChanges) {
    try_growing();
}

TEST_P(PanelMouseFocusTest, APanelKeepsTheKeyboardWhenItsSizeChanges) {
    try_growing();
}

TEST_P(PanelTest, AMenuKeepsTheKeyboardWhenItsSizeChanges) {
    start_growing("none");
    click(50, 20);
    expect_popup("menu");
    click(110, 110);
    expect_blue(5, 195, true);
    desktop->tap(KEY_A);
    expect_log("menu=a ");
    ctl({"call", "more"});
    expect_blue(5, 195, false);
    desktop->tap(KEY_B);
    expect_log("menu=ab ");
    desktop->tap(KEY_ESC);
    expect_log("no-menu ");
    EXPECT_EQ(log(), "");
}

INSTANTIATE_TEST_SUITE_P(Compositor, KeyboardTest, testing::Values("sway", "labwc", "niri"),
                         [](const auto &test) { return std::string(test.param); });

INSTANTIATE_TEST_SUITE_P(Compositor, PanelTest, testing::Values("sway", "labwc", "niri"),
                         [](const auto &test) { return std::string(test.param); });

INSTANTIATE_TEST_SUITE_P(Compositor, PanelMouseFocusTest, testing::Values("sway", "labwc", "niri"),
                         [](const auto &test) { return std::string(test.param); });

INSTANTIATE_TEST_SUITE_P(Compositor, ShellTest, testing::Values("sway", "labwc"),
                         [](const auto &test) { return std::string(test.param); });

} // namespace
} // namespace minnow::test
