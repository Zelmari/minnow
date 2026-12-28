#include "base/errand.hpp"

#include "../support/loop_fixture.hpp"
#include "base/files.hpp"
#include "base/pack.hpp"
#include "support/drives.hpp"
#include "support/mounting.hpp"
#include "support/slow_folder.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace minnow {
namespace {

using namespace std::chrono_literals;

class ErrandTest : public testing::LoopFixture {
  protected:
    ErrandTest() { drive_patience = 20s; }
    ~ErrandTest() override { drive_patience = 100ms; }

    // Collects what arrives, and a dot for the end.
    Errand::Answer collect() {
        return [this](const std::vector<std::string> &messages) {
            for (const auto &message : messages) {
                got += message;
            }
            got += ".";
        };
    }
    std::string got;
};

TEST_F(ErrandTest, KnowsWhatIsNear) {
    const auto file = put("a", "1");
    symlink("a", path("link").c_str());
    symlink("nowhere", path("broken").c_str());
    EXPECT_EQ(reach(file), Reach::ready);
    EXPECT_EQ(reach(folder), Reach::ready);
    EXPECT_EQ(reach(path("link")), Reach::ready);
    EXPECT_EQ(reach("/proc/uptime"), Reach::ready);
    EXPECT_EQ(reach("/proc/self/stat"), Reach::ready);
    EXPECT_EQ(reach("/proc/net/dev"), Reach::ready);
    EXPECT_EQ(reach("/proc/nothing"), Reach::nothing);
    EXPECT_EQ(reach("/proc/self", false), Reach::ready);
    EXPECT_EQ(reach("/proc/nothing", false), Reach::nothing);
    // The kernel remembers that they are missing once somebody has looked.
    static_cast<void>(access(path("b").c_str(), F_OK));
    static_cast<void>(access(path("broken").c_str(), F_OK));
    EXPECT_EQ(reach(path("b")), Reach::nothing);
    EXPECT_EQ(reach(path("broken"), false), Reach::ready);
    EXPECT_EQ(reach(file + "/c"), Reach::nothing);
    // The kernel does not follow this without some work.
    EXPECT_EQ(reach("/proc/self/root" + file), Reach::away);
}

// When a link was read is noted once per tick of the kernel's clock, and then the kernel
// follows it only after waiting. That can happen at any point.
TEST_F(ErrandTest, FindsTheFileBehindANewLink) {
    const auto file = put("a", "");
    for (int i = 0; i < 20000; ++i) {
        std::filesystem::remove(path("link"));
        std::filesystem::create_symlink("a", path("link"));
        const auto found = destination(folder + "/./link");
        ASSERT_EQ(found.path, file) << i;
        ASSERT_TRUE(found.certain) << i;
    }
}

// While another program mounts something, the kernel follows no path for a moment.
// Then the name of the link must not count as the file.
TEST_F(ErrandTest, FindsTheFileBehindANewLinkWhileOthersMountSomething) {
    const auto file = put("a", "");
    std::filesystem::create_directory(path("mounted"));
    const testing::Mounting mounting(path("mounted"));
    const auto end = Loop::Clock::now() + 20s;
    int disturbed = 0;
    for (int i = 0; (i < 20000 || disturbed < 2000) && Loop::Clock::now() < end; ++i) {
        std::filesystem::remove(path("link"));
        std::filesystem::create_symlink("a", path("link"));
        disturbed += testing::Mounting::disturbs(file.c_str()) ? 1 : 0;
        const auto found = destination(folder + "/./link");
        ASSERT_EQ(found.path, file) << i;
        ASSERT_TRUE(found.certain) << i;
    }
    if (disturbed == 0 && !mounting.running()) {
        GTEST_SKIP() << "This needs user namespaces";
    }
}

// Or Minnow takes a dead drive for a folder of this computer, and waits for it.
TEST_F(ErrandTest, KnowsDrivesWhileOthersMountSomething) {
    std::filesystem::create_directory(path("mounted"));
    testing::with_drives(folder, [&](testing::Drives &drives) {
        const testing::Mounting mounting(path("mounted"));
        const auto dead = destination(drives.dead);
        ASSERT_EQ(dead.path, drives.dead);
        ASSERT_FALSE(dead.drive.empty());
        const auto end = Loop::Clock::now() + 20s;
        for (int disturbed = 0; disturbed < 2000 && Loop::Clock::now() < end;) {
            disturbed += testing::Mounting::disturbs(drives.dead.c_str()) ? 1 : 0;
            const auto found = destination(drives.dead);
            ASSERT_EQ(found.drive, dead.drive) << disturbed;
            ASSERT_TRUE(found.certain) << disturbed;
        }
    });
}

// Between two looks at the same folder, a dead drive can be mounted there.
TEST_F(ErrandTest, NeverAsksADriveThatIsMountedMeanwhile) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        const auto memory = path("memory");
        const auto place = memory + "/place";
        std::filesystem::create_directory(memory);
        ASSERT_EQ(mount("none", memory.c_str(), "tmpfs", 0, nullptr), 0);
        std::filesystem::create_directory(place);
        std::atomic<bool> stop = false;
        std::atomic<int> mounted = 0;
        std::thread other([&] {
            while (!stop &&
                   mount(drives.dead.c_str(), place.c_str(), nullptr, MS_BIND, nullptr) == 0) {
                umount2(place.c_str(), MNT_DETACH);
                ++mounted;
            }
        });
        // If it does ask, it waits until it is stopped.
        const auto end = Loop::Clock::now() + 20s;
        for (int i = 0; (i < 5000 || mounted < 5000) && Loop::Clock::now() < end; ++i) {
            for (const auto &file : {place, place + "/nothing"}) {
                static_cast<void>(destination(file));
                static_cast<void>(reach(file));
            }
        }
        stop = true;
        other.join();
        EXPECT_GT(mounted, 0);
    });
}

