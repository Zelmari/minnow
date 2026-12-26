#include "support/desktop.hpp"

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
#include <spawn.h>
#include <stdexcept>
#include <string>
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
        desktop = Desktop::start(GetParam(), 2);
        if (!desktop) {
            GTEST_SKIP() << GetParam() << " is not installed";
        }
        folder = desktop->folder() / "minnow-test";
        std::filesystem::create_directories(folder / "config" / "minnow");
        std::filesystem::create_directories(folder / "run");
        std::filesystem::permissions(folder / "run", std::filesystem::perms::owner_all);
        setenv("WAYLAND_DISPLAY", desktop->socket(), 1);
        setenv("XDG_RUNTIME_DIR", (folder / "run").c_str(), 1);
        setenv("XDG_CONFIG_HOME", (folder / "config").c_str(), 1);
    }
    void TearDown() override {
        if (minnow > 0) {
            kill(minnow, SIGTERM);
            EXPECT_EQ(wait(), 0);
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

    static void until(const std::function<bool()> &condition) {
        const auto deadline = Clock::now() + 20s;
        while (!condition()) {
            if (Clock::now() > deadline) {
                throw std::runtime_error("nothing happened");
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

    std::unique_ptr<Desktop> desktop;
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

TEST_P(ShellTest, NoticesTheEndOfTheCompositor) {
    start(bar("#ff0000"));
    desktop->signal(SIGKILL);
    EXPECT_EQ(wait(), 1);
    EXPECT_FALSE(log().empty());
}

INSTANTIATE_TEST_SUITE_P(Compositor, ShellTest, testing::Values("sway", "labwc"),
                         [](const auto &test) { return std::string(test.param); });

} // namespace
} // namespace minnow::test
