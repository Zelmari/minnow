#include "service/app_scope.hpp"

#include "base/files.hpp"
#include "base/process.hpp"
#include "fake_bus.hpp"
#include "service/apps.hpp"
#include "service/process_module.hpp"

#include <csignal>
#include <optional>
#include <sys/stat.h>

namespace minnow {
namespace {

using namespace test;

TEST(AppScopeNameTest, IsOneThatSystemdAccepts) {
    EXPECT_EQ(AppScopes::unit_name("org.example.App_2", 12),
              "app-minnow-org.example.App_2-12.scope");
    EXPECT_EQ(AppScopes::unit_name("my-app", 12, 3), "app-minnow-my\\x2dapp-12_3.scope");
    EXPECT_EQ(AppScopes::unit_name("a b/\n\xff", 1), "app-minnow-a\\x20b\\x2f\\x0a\\xff-1.scope");
    EXPECT_EQ(AppScopes::unit_name("", 1), "app-minnow--1.scope");
    const auto plain = AppScopes::unit_name(std::string(1000, 'x'), 4'000'000);
    EXPECT_EQ(plain.size(), 255U);
    EXPECT_TRUE(plain.ends_with("x-4000000.scope")) << plain;
    const auto escaped = AppScopes::unit_name(std::string(1000, '-'), 4'000'000);
    EXPECT_LE(escaped.size(), 255U);
    EXPECT_TRUE(escaped.ends_with("\\x2d-4000000.scope")) << escaped;
}

class AppScopeTest : public BusTest {
  protected:
    // What a call wants from systemd.
    struct Wish {
        std::string method, unit, mode, slice, collect, description;
        std::vector<pid_t> processes;
        bool delegated = false;
    };

    AppScopeTest() {
        runtime = daemon.folder() + "/run";
        mkdir(runtime.c_str(), 0700);
        mkdir((runtime + "/systemd").c_str(), 0700);
        setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);
        setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address().c_str(), 1);
    }
    ~AppScopeTest() override {
        for (const auto process : started) {
            kill(-process, SIGKILL);
        }
    }

    void start_manager() {
        manager = std::make_unique<Peer>(*loop, daemon.address(),
                                         std::vector<std::string>{"org.freedesktop.systemd1"});
        manager->on_call = [this](const Message &call) {
            wishes.push_back(read(call));
            return answer(call);
        };
    }
    // What the real one does, but it moves nothing.
    bool do_it(const Message &call, const char *result = "done") {
        if (call.member() == "AttachProcessesToUnit" && !wishes.front().delegated) {
            manager->refuse(call, "org.freedesktop.DBus.Error.InvalidArgs",
                            "Process migration not available on non-delegated units.");
            return true;
        }
        if (call.member() == "AttachProcessesToUnit") {
            attached = wishes.back().processes;
        }
        auto reply = Bus::answer(call);
        if (call.member() == "StartTransientUnit") {
            reply.add("o", "/org/freedesktop/systemd1/job/7");
        }
        manager->send(reply);
        if (call.member() == "StartTransientUnit") {
            sd_bus_message *raw = nullptr;
            EXPECT_GE(sd_bus_message_new_signal(manager->bus(), &raw, "/org/freedesktop/systemd1",
                                                "org.freedesktop.systemd1.Manager", "JobRemoved"),
                      0);
            auto signal = Message::adopt(raw);
            signal.add("uoss", 7U, "/org/freedesktop/systemd1/job/7", wishes.back().unit.c_str(),
                       result);
            // Only to whoever has asked, as systemd does.
            EXPECT_GE(sd_bus_message_set_destination(raw, std::string(call.sender()).c_str()), 0);
            manager->send(signal);
        }
        return true;
    }
    static Wish read(const Message &call) {
        Wish wish;
        wish.method = call.member();
        auto reader = call.read();
        reader.read(wish.unit);
        reader.read(wish.mode);
        const auto read_processes = [&](Reader &from) {
            from.array([&](Reader &list) {
                pid_t process = 0;
                list.read(process);
                wish.processes.push_back(process);
            });
        };
        if (wish.method != "StartTransientUnit") {
            read_processes(reader);
            return wish;
        }
        reader.array([&](Reader &list) {
            list.inside([&](Reader &property) {
                std::string name;
                property.read(name);
                property.inside([&](Reader &value) {
                    if (name == "PIDs") {
                        read_processes(value);
                    } else if (name == "DelegateControllers") {
                        std::vector<std::string> controllers;
                        wish.delegated = value.read(controllers) && controllers.empty();
                    } else {
                        value.read(name == "Slice"         ? wish.slice
                                   : name == "CollectMode" ? wish.collect
                                                           : wish.description);
                    }
                });
            });
        });
        return wish;
    }