TEST_F(ErrandTest, BringsAnswers) {
    const auto big = std::string(1000000, 'x');
    Errand errand(*loop, {.path = folder,
                          .work =
                              [&](const auto &send) {
                                  send("one ");
                                  send("");
                                  send(big);
                              },
                          .answer = collect()});
    EXPECT_TRUE(errand.running());
    EXPECT_EQ(got, "") << "never while it starts";
    ASSERT_TRUE(until([&] { return !errand.running(); }));
    EXPECT_EQ(got, "one " + big + ".");

    got.clear();
    Errand waited(
        *loop,
        {.path = folder, .work = [](const auto &send) { send("two"); }, .answer = collect()});
    waited.wait();
    EXPECT_EQ(got, "two.");
    EXPECT_EQ(Errand::ask(folder, [&] { return big; }), big);
    EXPECT_EQ(waitpid(-1, nullptr, WNOHANG), -1) << "no process is left";
}

TEST_F(ErrandTest, SaysWhenAProcessDies) {
    for (const auto &work : std::initializer_list<Errand::Work>{
             [](const auto &) { std::raise(SIGKILL); }, [](const auto &) { throw 1; }}) {
        got.clear();
        const Errand errand(*loop, {.path = folder, .work = work, .answer = collect()});
        ASSERT_TRUE(until([&] { return !got.empty(); }));
        EXPECT_EQ(got, ".");
    }
    EXPECT_FALSE(Errand::ask(folder, []() -> std::string { throw 1; }));
}

TEST_F(ErrandTest, StopsWhenNobodyCares) {
    {
        const Errand errand(
            *loop, {.path = folder, .work = [](const auto &) { pause(); }, .answer = collect()});
        loop->turn(10ms);
    }
    // The next one cleans up.
    ASSERT_TRUE(until([&] {
        static_cast<void>(Errand::ask(folder, [] { return ""; }));
        return waitpid(-1, nullptr, WNOHANG) == -1;
    }));
    EXPECT_EQ(got, "");
}

