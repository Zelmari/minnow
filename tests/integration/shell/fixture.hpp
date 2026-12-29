#pragma once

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
#include <source_location>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

// The real programs on real compositors: minnow and minnowctl.
namespace minnow::test {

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
            desktop = Desktop::start(GetParam(), monitors, nullptr, focus_follows_mouse, drawing);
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
            EXPECT_EQ(wait(), 0) << log();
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
        minnow = spawn({program}, log);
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
    Desktop::Drawing drawing = Desktop::Drawing::cpu;
    std::string program = MINNOW;
    std::unique_ptr<Desktop> outer, desktop; // the first only for niri
    std::filesystem::path folder;
    pid_t minnow = -1;
};

} // namespace minnow::test