    pid_t launch(const std::string &line) {
        const auto process = commands.launch(Command::shell(line));
        EXPECT_TRUE(process);
        started.push_back(*process);
        return *process;
    }
    // A number that a program has written.
    pid_t number_in(const std::string &name) {
        std::string text;
        until([&] {
            text = read_file(runtime + "/" + name).value_or("");
            return text.ends_with('\n');
        });
        return std::stoi(text);
    }

    std::string runtime;
    Commands commands{*loop};
    std::vector<pid_t> started;
    std::unique_ptr<Peer> manager;
    std::vector<Wish> wishes;
    std::vector<pid_t> attached; // by the last call that worked
    std::function<bool(const Message &)> answer = [this](const Message &call) {
        return do_it(call);
    };
};

TEST_F(AppScopeTest, MovesAProgramAndWhatItHasStarted) {
    start_manager();
    AppScopes scopes(*loop);
    // The second one has left the first and has a session of its own.
    const auto program =
        launch("sleep 1000 & echo $! > " + runtime + "/child; (setsid sh -c 'echo $$ > " + runtime +
               "/other; exec sleep 1000') & wait");
    const auto child = number_in("child"), other = number_in("other");
    started.push_back(other);
    scopes.add(program, "org.example.App");
    // The stand-in moves nothing, so it is asked until Minnow gives up.
    until([&] { return wishes.size() == 3; });
    settle();
    ASSERT_EQ(wishes.size(), 3U);
    EXPECT_EQ(wishes[0].method, "StartTransientUnit");
    EXPECT_EQ(wishes[0].unit, AppScopes::unit_name("org.example.App", program));
    EXPECT_EQ(wishes[0].mode, "fail");
    EXPECT_EQ(wishes[0].slice, "app.slice");
    EXPECT_EQ(wishes[0].collect, "inactive-or-failed");
    EXPECT_EQ(wishes[0].description, "org.example.App");
    EXPECT_EQ(wishes[0].processes, std::vector<pid_t>{program});
    for (const auto &wish : {wishes[1], wishes[2]}) {
        EXPECT_EQ(wish.method, "AttachProcessesToUnit");
        EXPECT_EQ(wish.unit, wishes[0].unit);
        for (const auto process : {program, child, other}) {
            EXPECT_TRUE(std::ranges::contains(wish.processes, process));
        }
        EXPECT_FALSE(std::ranges::contains(wish.processes, getpid()));
    }
    EXPECT_EQ(attached, wishes[2].processes);
}

TEST_F(AppScopeTest, LeavesOtherProgramsOfMinnowAlone) {
    auto own = commands.start(Command::shell("exec sleep 1000"), {});
    ASSERT_TRUE(own);
    const auto program = launch("exec sleep 1000");
    EXPECT_EQ(launched_processes(program), std::vector<pid_t>{program});
    kill(program, SIGKILL);
    until([&] { return launched_processes(program).empty(); });
}

TEST_F(AppScopeTest, FollowsAProgramThatHasEnded) {
    start_manager();
    bool refused = false;
    answer = [&](const Message &call) {
        if (!std::exchange(refused, true)) {
            manager->refuse(call, "org.freedesktop.systemd1.NoSuchProcess");
            return true;
        }
        return do_it(call);
    };
    const auto program = launch("sleep 1000 & echo $! > " + runtime + "/child");
    const auto child = number_in("child");
    until([&] { return !std::ranges::contains(launched_processes(program), program); });
    AppScopes scopes(*loop);
    scopes.add(program, "app");
    until([&] { return wishes.size() == 3; });
    ASSERT_EQ(wishes.size(), 3U);
    EXPECT_EQ(wishes[1].method, "StartTransientUnit");
    EXPECT_EQ(wishes[1].unit, AppScopes::unit_name("app", program, 2));
    EXPECT_EQ(wishes[1].processes, std::vector<pid_t>{child});
    EXPECT_EQ(wishes[2].processes, std::vector<pid_t>{child});
}

// It ended after systemd had said yes, so its scope never began.
TEST_F(AppScopeTest, FollowsAProgramThatEndsBeforeItsScope) {
    start_manager();
    answer = [&](const Message &call) {
        return do_it(call, wishes.size() == 1 ? "failed" : "done");
    };
    const auto program = launch("sleep 1000 & echo $! > " + runtime + "/child");
    const auto child = number_in("child");
    until([&] { return !std::ranges::contains(launched_processes(program), program); });
    AppScopes scopes(*loop);
    scopes.add(program, "app");
    until([&] { return wishes.size() == 3; });
    EXPECT_EQ(wishes[1].method, "StartTransientUnit");
    EXPECT_EQ(wishes[1].unit, AppScopes::unit_name("app", program, 2));
    EXPECT_EQ(wishes[1].processes, std::vector<pid_t>{child});
    EXPECT_EQ(wishes[2].method, "AttachProcessesToUnit");
    EXPECT_EQ(wishes[2].unit, wishes[1].unit);
}