TEST_F(ErrandTest, TheAnswerMayDestroyIt) {
    std::optional<Errand> errand;
    const auto destroy = [&](const auto &) { errand.reset(); };
    errand.emplace(*loop, Errand::Options{.path = folder,
                                          .work = [](const auto &send) { send("x"); },
                                          .answer = destroy});
    ASSERT_TRUE(until([&] { return !errand; }));
    errand.emplace(*loop, Errand::Options{.path = folder,
                                          .work = [](const auto &send) { send("x"); },
                                          .answer = destroy});
    errand->wait();
    EXPECT_FALSE(errand);
}

TEST_F(ErrandTest, ManyWaitForTheirTurn) {
    std::vector<Errand> errands;
    for (int i = 0; i < 12; ++i) {
        errands.emplace_back(
            *loop, Errand::Options{.path = folder, .work = [](const auto &) { pause(); }});
    }
    errands.emplace_back(*loop, Errand::Options{.path = folder,
                                                .work = [](const auto &send) { send("x"); },
                                                .answer = collect()});
    run_for(100ms);
    EXPECT_EQ(got, "");
    errands.erase(errands.begin(), errands.begin() + 5);
    ASSERT_TRUE(until([&] { return got == "x."; }));
}

TEST_F(ErrandTest, ADeadDriveTakesNoTurnsFromOthers) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        std::vector<Errand> errands;
        const auto look = [&](const std::string &name) {
            return Errand(*loop, {.path = name,
                                  .work = [name](const auto &send) { send(text_of(name) + "x"); },
                                  .answer = collect()});
        };
        for (int i = 0; i < 20; ++i) {
            errands.push_back(look(drives.dead + "/" + std::to_string(i)));
            symlink((drives.dead + "/a").c_str(), path(std::to_string(i)).c_str());
            errands.push_back(look(path(std::to_string(i))));
        }
        const auto good = look(drives.live + "/a");
        ASSERT_TRUE(until([&] { return got == "x."; }));
    });
}

TEST_F(ErrandTest, TakesTheTurnsOfThoseThatEndLate) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        std::filesystem::create_directory(path("real"));
        put("real/a", "fine");
        std::optional<testing::SlowFolder> drive(std::in_place, drives.connection.get(),
                                                 path("real"));
        drive->hang();
        const auto look = [&](const std::string &name) {
            return Errand(
                *loop, {.path = drives.dead + "/" + name,
                        .work = [&drives](const auto &send) { send(text_of(drives.dead + "/a")); },
                        .answer = collect()});
        };
        std::vector<Errand> errands;
        for (int i = 0; i < 8; ++i) {
            errands.push_back(look(std::to_string(i)));
        }
        ASSERT_TRUE(until([&] { return drive->waiting() >= 1; }));
        run_for(100ms);
        // Nobody looks after them any more, but they cannot end.
        errands.clear();
        const auto last = look("a");
        run_for(100ms);
        EXPECT_EQ(got, "");
        drive->go_on();
        ASSERT_TRUE(until([&] { return got == "fine."; }));
        drive.reset();
    });
}

