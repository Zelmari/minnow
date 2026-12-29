#include "base/process.hpp"
#include "ext-idle-notify-v1-server.h"
#include "support/compositor.hpp"

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/un.h>

namespace minnow::shell {
namespace {

using namespace std::chrono_literals;

// The program itself, with a compositor that it finds at a socket.
class RestartTest : public testing::Test {
  protected:
    RestartTest() {
        std::string name =
            (std::filesystem::temp_directory_path() / "minnow-restart-XXXXXX").string();
        if (!mkdtemp(name.data())) {
            throw std::runtime_error("no folder");
        }
        folder = name;
        std::ofstream(folder / "init.lua") << R"(
            require("minnow.ui").bar { id = "main", height = 30,
              content = function() return require("minnow.ui").row {} end }
            local monitors = require("minnow.monitors")
            require("minnow.idle").watch {
              after = 600,
              on_idle = function() monitors.asleep = true end,
              on_return = function() monitors.asleep = false end,
            }
        )";
        listen();
        start();
    }
    void start() {
        ended.reset();
        auto started = commands.start(
            {.arguments = {MINNOW, "--config", folder.string()},
             .environment = {{"WAYLAND_DISPLAY", socket_path()}, {"XDG_RUNTIME_DIR", folder}}},
            {.on_error_line = [this](std::string_view line) { log += std::string(line) + "\n"; },
             .on_exit = [this](const Exit &exit) { ended = exit; }});
        if (!started) {
            throw std::runtime_error(started.error().message);
        }
        minnow = std::move(*started);
    }
    ~RestartTest() override { std::filesystem::remove_all(folder); }

    std::string socket_path() const { return folder / "wayland"; }
    void listen() {
        listener.reset(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        socket_path().copy(address.sun_path, sizeof(address.sun_path) - 1);
        if (!listener ||
            bind(listener.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) !=
                0 ||
            ::listen(listener.get(), 5) != 0) {
            throw std::runtime_error("no socket");
        }
        watch = std::move(*loop->watch(listener.get(), EPOLLIN, [this](auto) {
            compositor->accept(Fd(accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC)));
            ++connections;
        }));
    }
    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            if (Loop::Clock::now() > deadline) {
                throw std::runtime_error("nothing happened\n" + log);
            }
            loop->turn(50ms);
        }
    }
    bool shows_bar() const {
        return compositor->window_count() == 1 && compositor->window()->mapped;
    }

    std::filesystem::path folder;
    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    std::unique_ptr<test::Compositor> compositor = std::make_unique<test::Compositor>(*loop);
    Fd listener;
    Loop::Watch watch;
    int connections = 0;
    std::string log;
    std::optional<Exit> ended;
    Commands commands{*loop};
    Process minnow;
};

TEST_F(RestartTest, ComesBackOnceAfterItWasThrownOut) {
    until([this] { return shows_bar(); });
    compositor->throw_out();
    until([this] { return connections == 2 && shows_bar(); });
    EXPECT_TRUE(log.contains("not allowed")) << log;
    EXPECT_FALSE(ended);
    // Again so soon means that it will not get better.
    compositor->throw_out();
    until([this] { return ended.has_value(); });
    EXPECT_EQ(ended->code, 1) << log;
    EXPECT_EQ(connections, 2);
}

// Its config waits for somebody to return, but nobody tells the next Minnow.
TEST_F(RestartTest, TurnsTheMonitorsOnAfterACrash) {
    const auto leave = [this] {
        until([this] { return !compositor->idles.empty() && shows_bar(); });
        ext_idle_notification_v1_send_idled(compositor->idles.front()->resource);
        until([this] { return compositor->asleep["TEST-1"]; });
    };
    leave();
    minnow.send_signal(SIGKILL);
    until([this] { return ended.has_value(); });
    EXPECT_TRUE(compositor->asleep["TEST-1"]);
    start();
    until([this] { return !compositor->asleep["TEST-1"]; });
    leave();
    compositor->throw_out();
    until([this] { return connections == 3 && !compositor->asleep["TEST-1"]; });
    // Others may turn them off, too.
    leave();
    minnow.send_signal(SIGTERM);
    until([this] { return ended.has_value(); });
    EXPECT_FALSE(compositor->asleep["TEST-1"]);
    const int requests = compositor->power_requests;
    start();
    until([this] { return connections == 4 && shows_bar(); });
    EXPECT_EQ(compositor->power_requests, requests);
}

TEST_F(RestartTest, EndsWithTheCompositor) {
    until([this] { return shows_bar(); });
    watch = {};
    listener.reset();
    compositor->die();
    until([this] { return ended.has_value(); });
    EXPECT_EQ(ended->code, 1) << log;
    EXPECT_FALSE(log.contains("Starting again")) << log;
}

TEST_F(RestartTest, EndsIfItIsAskedToInTheSameMoment) {
    until([this] { return shows_bar(); });
    compositor->throw_out();
    minnow.send_signal(SIGTERM);
    until([this] { return ended.has_value(); });
    EXPECT_EQ(ended->code, 0) << log;
    EXPECT_FALSE(log.contains("Starting again")) << log;
}

} // namespace
} // namespace minnow::shell