// It was alone in its scope, and systemd removes empty ones.
TEST_F(AppScopeTest, FollowsAProgramThatEndsInItsScope) {
    start_manager();
    answer = [&](const Message &call) {
        if (call.member() == "AttachProcessesToUnit") {
            manager->refuse(call, "org.freedesktop.systemd1.NoSuchUnit");
            return true;
        }
        return do_it(call);
    };
    const auto program = launch("sleep 1000 & echo $! > " + runtime + "/child");
    const auto child = number_in("child");
    until([&] { return !std::ranges::contains(launched_processes(program), program); });
    AppScopes scopes(*loop);
    scopes.add(program, "app");
    until([&] { return wishes.size() == 3; });
    EXPECT_EQ(wishes[1].method, "AttachProcessesToUnit");
    EXPECT_EQ(wishes[2].method, "StartTransientUnit");
    EXPECT_NE(wishes[2].unit, wishes[0].unit);
    EXPECT_EQ(wishes[2].processes, std::vector<pid_t>{child});
}

TEST_F(AppScopeTest, GivesUpIfSystemdRefuses) {
    start_manager();
    answer = [&](const Message &call) {
        manager->refuse(call, "org.freedesktop.systemd1.UnitExists");
        return true;
    };
    AppScopes scopes(*loop);
    scopes.add(launch("exec sleep 1000"), "app");
    until([&] { return wishes.size() == 3; });
    settle();
    EXPECT_EQ(wishes.size(), 3U);
}

TEST_F(AppScopeTest, NeedsNoSystemd) {
    // Nobody has the name.
    AppScopes scopes(*loop);
    scopes.add(launch("exec sleep 1000"), "app");
    settle();
    // No bus at all.
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/does/not/exist", 1);
    AppScopes others(*loop);
    others.add(launch("exec sleep 1000"), "app");
    settle();
}

TEST_F(AppScopeTest, AsksNobodyWithoutTheFolderOfSystemd) {
    start_manager();
    rmdir((runtime + "/systemd").c_str());
    AppScopes scopes(*loop);
    scopes.add(launch("exec sleep 1000"), "app");
    settle();
    EXPECT_TRUE(wishes.empty());
}

TEST_F(AppScopeTest, DoesNotWaitForSystemd) {
    start_manager();
    answer = [](const Message &) { return true; }; // and never says anything
    auto scopes = std::make_unique<AppScopes>(*loop);
    scopes->add(launch("exec sleep 1000"), "app");
    EXPECT_TRUE(wishes.empty()) << "it has not even run";
    until([&] { return wishes.size() == 1; });
    const auto before = Loop::Clock::now();
    scopes.reset();
    EXPECT_GE(Loop::Clock::now() - before, 400ms) << "it may still answer";
    EXPECT_LT(Loop::Clock::now() - before, 10s);
}

// For a config that starts an app and quits.
TEST_F(AppScopeTest, FinishesWhenMinnowEnds) {
    start_manager();
    const auto child = fork();
    if (child == 0) {
        auto its_loop = std::move(*Loop::create());
        {
            Commands its_commands(*its_loop);
            AppScopes scopes(*its_loop);
            scopes.add(*its_commands.launch(Command::shell("exec sleep 5")), "app");
        }
        _exit(0);
    }
    until([&] { return wishes.size() == 3; });
    ASSERT_EQ(wishes.size(), 3U);
    int status = -1;
    waitpid(child, &status, 0);
    EXPECT_EQ(status, 0);
    started.push_back(wishes[0].processes.at(0));
}

TEST_F(AppScopeTest, HasAppsAndProgramsOfConfigs) {
    start_manager();
    mkdir((runtime + "/apps").c_str(), 0700);
    std::ofstream(runtime + "/apps/my-app.desktop")
        << "[Desktop Entry]\nType=Application\nName=App\nExec=sleep 1000\n";
    Apps apps(*loop, commands,
              {.folders = {runtime + "/apps"},
               .history = runtime + "/history",
               .languages = {},
               .desktops = {},
               .terminal = {}});
    ASSERT_TRUE(apps.launch("my-app"));
    until([&] { return wishes.size() == 3; });
    ASSERT_EQ(wishes.size(), 3U);
    started.push_back(wishes[0].processes.at(0));
    EXPECT_EQ(wishes[0].unit, AppScopes::unit_name("my-app", started.back()));

    wishes.clear();
    const auto module = make_process_module(*loop, {});
    ASSERT_TRUE(module->launch({.command = std::vector<std::string>{"/usr/bin/sleep", "1000"}}));
    until([&] { return wishes.size() == 3; });
    ASSERT_EQ(wishes.size(), 3U);
    started.push_back(wishes[0].processes.at(0));
    EXPECT_EQ(wishes[0].unit, AppScopes::unit_name("sleep", started.back()));

    // Those that belong to Minnow end with it.
    wishes.clear();
    ASSERT_TRUE(module->run({.command = std::vector<std::string>{"sleep", "1000"}}));
    settle();
    EXPECT_TRUE(wishes.empty());
}

} // namespace
} // namespace minnow