TEST_F(ErrandTest, WaitsForADeadDriveOnlyOnce) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        symlink((drives.dead + "/a").c_str(), path("link").c_str());
        EXPECT_EQ(reach(drives.dead), Reach::away);
        EXPECT_EQ(reach(drives.dead + "/a/b"), Reach::away);
        EXPECT_EQ(reach(path("link")), Reach::away);
        EXPECT_EQ(reach(path("link"), false), Reach::ready);
        EXPECT_EQ(reach(drives.live), Reach::away);
        const auto look = [&](const std::string &path) {
            return Errand::ask(path, [&] { return access(path.c_str(), F_OK) == 0 ? "y" : "n"; });
        };
        drive_patience = 200ms;
        const auto start = Loop::Clock::now();
        const auto first = look(drives.dead + "/a");
        EXPECT_GE(Loop::Clock::now() - start, 200ms);
        ASSERT_FALSE(first);
        EXPECT_EQ(first.error().code, ETIMEDOUT);

        // Would take forever if it waited again.
        drive_patience = 1h;
        EXPECT_FALSE(look(drives.dead + "/other/file"));
        Errand errand(*loop, {.path = drives.dead + "/third",
                              .work = [&](const auto &) { access(drives.dead.c_str(), F_OK); },
                              .answer = collect()});
        errand.wait();
        EXPECT_TRUE(errand.running());
        EXPECT_EQ(look(drives.live), "y") << "other drives are not affected";
        EXPECT_EQ(look("/proc/self/root" + folder), "y");

        drive_patience = 200ms;
        EXPECT_FALSE(look(path("link")));
        drive_patience = 1h;
        EXPECT_FALSE(look(path("link")));

        // It ends as soon as the drive says something.
        drives.connection.reset();
        ASSERT_TRUE(until([&] { return !errand.running(); }));
        ASSERT_TRUE(until([&] { return look(drives.dead + "/a") == "n"; }));
    });
}

TEST_F(ErrandTest, LinksToOneDeadDriveDoNotAddUp) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        const auto link = [&](const std::string &name, const std::string &target) {
            symlink(target.c_str(), path(name).c_str());
            return path(name);
        };
        const auto look = [&](const std::string &path) {
            return Errand::ask(path, [&] { return access(path.c_str(), F_OK) == 0 ? "y" : "n"; });
        };
        drive_patience = 200ms;
        // Would take forever if it counted as a disk of this computer.
        disk_patience = 1h;
        EXPECT_FALSE(look(link("first", drives.dead + "/a")));
        // And forever if it waited again.
        drive_patience = 1h;
        EXPECT_FALSE(look(link("second", drives.dead + "/b")));
        link("folder", "dead");
        EXPECT_FALSE(look(link("third", "folder/c")));
        EXPECT_FALSE(look(path("folder/d/e")));
        // The kernel learns only during the work where this one leads.
        EXPECT_FALSE(Errand::ask(path("late"), [&] {
            link("late", drives.dead + "/f");
            return access(path("late").c_str(), F_OK) == 0 ? "y" : "n";
        }));
        disk_patience = 1s;
        EXPECT_EQ(look(link("good", drives.live)), "y");
    });
}

TEST_F(ErrandTest, LooksHereIfNothingIsAway) {
    put("near", "1");
    const auto here = getpid();
    const auto work = [&]() -> Found {
        if (!reachable("/proc/self/root" + folder)) {
            return std::unexpected(Away{"/proc/self/root" + folder});
        }
        return getpid() == here ? "here" : "in an errand";
    };
    const auto simple = [&]() -> Found { return getpid() == here ? "here" : "in an errand"; };
    EXPECT_EQ(Errand::find_out(path("near"), simple), "here");
    EXPECT_EQ(Errand::find_out("/proc/self/root" + folder, simple), "in an errand");
    EXPECT_EQ(Errand::find_out(path("near"), work), "in an errand") << "it saw that on the way";

    const auto answer = [&](const std::string &found) { got += found + '.'; };
    Inquiry near(*loop, path("near"), simple, answer);
    EXPECT_TRUE(near.look());
    EXPECT_EQ(got, "here.");
    Inquiry far(*loop, path("near"), work, answer);
    EXPECT_FALSE(far.look());
    EXPECT_EQ(got, "here.in an errand.");
}

TEST_F(ErrandTest, HasMorePatienceWithDisksOfThisComputer) {
    drive_patience = 0ms;
    disk_patience = 20s;
    EXPECT_EQ(Errand::ask("/proc/self/root" + folder,
                          [] {
                              std::this_thread::sleep_for(50ms);
                              return "x";
                          }),
              "x");
    testing::with_drives(folder, [&](testing::Drives &drives) {
        disk_patience = 1h;
        EXPECT_FALSE(Errand::ask(drives.dead + "/a", [&] { return text_of(drives.dead + "/a"); }));
    });
    // Whoever can do something else without an answer has to know which it is.
    disk_patience = 1ms;
    const auto asleep = Errand::ask(path("missing"), [] {
        std::this_thread::sleep_for(500ms);
        return "";
    });
    disk_patience = 1s;
    ASSERT_FALSE(asleep);
    EXPECT_EQ(asleep.error().code, EAGAIN);
}

TEST_F(ErrandTest, AsksEachDriveOnlyOnceInsideAnErrand) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        errand_patience = 200ms;
        const auto look = [&](const std::string &path) {
            const auto here = getpid();
            const auto found = Errand::ask(path, [&] {
                access(path.c_str(), F_OK);
                return getpid() == here ? "h" : "o";
            });
            return found.value_or("-");
        };
        const auto start = Loop::Clock::now();
        const auto found = Errand::ask(path("missing"), [&] {
            std::string all;
            for (const auto &name : {path("near"), drives.live, drives.live + "/a", drives.dead,
                                     drives.dead + "/a", path("near")}) {
                all += look(name);
            }
            return all;
        });
        EXPECT_EQ(found, "hoh--h");
        EXPECT_GE(Loop::Clock::now() - start, 200ms);
    });
}

// Such as looking for the programs of all apps, with a dead drive in PATH, whenever a
// launcher opens.
TEST_F(ErrandTest, AsksADeadDriveInsideErrandsOnlyAFewTimes) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        std::filesystem::create_directory(path("real"));
        const auto usual = std::exchange(errand_patience, 50ms);
        {
            testing::SlowFolder drive(drives.connection.get(), path("real"));
            drive.hang();
            std::filesystem::create_directory(path("asked"));
            // The processes that are still there.
            const auto stuck = [&] {
                const std::filesystem::directory_iterator asked(path("asked"));
                return std::ranges::count_if(asked, [](const auto &entry) {
                    return kill(std::stoi(entry.path().filename()), 0) == 0;
                });
            };
            const auto look = [&](std::string_view name, std::string &said) {
                return Errand(*loop, {.path = folder,
                                      .work =
                                          [this, file = drives.dead + '/' + std::string(name)](
                                              const Errand::Send &send) {
                                              const auto found = Errand::ask(file, [&] {
                                                  static_cast<void>(
                                                      put("asked/" + std::to_string(getpid()), ""));
                                                  static_cast<void>(access(file.c_str(), F_OK));
                                                  return "found";
                                              });
                                              send(found ? *found : "no answer");
                                          },
                                      .answer =
                                          [&said](const std::vector<std::string> &messages) {
                                              said = messages.empty() ? "none" : messages[0];
                                          }});
            };
            // The launcher closes before there is an answer.
            for (std::size_t i = 0; i < 20; ++i) {
                std::string said;
                const auto errand = look("early" + std::to_string(i), said);
                const auto before = stuck();
                const auto end = Loop::Clock::now() + 40ms;
                while (stuck() == before && Loop::Clock::now() < end) {
                    loop->turn(1ms);
                }
            }
            EXPECT_GT(stuck(), 0);
            EXPECT_LE(stuck(), 8);
            // It stays open.
            for (std::size_t i = 0; i < 20; ++i) {
                std::string said;
                const auto errand = look("late" + std::to_string(i), said);
                ASSERT_TRUE(until([&] { return !said.empty(); }));
                EXPECT_EQ(said, "no answer");
            }
            EXPECT_LE(stuck(), 9);
            drive.go_on();
            // Nothing is remembered about it once they have ended.
            std::string said;
            ASSERT_TRUE(until([&] {
                said.clear();
                const auto errand = look("again", said);
                return until([&] { return !said.empty(); }) && said == "found";
            }));
        }
        errand_patience = usual;
        drives.connection.reset();
    });
}

TEST_F(ErrandTest, AsksInsideAnErrandOnceOthersHaveEnded) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        const auto usual = std::exchange(errand_patience, 10s);
        std::vector<Errand> others;
        for (int i = 0; i < 8; ++i) {
            others.emplace_back(
                *loop,
                Errand::Options{.path = drives.live + "/a", .work = [&](const Errand::Send &) {
                                    while (access(path("go").c_str(), F_OK) != 0) {
                                        std::this_thread::sleep_for(1ms);
                                    }
                                }});
        }
        const Errand errand(*loop, {.path = folder,
                                    .work =
                                        [&](const Errand::Send &send) {
                                            const auto found = Errand::ask(drives.live + "/b",
                                                                           [] { return "found"; });
                                            send(found ? *found : "no answer");
                                        },
                                    .answer = collect()});
        run_for(50ms);
        EXPECT_EQ(got, "") << "there is no room";
        put("go", "");
        ASSERT_TRUE(until([&] { return !got.empty(); }));
        EXPECT_EQ(got, "found.");
        errand_patience = usual;
    });
}

TEST_F(ErrandTest, LooksAgainAfterASlowAnswer) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        const auto file = drives.live + "/a";
        std::ofstream(file) << "1";
        const auto exists = [](const std::string &name) { return access(name.c_str(), F_OK) == 0; };
        const auto text = [&] {
            auto found = text_of(file);
            put("seen", "");
            while (!exists(path("go"))) {
                std::this_thread::sleep_for(1ms);
            }
            return found;
        };
        drive_patience = 0ms;
        std::unique_ptr<Inquiry> inquiry = std::make_unique<Inquiry>(
            *loop, file, text, [&](const std::string &found) { got += found + '.'; });
        inquiry->look();
        ASSERT_TRUE(until([&] { return exists(path("seen")); }));
        std::ofstream(file) << "2";
        inquiry->look();
        inquiry->look();
        put("go", "");
        ASSERT_TRUE(until([&] { return !inquiry->waiting(); }));
        EXPECT_EQ(got, "1.2.");

        // Nobody waits for a dead drive, and the answer may destroy it.
        got.clear();
        inquiry = std::make_unique<Inquiry>(
            *loop, drives.dead + "/a", [&] { return text_of(drives.dead + "/a"); },
            [&](const std::string &found) {
                got = found + '.';
                inquiry.reset();
            });
        EXPECT_FALSE(inquiry->look());
        run_for(100ms);
        EXPECT_TRUE(inquiry->waiting());
        EXPECT_EQ(got, "");
        drives.connection.reset();
        ASSERT_TRUE(until([&] { return !inquiry; }));
        EXPECT_EQ(got, ".");
    });
}

// Pretends to be a service, with a program that writes down what systemd is told.
class ServiceTest : public ErrandTest {
  protected:
    ServiceTest() {
        const auto program = put("busctl", "#!/bin/sh\necho \"$*\" >> " + path("calls") + "\n");
        chmod(program.c_str(), 0700);
        setenv("PATH", (folder + ":" + usual).c_str(), 1);
        setenv("SYSTEMD_EXEC_PID", std::to_string(getpid()).c_str(), 1);
    }
    ~ServiceTest() override {
        setenv("PATH", usual.c_str(), 1);
        unsetenv("SYSTEMD_EXEC_PID");
    }
    std::string calls() const { return text_of(path("calls")); }

    const std::string usual = std::getenv("PATH");
};

TEST_F(ServiceTest, LeavesNobodyBehind) {
    Errand::leave_service(20s); // for those that other tests have left
    static_cast<void>(put("calls", ""));
    const auto wait = [&](const Errand::Send &send) {
        send(std::to_string(getpid()));
        while (access(path("go").c_str(), F_OK) != 0) {
            std::this_thread::sleep_for(1ms);
        }
    };
    Errand one(*loop, {.path = folder, .work = wait, .answer = collect(), .must_finish = true});
    Errand two(*loop, {.path = folder, .work = wait, .answer = collect()});
    setenv("SYSTEMD_EXEC_PID", "1", 1);
    Errand::leave_service(20s);
    EXPECT_EQ(calls(), "") << "this is not the service, but something in it";
    setenv("SYSTEMD_EXEC_PID", std::to_string(getpid()).c_str(), 1);
    Errand::leave_service(20s);
    // Once is enough.
    Errand::leave_service(20s);
    const auto said = calls();
    EXPECT_FALSE(said.contains(" " + std::to_string(getpid()) + " ")) << said;
    put("go", "");
    ASSERT_TRUE(until([&] { return !one.running() && !two.running(); }));
    std::string pid;
    for (const char c : got) {
        if (c != '.') {
            pid += c;
            continue;
        }
        const auto name = " minnow-drive-" + pid + ".scope ";
        EXPECT_TRUE(said.contains(name)) << said;
        EXPECT_EQ(said.find(name), said.rfind(name)) << said;
        EXPECT_TRUE(said.contains(" PIDs au 1 " + pid + " ")) << said;
        pid.clear();
    }
}

// Such as a picture that is being loaded.
TEST_F(ServiceTest, TakesAlongWhoeverCannotEnd) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        std::filesystem::create_directory(path("real"));
        {
            testing::SlowFolder drive(drives.connection.get(), path("real"));
            drive.hang();
            setenv("SYSTEMD_EXEC_PID", std::to_string(getpid()).c_str(), 1);
            const auto file = drives.dead + "/a";
            const pid_t stuck = fork();
            if (stuck == 0) {
                // Or the drive could never go away.
                drives.connection.reset();
                static_cast<void>(access(file.c_str(), F_OK));
                _exit(0);
            }
            const pid_t busy = fork();
            if (busy == 0) {
                drives.connection.reset();
                pause();
                _exit(0);
            }
            ASSERT_TRUE(until([&] { return drive.waiting() > 0; }));
            const auto told = [&](pid_t pid) {
                return calls().contains(" PIDs au 1 " + std::to_string(pid) + " ");
            };
            Errand::leave_service(20s);
            EXPECT_FALSE(told(stuck)) << "nobody has killed it";
            kill(stuck, SIGKILL);
            Errand::leave_service(20s);
            EXPECT_TRUE(told(stuck)) << calls();
            EXPECT_FALSE(told(busy)) << calls();
            kill(busy, SIGKILL);
            waitpid(busy, nullptr, 0);
        }
        drives.connection.reset();
    });
}

TEST_F(ServiceTest, AWriterThatTakesLongLeavesByItself) {
    FileWriter writer(*loop);
    writer.update(
        path("a"),
        [&](const Result<std::string> &) {
            while (access(path("go").c_str(), F_OK) != 0) {
                std::this_thread::sleep_for(1ms);
            }
            return std::to_string(getpid());
        },
        limits::file);
    ASSERT_TRUE(until([&] { return calls().contains("\n"); }));
    put("go", "");
    ASSERT_TRUE(until([&] { return !text_of(path("a")).empty(); }));
    EXPECT_TRUE(calls().contains(" PIDs au 1 " + text_of(path("a")) + " ")) << calls();
}

TEST(PackTest, UnpacksWhatWasPacked) {
    const auto data = Packer().add("text").add(-5).add("").add(true).take();
    Unpacker from(data);
    EXPECT_EQ(from.text(), "text");
    EXPECT_EQ(from.number<int>(), -5);
    EXPECT_EQ(from.text(), "");
    EXPECT_TRUE(from.number<bool>());
    EXPECT_TRUE(from.empty());
    EXPECT_EQ(from.text(), "");
    EXPECT_EQ(from.number<int>(), 0);
    EXPECT_EQ(unpack_result(pack(Result<std::string>("x"))), "x");
    EXPECT_EQ(unpack_result(pack(failure("no", 7))).error().code, 7);
}

} // namespace
} // namespace minnow
