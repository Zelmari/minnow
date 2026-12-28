#include "base/files.hpp"

#include "../support/loop_fixture.hpp"
#include "support/drives.hpp"
#include "support/slow_folder.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <optional>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace minnow {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

class ReadWriteTest : public testing::LoopFixture {
  protected:
    ~ReadWriteTest() override {
        if (runtime.empty()) {
            unsetenv("XDG_RUNTIME_DIR");
        } else {
            setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);
        }
    }
    const pid_t test = getpid();
    const std::string runtime =
        std::getenv("XDG_RUNTIME_DIR") ? std::getenv("XDG_RUNTIME_DIR") : "";

    // For a change that must take long. If a test fails or is stopped, it ends anyway.
    void wait_for_go() const {
        for (int i = 0; i < 30000 && kill(test, 0) == 0 && access(path("go").c_str(), F_OK) != 0;
             ++i) {
            std::this_thread::sleep_for(1ms);
        }
    }

    std::vector<std::string> names() const {
        std::vector<std::string> result;
        for (const auto &entry : fs::directory_iterator(folder)) {
            result.push_back(entry.path().filename());
        }
        std::ranges::sort(result);
        return result;
    }
};

TEST_F(ReadWriteTest, FindsTheHomeFolder) {
    setenv("HOME", "/home/me", 1);
    EXPECT_EQ(full_path("~/a b"), "/home/me/a b");
    EXPECT_EQ(full_path("~"), "/home/me");
    EXPECT_EQ(full_path("/etc/x"), "/etc/x");
    for (const auto *path : {"", "x", "./x", "~you/x"}) {
        EXPECT_FALSE(full_path(path)) << path;
    }
    unsetenv("HOME");
    EXPECT_FALSE(full_path("~/x"));
}

TEST_F(ReadWriteTest, ReadsFiles) {
    EXPECT_EQ(read_file(put("empty", "")), "");
    EXPECT_EQ(read_file(put("small", std::string_view("a\0b\n", 4))), std::string("a\0b\n", 4));
    const std::string large(100000, 'x');
    EXPECT_EQ(read_file(put("large", large)), large);
}

TEST_F(ReadWriteTest, ReadsFilesWithoutASize) {
    const auto version = read_file("/proc/version");
    ASSERT_TRUE(version);
    EXPECT_TRUE(version->starts_with("Linux version"));
    // Longer than the first piece that is read.
    const auto maps = read_file("/proc/self/smaps");
    ASSERT_TRUE(maps);
    EXPECT_GT(maps->size(), 10000U);
    EXPECT_TRUE(maps->contains("VmFlags"));
}

TEST_F(ReadWriteTest, RefusesWhatItShouldNotRead) {
    EXPECT_EQ(read_file(path("missing")).error().code, ENOENT);
    EXPECT_EQ(read_file(folder).error().message, "Could not read " + folder + ": it is not a file");
    // Opening a pipe normally waits until someone writes.
    ASSERT_EQ(mkfifo(path("pipe").c_str(), 0600), 0);
    EXPECT_EQ(read_file(path("pipe")).error().code, EINVAL);
    const auto file = put("file", "12345678");
    EXPECT_EQ(read_file(file, 8), "12345678");
    EXPECT_EQ(read_file(file, 7).error().message,
              "Could not read " + file + ": it is larger than 7 bytes");
    EXPECT_EQ(read_file("/proc/self/smaps", 5000).error().code, EFBIG);
}

TEST_F(ReadWriteTest, WritesFilesAndTheirFolders) {
    ASSERT_TRUE(write_file(path("a/b/file"), "one"));
    EXPECT_EQ(text_of(path("a/b/file")), "one");
    ASSERT_TRUE(write_file(path("a/b/file"), "two"));
    EXPECT_EQ(text_of(path("a/b/file")), "two");
    EXPECT_EQ(names(), std::vector<std::string>{"a"}) << "nothing temporary is left";
}

TEST_F(ReadWriteTest, KeepsPermissionsAndLinks) {
    const auto file = put("real/file", "old");
    chmod(file.c_str(), 0640);
    fs::create_symlink("real/file", path("second"));
    fs::create_symlink(path("second"), path("first"));
    ASSERT_TRUE(write_file(path("first"), "new"));
    EXPECT_EQ(text_of(file), "new");
    EXPECT_TRUE(fs::is_symlink(path("first")));
    EXPECT_TRUE(fs::is_symlink(path("second")));
    EXPECT_EQ(static_cast<int>(fs::status(file).permissions()), 0640);

    fs::create_symlink("real/later", path("dangling"));
    ASSERT_TRUE(write_file(path("dangling"), "text"));
    EXPECT_EQ(text_of(path("real/later")), "text");
}

TEST_F(ReadWriteTest, LeavesTheOldFileWhenWritingFails) {
    const auto file = put("file", "old");
    // A limit on the size of files acts like a full disk.
    rlimit before{};
    getrlimit(RLIMIT_FSIZE, &before);
    const rlimit low{.rlim_cur = 1000, .rlim_max = before.rlim_max};
    std::signal(SIGXFSZ, SIG_IGN);
    setrlimit(RLIMIT_FSIZE, &low);
    const auto result = write_file(file, std::string(5000, 'x'));
    setrlimit(RLIMIT_FSIZE, &before);
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().message, "Could not write " + file + ": File too large");
    EXPECT_EQ(text_of(file), "old");
    EXPECT_EQ(names(), std::vector<std::string>{"file"});
}

TEST_F(ReadWriteTest, RemovesWhatKilledProgramsLeft) {
    const pid_t ended = fork();
    if (ended == 0) {
        _exit(0);
    }
    ASSERT_EQ(waitpid(ended, nullptr, 0), ended);
    const std::string dead = ".minnow-" + std::to_string(ended), alive = ".minnow-1";
    const auto old = fs::file_time_type::clock::now() - 2min;
    // The first two are what such a program leaves.
    for (const auto &name :
         {dead + "-0", dead + "-12", alive + "-0", dead, dead + "-", dead + "-1x", dead + "-1.txt",
          std::string(".minnow-x-1"), std::string(".minnow--5-1"), std::string("minnow-1-1")}) {
        fs::last_write_time(put(name, "half"), old);
    }
    static_cast<void>(put(dead + "-1", "maybe from another computer, just now"));
    fs::create_directory(path(dead + "-2"));
    fs::last_write_time(path(dead + "-2"), old);
    auto expected = names();
    std::erase(expected, dead + "-0");
    std::erase(expected, dead + "-12");
    expected.emplace_back("file");
    std::ranges::sort(expected);
    ASSERT_TRUE(write_file(path("file"), "text"));
    EXPECT_EQ(names(), expected);
}

TEST_F(ReadWriteTest, RefusesToReplaceSpecialFiles) {
    ASSERT_EQ(mkfifo(path("pipe").c_str(), 0600), 0);
    EXPECT_EQ(write_file(path("pipe"), "x").error().code, EINVAL);
    EXPECT_EQ(write_file(folder, "x").error().code, EINVAL);
    const auto file = put("read-only", "old");
    chmod(file.c_str(), 0400);
    EXPECT_EQ(write_file(file, "x").error().code, EACCES);
    EXPECT_EQ(write_file("/proc/minnow", "x").error().code, ENOENT);
    fs::create_symlink("loop", path("loop"));
    EXPECT_EQ(write_file(path("loop"), "x").error().code, ELOOP);
    put("plain", "");
    EXPECT_EQ(write_file(path("plain/file"), "x").error().code, ENOTDIR);
}

TEST_F(ReadWriteTest, WriterCallsBackInOrder) {
    FileWriter writer(*loop);
    std::string order;
    const auto done = [&](const char *name) {
        return [&order, name](const Result<void> &result) {
            order += name;
            order += result ? "+ " : "- ";
        };
    };
    writer.write(path("a"), "1", done("a1"));
    writer.write(path("b"), "1", done("b1"));
    writer.write(path("a"), "2", done("a2"));
    writer.write(path("b"), "2", done("b2"));
    writer.write("/proc/minnow", "x", done("bad"));
    EXPECT_EQ(order, "") << "never during write()";
    ASSERT_TRUE(until([&] { return order.contains("bad"); }));
    EXPECT_TRUE(
        until([&] { return order.size() == std::string_view("a1+ b1+ b2+ a2+ bad- ").size(); }));
    EXPECT_LT(order.find("a1+"), order.find("a2+"));
    EXPECT_TRUE(order.contains("b1+ b2+")) << order << "the newer text replaced the older one";
    EXPECT_EQ(text_of(path("a")), "2");
    EXPECT_EQ(text_of(path("b")), "2");
}

TEST_F(ReadWriteTest, WriterCallbacksMayWriteAndDestroy) {
    auto writer = std::make_unique<FileWriter>(*loop);
    bool ended = false;
    writer->write(path("a"), "1", [&](const auto &) {
        writer->write(path("a"), "2", [&](const auto &) {
            EXPECT_EQ(text_of(path("a")), "2");
            writer.reset();
            ended = true;
        });
    });
    EXPECT_TRUE(until([&] { return ended; }));
}

TEST_F(ReadWriteTest, WriterFinishesBeforeItIsGone) {
    {
        FileWriter writer(*loop);
        const auto fail = [](const auto &) { ADD_FAILURE() << "called after the end"; };
        writer.write(path("a"), std::string(1000000, 'a'), fail);
        writer.write(path("b"), "b", fail);
    }
    loop->turn(0ms);
    EXPECT_EQ(fs::file_size(path("a")), 1000000U);
    EXPECT_EQ(text_of(path("b")), "b");
}

TEST_F(ReadWriteTest, ChangesAFileTogetherWithOthers) {
    const auto file = path("new folder/number");
    const auto one_more = [](Result<std::string> old) -> Result<std::string> {
        return std::to_string(std::stoi(old.value_or("0")) + 1);
    };
    {
        std::vector<std::jthread> others;
        for (int i = 0; i < 4; ++i) {
            others.emplace_back([&] {
                for (int j = 0; j < 25; ++j) {
                    EXPECT_TRUE(update_file(file, one_more, limits::file, 60s));
                }
            });
        }
    }
    EXPECT_EQ(read_file(file), "100");
}

TEST_F(ReadWriteTest, GivesUpOnAFileThatStaysLocked) {
    const auto file = put("a", "old");
    const Fd lock(open((file + ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600));
    ASSERT_EQ(flock(lock.get(), LOCK_EX), 0);
    const auto start = Loop::Clock::now();
    const auto result =
        update_file(file, [](const Result<std::string> &) { return "new"; }, limits::file, 50ms);
    ASSERT_FALSE(result);
    EXPECT_GE(Loop::Clock::now() - start, 50ms);
    EXPECT_EQ(result.error().code, EWOULDBLOCK);
    EXPECT_EQ(read_file(file), "old");
}

TEST_F(ReadWriteTest, LeavesAFileAloneIfTheChangeFails) {
    const auto file = put("a", "old");
    FileWriter writer(*loop);
    std::string said;
    writer.update(
        file,
        [&](const Result<std::string> &old) -> Result<std::string> { return failure("no" + *old); },
        limits::file, [&](const Result<void> &result) { said = result.error().message; });
    ASSERT_TRUE(until([&] { return !said.empty(); }));
    EXPECT_EQ(said, "noold");
    EXPECT_EQ(read_file(file), "old");
}

TEST_F(ReadWriteTest, WriterWorksWithoutOtherProcesses) {
    rlimit before{};
    getrlimit(RLIMIT_NPROC, &before);
    const rlimit none{.rlim_cur = 0, .rlim_max = before.rlim_max};
    FileWriter writer(*loop);
    bool ended = false;
    setrlimit(RLIMIT_NPROC, &none);
    writer.write(path("a"), "text",
                 [&](const Result<void> &result) { ended = result.has_value(); });
    setrlimit(RLIMIT_NPROC, &before);
    EXPECT_FALSE(ended);
    EXPECT_TRUE(until([&] { return ended; }));
    EXPECT_EQ(text_of(path("a")), "text");
}

TEST_F(ReadWriteTest, ADeadDriveHoldsUpNoOtherWrites) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        std::string order;
        {
            FileWriter writer(*loop);
            const auto done = [&](const char *name) {
                return [&order, name](const Result<void> &result) {
                    order += name;
                    order += result ? "+ " : "- ";
                };
            };
            writer.write(drives.dead + "/a", "1", done("dead"));
            writer.write(path("b"), "1", done("b"));
            writer.write(drives.live + "/c", "1", done("c"));
            ASSERT_TRUE(until([&] { return order.size() == 6; }));
            EXPECT_EQ(order, "b+ c+ ");
            EXPECT_EQ(text_of(path("b")) + text_of(drives.live + "/c"), "11");
            // Once the drive is gone for good, so is the text.
            writer.write(path("d"), "2", done("d"));
            drives.connection.reset();
            ASSERT_TRUE(until([&] { return order.size() == 15; }));
            EXPECT_TRUE(order.contains("dead- "));
            EXPECT_TRUE(order.contains("d+ "));
        }
        EXPECT_EQ(text_of(path("d")), "2");
    });
}

TEST_F(ReadWriteTest, EndsAlthoughADriveDoesNotAnswer) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        {
            FileWriter writer(*loop);
            writer.write(drives.dead + "/a", "1");
            writer.write(drives.dead + "/b", "1");
            writer.write(path("c"), "1");
        }
        EXPECT_EQ(text_of(path("c")), "1");
    });
}

TEST_F(ReadWriteTest, EveryTextIsWrittenEvenIfItTakesLongerThanTheEnd) {
    setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
    put("a", "old");
    {
        FileWriter writer(*loop);
        writer.update(
            path("a"),
            [&](const Result<std::string> &old) {
                wait_for_go();
                return *old + "+1";
            },
            limits::file);
        // Minnow ends before this one has its turn.
        writer.update(
            path("a"), [&](const Result<std::string> &old) { return *old + "+2"; }, limits::file);
    }
    EXPECT_EQ(text_of(path("a")), "old");
    EXPECT_TRUE(still_written(path("a")));
    EXPECT_FALSE(fs::exists(path("b"))); // now the kernel knows that, too
    EXPECT_FALSE(still_written(path("b")));
    // The next one knows other names of the file.
    fs::create_symlink("a", path("link"));
    FileWriter writer(*loop);
    bool ended = false;
    writer.update(
        folder + "/./link", [&](const Result<std::string> &old) { return *old + "+3"; },
        limits::file, [&](const Result<void> &result) { ended = result.has_value(); });
    run_for(100ms);
    EXPECT_FALSE(ended);
    put("go", "");
    ASSERT_TRUE(until([&] { return ended; }));
    EXPECT_EQ(text_of(path("a")), "old+1+2+3");
    EXPECT_FALSE(still_written(path("a")));
    EXPECT_TRUE(fs::is_empty(path("minnow/writing")));
}

TEST_F(ReadWriteTest, TextsStayInOrderWithoutAPlaceForLocks) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        unsetenv("XDG_RUNTIME_DIR");
        fs::create_directory(path("real"));
        {
            testing::SlowFolder drive(drives.connection.get(), path("real"));
            drive.hang();
            {
                FileWriter writer(*loop);
                // The first one takes much longer.
                writer.write(drives.dead + "/a", std::string(4000000, '1'));
                ASSERT_TRUE(until([&] { return drive.waiting() > 0; }));
                writer.write(drives.dead + "/a", "2");
            }
            drive.go_on();
            // Until nobody writes any more. Between the two texts, no process may have a
            // file open for a moment, so this looks at the processes.
            const auto writing = [] {
                siginfo_t info{};
                std::ifstream list("/proc/self/task/" + std::to_string(getpid()) + "/children");
                for (int pid = 0; list >> pid;) {
                    info.si_pid = 0;
                    if (waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) ==
                            0 &&
                        info.si_pid == 0) {
                        return true;
                    }
                }
                return false;
            };
            ASSERT_TRUE(until([&] { return !writing(); }));
            EXPECT_EQ(text_of(path("real/a")).substr(0, 10), "2");
        }
        drives.connection.reset();
    });
}

// What a crash leaves in the folder with the turns, and two that write at once.
TEST_F(ReadWriteTest, OldTurnsHoldUpNobody) {
    setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
    {
        FileWriter writer(*loop);
        writer.update(
            path("a"),
            [](const Result<std::string> &) -> Result<std::string> {
                kill(getpid(), SIGKILL);
                return "";
            },
            limits::file);
    }
    EXPECT_FALSE(fs::is_empty(path("minnow/writing")));
    EXPECT_FALSE(still_written(path("a")));
    bool ended = false;
    FileWriter writer(*loop);
    writer.write(path("a"), "1", [&](const Result<void> &result) { ended = result.has_value(); });
    ASSERT_TRUE(until([&] { return ended; }));
    EXPECT_TRUE(fs::is_empty(path("minnow/writing")));
}

TEST_F(ReadWriteTest, SeveralMinnowsTakeTurns) {
    setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
    put("a", "");
    constexpr int minnows = 4, texts = 25;
    std::vector<pid_t> processes;
    for (int i = 0; i < minnows; ++i) {
        processes.push_back(fork());
        if (processes.back() == 0) {
            alarm(60);
            const auto own = std::move(*Loop::create());
            for (int j = 0; j < texts; ++j) {
                FileWriter writer(*own);
                writer.update(
                    path("a"),
                    [&](const Result<std::string> &old) {
                        // Whoever comes later has to see that this one is at work.
                        return *old + (still_written(path("a")) ? "." : "?");
                    },
                    limits::file);
            }
            _exit(0);
        }
    }
    for (const pid_t pid : processes) {
        int status = 0;
        ASSERT_EQ(waitpid(pid, &status, 0), pid);
        EXPECT_EQ(status, 0);
    }
    ASSERT_TRUE(until([&] { return fs::is_empty(path("minnow/writing")); }));
    EXPECT_EQ(text_of(path("a")), std::string(std::size_t{minnows} * texts, '.'));
}

TEST_F(ReadWriteTest, TheNewestTextWinsOnASlowDrive) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
        fs::create_directory(path("real"));
        {
            testing::SlowFolder drive(drives.connection.get(), path("real"));
            std::optional<FileWriter> writer(std::in_place, *loop);
            writer->write(drives.dead + "/a", "1");
            ASSERT_TRUE(until([&] { return fs::exists(path("real/a")); }));
            drive.hang();
            writer->write(drives.dead + "/a", "2");
            ASSERT_TRUE(until([&] { return drive.waiting() > 0; }));
            writer->write(drives.dead + "/a", "3");
            const auto start = Loop::Clock::now();
            writer.emplace(*loop);
            EXPECT_GE(Loop::Clock::now() - start, 1s);
            bool ended = false;
            writer->write(drives.dead + "/a", "4",
                          [&](const Result<void> &result) { ended = result.has_value(); });
            run_for(50ms);
            EXPECT_FALSE(ended);
            drive.delay = 5ms;
            drive.go_on();
            ASSERT_TRUE(until([&] { return ended; }));
            EXPECT_EQ(text_of(path("real/a")), "4");
            EXPECT_FALSE(still_written(drives.dead + "/a"));
        }
        drives.connection.reset();
    });
}

// Where a path leads can change while somebody writes there, and the kernel may have
// read a link on the way only now.
TEST_F(ReadWriteTest, OnePathIsAlwaysOneFile) {
    setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
    put("one/a", "");
    put("two/a", "");
    fs::create_directory_symlink("one", path("link"));
    const auto add = [&](FileWriter &writer, const std::string &text) {
        writer.update(
            path("link/a"),
            [&, text](const Result<std::string> &old) {
                std::ofstream(path("begun" + text)).flush();
                if (text == "1") {
                    wait_for_go();
                }
                return *old + text;
            },
            limits::file);
    };
    std::optional<FileWriter> writer(std::in_place, *loop);
    add(*writer, "1");
    ASSERT_TRUE(until([&] { return fs::exists(path("begun1")); }));
    fs::remove(path("link"));
    fs::create_directory_symlink("two", path("link"));
    // From then on, the first one holds up no other files.
    run_for(1100ms);
    add(*writer, "2");
    run_for(200ms);
    EXPECT_FALSE(fs::exists(path("begun2")));
    // The next Minnow waits for both.
    writer.emplace(*loop);
    EXPECT_TRUE(still_written(path("link/a")));
    add(*writer, "3");
    run_for(200ms);
    EXPECT_FALSE(fs::exists(path("begun3")));
    put("go", "");
    ASSERT_TRUE(until([&] { return text_of(path("two/a")).ends_with('3'); }));
    EXPECT_EQ(text_of(path("two/a")), "123") << "the older text went where the link leads now";
    ASSERT_TRUE(until([&] { return fs::is_empty(path("minnow/writing")); }));
}

// From now on, the kernel remembers no path in this process and those it starts, as if
// all of them were new to it. There is no way back.
void remember_nothing() {
    std::array<sock_filter, 4> steps{{
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_openat2, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EAGAIN),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    }};
    const sock_fprog program{.len = steps.size(), .filter = steps.data()};
    ASSERT_EQ(prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0), 0);
    ASSERT_EQ(prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program), 0);
}

// Runs a part of a test in a process of its own. Returns whether it went well.
bool apart(const std::function<void()> &action) {
    const bool failed = ::testing::Test::HasFailure();
    const pid_t child = fork();
    if (child == 0) {
        alarm(50);
        action();
        _exit(!failed && ::testing::Test::HasFailure() ? 1 : 0);
    }
    int status = 0;
    return waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

TEST_F(ReadWriteTest, WaitsForItsTurnBeforeItKnowsTheFile) {
    setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
    put("a", "old");
    fs::create_symlink("a", path("link"));
    const auto add = [&](FileWriter &writer, const char *name, const std::string &text) {
        writer.update(
            path(name),
            [&, text](const Result<std::string> &old) {
                if (text == "+1") {
                    wait_for_go();
                }
                return *old + text;
            },
            limits::file);
    };
    std::optional<FileWriter> first(std::in_place, *loop);
    add(*first, "a", "+1");
    EXPECT_TRUE(apart([&] {
        remember_nothing();
        EXPECT_TRUE(still_written(path("link")));
        FileWriter writer(*loop);
        add(writer, "link", "+2");
        run_for(200ms);
        EXPECT_EQ(text_of(path("a")), "old");
    }));
    put("go", "");
    ASSERT_TRUE(until([&] { return fs::is_empty(path("minnow/writing")); }));
    EXPECT_EQ(text_of(path("a")), "old+1+2");
}

TEST_F(ReadWriteTest, OthersWaitForOneThatDoesNotKnowItsFile) {
    setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
    fs::create_symlink("a", path("link"));
    const auto add = [&](FileWriter &writer, const char *name, const char *text) {
        writer.update(
            path(name), [text](const Result<std::string> &old) { return *old + text; },
            limits::file);
    };
    const auto searches = [&] {
        return std::ranges::any_of(
            fs::directory_iterator(path("minnow/writing")), [](const auto &entry) {
                return entry.path().filename().string().starts_with("not-yet-known");
            });
    };
    bool caught = false;
    for (int attempt = 0; attempt < 100 && !caught; ++attempt) {
        put("a", "old");
        fs::remove(path("stopped"));
        ASSERT_TRUE(apart([&] {
            remember_nothing();
            FileWriter writer(*loop);
            add(writer, "link", "+1");
            pid_t pid = 0;
            std::ifstream("/proc/self/task/" + std::to_string(getpid()) + "/children") >> pid;
            if (pid > 0 && kill(pid, SIGSTOP) == 0) {
                std::ofstream(path("stopped")) << pid;
            }
            _exit(0);
        }));
        pid_t pid = 0;
        std::ifstream(path("stopped")) >> pid;
        ASSERT_GT(pid, 0);
        caught = searches();
        FileWriter writer(*loop);
        add(writer, "a", "+2");
        if (caught) {
            EXPECT_TRUE(still_written(path("a")));
            run_for(200ms);
            EXPECT_EQ(text_of(path("a")), "old");
        }
        kill(pid, SIGCONT);
        ASSERT_TRUE(until([&] { return fs::is_empty(path("minnow/writing")); }));
        EXPECT_EQ(text_of(path("a")), "old+1+2");
    }
    EXPECT_TRUE(caught) << "it was always faster";
}

TEST_F(ReadWriteTest, ANewerTextDoesNotOvertakeOthers) {
    setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
    put("a", "old");
    fs::create_symlink("a", path("link"));
    EXPECT_TRUE(apart([&] {
        remember_nothing();
        FileWriter writer(*loop);
        writer.write(path("b"), "0");
        writer.write(path("a"), "1");
        writer.write(path("link"), "2");
        // It replaces the first one, but must not take its place.
        writer.write(path("a"), "3");
    }));
    ASSERT_TRUE(until([&] { return fs::is_empty(path("minnow/writing")); }));
    EXPECT_EQ(text_of(path("a")), "3");
}

// A text that waits must not be written by the shell itself before the older one.
TEST_F(ReadWriteTest, DoesNotOvertakeWithoutOtherProcesses) {
    setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
    put("a", "old");
    std::optional<FileWriter> first(std::in_place, *loop);
    first->update(
        path("a"),
        [&](const Result<std::string> &) {
            wait_for_go();
            return "1";
        },
        limits::file);
    rlimit before{};
    getrlimit(RLIMIT_NPROC, &before);
    const rlimit none{.rlim_cur = 0, .rlim_max = before.rlim_max};
    FileWriter writer(*loop);
    int code = 0;
    setrlimit(RLIMIT_NPROC, &none);
    writer.write(path("a"), "2",
                 [&](const Result<void> &result) { code = result ? -1 : result.error().code; });
    setrlimit(RLIMIT_NPROC, &before);
    ASSERT_TRUE(until([&] { return code != 0; }));
    EXPECT_EQ(code, EAGAIN);
    EXPECT_EQ(text_of(path("a")), "old");
    put("go", "");
    ASSERT_TRUE(until([&] { return fs::is_empty(path("minnow/writing")); }));
    EXPECT_EQ(text_of(path("a")), "1");
}

TEST_F(ReadWriteTest, NobodyWaitsForADriveThatIsUnmounted) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
        const auto file = drives.dead + "/a";
        std::optional<FileWriter> writer(std::in_place, *loop);
        writer->write(file, "1");
        writer->write(file, "2");
        // The next Minnow has its turn after them.
        writer.emplace(*loop);
        std::string said;
        writer->write(file, "3", [&](const Result<void> &result) {
            said = result ? "written" : result.error().message;
        });
        run_for(50ms);
        EXPECT_EQ(said, "");
        EXPECT_TRUE(still_written(file));
        drives.connection.reset();
        ASSERT_TRUE(until([&] { return !said.empty(); }));
        EXPECT_TRUE(said.starts_with("Could not write " + file)) << said;
        EXPECT_FALSE(still_written(file));
        EXPECT_TRUE(fs::is_empty(path("minnow/writing")));
    });
}

TEST_F(ReadWriteTest, EveryCallbackHearsAboutADeadDrive) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        const auto usual = std::exchange(FileWriter::give_up_after, 1200ms);
        FileWriter writer(*loop);
        std::string order;
        const auto write = [&](const char *text) {
            writer.write(drives.dead + "/a", text, [&order, text](const Result<void> &result) {
                order += text;
                order += result ? "+ " : "- ";
            });
        };
        write("1");
        write("2");
        ASSERT_TRUE(until([&] { return order.size() == 6; }));
        // It joins the second one, which has already said so.
        write("3");
        ASSERT_TRUE(until([&] { return order.size() == 9; }));
        EXPECT_TRUE(order.ends_with("3- ")) << order;
        FileWriter::give_up_after = usual;
        drives.connection.reset();
    });
}

// The processes below this one that have not ended, each with the number of the system
// call it is in.
std::string processes_below(pid_t parent) {
    std::string found;
    std::ifstream list("/proc/" + std::to_string(parent) + "/task/" + std::to_string(parent) +
                       "/children");
    for (pid_t pid = 0; list >> pid;) {
        std::string stat;
        std::getline(std::ifstream("/proc/" + std::to_string(pid) + "/stat"), stat);
        if (stat.empty() || stat.substr(stat.rfind(')') + 2, 1) == "Z") {
            continue;
        }
        std::string call;
        std::ifstream("/proc/" + std::to_string(pid) + "/syscall") >> call;
        found += std::to_string(pid) + " in " + call + "; " + processes_below(pid);
    }
    return found;
}

// Not even SIGKILL ends a process that waits for a dead drive, so each one counts.
TEST_F(ReadWriteTest, OneProcessWaitsForATextOnADeadDrive) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
        FileWriter writer(*loop);
        writer.write(drives.dead + "/a", "1");
        bool written = false;
        writer.write(path("b"), "1", [&](const Result<void> &result) { written = bool(result); });
        ASSERT_TRUE(until([&] { return written; }));
        const auto one = [] { return std::ranges::count(processes_below(getpid()), ';') == 1; };
        EXPECT_TRUE(until(one)) << processes_below(getpid());
        drives.connection.reset();
        // Also the names that the helper of the process gave it.
        EXPECT_TRUE(until([&] { return fs::is_empty(path("minnow/writing")); }));
    });
}

// The processes that a process has started.
std::vector<pid_t> children_of(pid_t parent) {
    std::vector<pid_t> found;
    std::ifstream list("/proc/" + std::to_string(parent) + "/task/" + std::to_string(parent) +
                       "/children");
    for (pid_t pid = 0; list >> pid;) {
        found.push_back(pid);
    }
    return found;
}

// Whoever kills the helper of one that waits for a dead drive must not hold up the others.
TEST_F(ReadWriteTest, NobodyElseWaitsForADeadDriveIfTheHelperIsKilled) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
        const auto searches = [&] {
            return std::ranges::any_of(
                fs::directory_iterator(path("minnow/writing")), [](const auto &entry) {
                    return entry.path().filename().string().starts_with("not-yet-known");
                });
        };
        // The helper is caught before it has told the others, unless the computer is busy.
        bool caught = false;
        for (int attempt = 0; attempt < 10 && !caught; ++attempt) {
            FileWriter writer(*loop);
            writer.write(drives.dead + "/" + std::to_string(attempt), "1");
            pid_t helper = 0;
            for (int i = 0; i < 20000 && helper == 0; ++i) {
                for (const pid_t pid : children_of(getpid())) {
                    std::string call;
                    std::ifstream("/proc/" + std::to_string(pid) + "/syscall") >> call;
                    const auto below = children_of(pid);
                    // In readlink() on the drive.
                    if (call == std::to_string(SYS_readlink) && below.size() == 1 &&
                        kill(below.front(), SIGSTOP) == 0) {
                        helper = below.front();
                    }
                }
                std::this_thread::sleep_for(1ms);
            }
            ASSERT_GT(helper, 0);
            caught = searches();
            kill(helper, SIGKILL);
        }
        ASSERT_TRUE(caught) << "the helper was always faster";
        FileWriter writer(*loop);
        bool written = false;
        writer.write(path("b"), "1", [&](const Result<void> &result) { written = bool(result); });
        EXPECT_TRUE(until([&] { return written; }));
        drives.connection.reset();
    });
}

class WatchTest : public testing::LoopFixture {
  protected:
    // Counts the calls for a file or folder.
    FileWatcher::Watch watch(std::string_view name, int &count, bool whole_folder = false) {
        const auto call = [&count] { ++count; };
        auto result = whole_folder ? watcher.folder(path(name), call, settle)
                                   : watcher.file(path(name), call, settle);
        EXPECT_TRUE(result) << result.error().message;
        return std::move(*result);
    }

    // Waits for exactly one more call. Settling makes a second one impossible
    // to miss, because it would arrive right after the first.
    ::testing::AssertionResult one_call(int &count) {
        if (!until([&] { return count > 0; })) {
            return ::testing::AssertionFailure() << "it was not called";
        }
        run_for(settle * 3);
        const int calls = std::exchange(count, 0);
        return calls == 1 ? ::testing::AssertionSuccess()
                          : ::testing::AssertionFailure() << "it was called " << calls << " times";
    }

    ::testing::AssertionResult no_call(int &count) {
        run_for(settle * 4);
        return count == 0 ? ::testing::AssertionSuccess()
                          : ::testing::AssertionFailure() << "it was called " << count << " times";
    }

    static std::size_t open_files() {
        return static_cast<std::size_t>(
            std::distance(fs::directory_iterator("/proc/self/fd"), fs::directory_iterator()));
    }

    static constexpr auto settle = 30ms;
    FileWatcher watcher{*loop};
};

TEST_F(WatchTest, SeesWritesAndReplacements) {
    int count = 0;
    put("file", "one");
    const auto watching = watch("file", count);
    EXPECT_TRUE(no_call(count));
    put("file", "two");
    EXPECT_TRUE(one_call(count));
    // Many editors write a new file and rename it.
    put("new", "three");
    fs::rename(path("new"), path("file"));
    EXPECT_TRUE(one_call(count));
    // It must follow the new file, not the old one.
    put("file", "four");
    EXPECT_TRUE(one_call(count));
    ASSERT_TRUE(write_file(path("file"), "five"));
    EXPECT_TRUE(one_call(count));
    // Others move the old file away first.
    fs::rename(path("file"), path("file~"));
    put("file", "six");
    EXPECT_TRUE(one_call(count));
    put("file~", "the old one does not matter any more");
    EXPECT_TRUE(no_call(count));
    put("file", "seven");
    EXPECT_TRUE(one_call(count));
}

TEST_F(WatchTest, SeesFilesDisappearAndReturn) {
    int count = 0;
    put("file", "one");
    const auto watching = watch("file", count);
    // Something still has the file open, so only its name goes away.
    std::ifstream open(path("file"));
    fs::remove(path("file"));
    EXPECT_TRUE(one_call(count));
    put("other", "not this one");
    EXPECT_TRUE(no_call(count));
    put("file", "two");
    EXPECT_TRUE(one_call(count));
    put("file", "three");
    EXPECT_TRUE(one_call(count));
}

TEST_F(WatchTest, WaitsForFoldersThatDoNotExistYet) {
    int count = 0;
    const auto watching = watch("a/b/c/file", count);
    fs::create_directories(path("a/b"));
    EXPECT_TRUE(no_call(count)) << "there is still no file";
    put("a/b/c/file", "one");
    EXPECT_TRUE(one_call(count));
    fs::remove_all(path("a"));
    EXPECT_TRUE(one_call(count));
    put("a/b/c/file", "two");
    EXPECT_TRUE(one_call(count));
    // A whole folder can be swapped, too.
    put("new/b/c/file", "three");
    fs::rename(path("a"), path("old"));
    fs::rename(path("new"), path("a"));
    EXPECT_TRUE(one_call(count));
    put("a/b/c/file", "four");
    EXPECT_TRUE(one_call(count));
}

TEST_F(WatchTest, FollowsLinks) {
    int count = 0;
    put("one/file", "1");
    put("two/file", "2");
    put("three/file", "3");
    fs::create_symlink("one", path("current"));
    fs::create_symlink(path("current/file"), path("link"));
    const auto watching = watch("link", count);
    put("one/file", "1b");
    EXPECT_TRUE(one_call(count));
    // How Nix and Stow switch: a link in the middle leads elsewhere.
    fs::create_symlink("two", path("next"));
    fs::rename(path("next"), path("current"));
    EXPECT_TRUE(one_call(count));
    put("one/file", "1c");
    EXPECT_TRUE(no_call(count));
    put("two/file", "2b");
    EXPECT_TRUE(one_call(count));
    fs::remove(path("link"));
    fs::create_symlink(path("three/file"), path("link"));
    EXPECT_TRUE(one_call(count));
    put("three/file", "3b");
    EXPECT_TRUE(one_call(count));
}

TEST_F(WatchTest, SurvivesLinksInACircle) {
    int count = 0;
    fs::create_symlink("b", path("a"));
    fs::create_symlink("a", path("b"));
    const auto watching = watch("a", count);
    fs::remove(path("b"));
    put("b", "text");
    EXPECT_TRUE(one_call(count));
}

TEST_F(WatchTest, IgnoresWhatDoesNotMatter) {
    int count = 0;
    put("file", "one");
    const auto watching = watch("file", count);
    const auto before = text_of("/proc/self/status");
    int wakeups = 0;
    const auto hook = loop->on_prepare([&] { ++wakeups; });
    put("neighbour", "x");
    fs::rename(path("neighbour"), path("other"));
    fs::remove(path("other"));
    static_cast<void>(text_of(path("file")));
    run_for(settle * 4);
    EXPECT_EQ(count, 0);
    EXPECT_EQ(wakeups, 1) << "files next to it do not even wake the loop";
}

TEST_F(WatchTest, CountsQuickChangesAsOne) {
    int count = 0;
    Loop::Clock::time_point called;
    const auto file = put("file", "");
    const auto watching = *watcher.file(
        file,
        [&] {
            ++count;
            called = Loop::Clock::now();
        },
        100ms);
    Loop::Clock::time_point last;
    for (int i = 0; i < 5; ++i) {
        put("file", std::to_string(i));
        last = Loop::Clock::now();
        loop->turn(5ms);
    }
    ASSERT_TRUE(until([&] { return count > 0; }));
    EXPECT_GE(called - last, 95ms) << "it waits until nothing happens";
    run_for(200ms);
    EXPECT_EQ(count, 1);
}

TEST_F(WatchTest, DoesNotWaitForeverForQuiet) {
    int count = 0;
    const auto watching = watch("file", count);
    std::ofstream file(path("file"));
    const auto deadline = Loop::Clock::now() + 20s;
    while (count == 0 && Loop::Clock::now() < deadline) {
        file << "more" << std::flush;
        loop->turn(5ms);
    }
    EXPECT_GT(count, 0);
}

TEST_F(WatchTest, SeesFoldersChange) {
    int count = 0;
    const auto watching = watch("folder", count, true);
    put("folder/a", "1");
    EXPECT_TRUE(one_call(count));
    put("folder/a", "2");
    EXPECT_TRUE(one_call(count));
    fs::rename(path("folder/a"), path("folder/b"));
    EXPECT_TRUE(one_call(count));
    fs::remove(path("folder/b"));
    EXPECT_TRUE(one_call(count));
    put("elsewhere", "");
    EXPECT_TRUE(no_call(count));
    static_cast<void>(fs::is_empty(path("folder")));
    EXPECT_TRUE(no_call(count));
    fs::remove(path("folder"));
    EXPECT_TRUE(one_call(count));
    put("folder/a", "1");
    EXPECT_TRUE(one_call(count));
}

TEST_F(WatchTest, SharesOneDescriptor) {
    const auto before = open_files();
    {
        int count = 0, second = 0, whole = 0;
        put("folder/file", "1");
        const auto one = watch("folder/file", count);
        auto two = watch("folder/file", second);
        const auto three = watch("folder", whole, true);
        EXPECT_EQ(open_files(), before + 1);
        put("folder/file", "2");
        EXPECT_TRUE(one_call(count));
        EXPECT_TRUE(one_call(second));
        EXPECT_TRUE(one_call(whole));
        two = {};
        put("folder/file", "3");
        EXPECT_TRUE(one_call(count));
        EXPECT_EQ(second, 0);
    }
    EXPECT_EQ(open_files(), before);
}

TEST_F(WatchTest, CallbacksMayDestroyEverything) {
    int count = 0;
    auto own = std::make_unique<FileWatcher>(*loop);
    FileWatcher::Watch first, second;
    const auto call = [&] {
        ++count;
        first = {};
        own.reset();
    };
    first = *own->file(path("file"), call, 0ms);
    second = *own->file(path("file"), call, 0ms);
    put("file", "");
    ASSERT_TRUE(until([&] { return count > 0; }));
    loop->turn(0ms);
    EXPECT_EQ(count, 1);
}

TEST_F(WatchTest, ExplainsBadPaths) {
    EXPECT_FALSE(watcher.file("", [] {}));
    EXPECT_FALSE(watcher.file(std::string("/a\0b", 4), [] {}));
}

TEST_F(WatchTest, RelativePaths) {
    const auto before = fs::current_path();
    fs::current_path(folder);
    int count = 0;
    const auto watching = *watcher.file("sub/../file", [&] { ++count; }, settle);
    fs::current_path(before);
    fs::create_directory(path("sub"));
    put("file", "");
    EXPECT_TRUE(one_call(count));
}

TEST_F(WatchTest, ADeadDriveHoldsUpNothing) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        // Its own, because the other one belongs to the process that started this.
        FileWatcher watcher(*loop);
        int dead = 0, good = 0;
        fs::create_symlink(drives.dead + "/a", path("link"));
        std::vector<FileWatcher::Watch> watches;
        for (const auto &name : {drives.dead, drives.dead + "/a/b", path("link")}) {
            watches.push_back(*watcher.file(name, [&] { ++dead; }, settle));
            watches.push_back(*watcher.folder(name, [&] { ++dead; }, settle));
        }
        watches.push_back(*watcher.file(path("a"), [&] { ++good; }, settle));
        put("a", "1");
        ASSERT_TRUE(until([&] { return good > 0; }));
        // The end of a link can still change.
        EXPECT_EQ(dead, 0);
        fs::remove(path("link"));
        put("link", "1");
        ASSERT_TRUE(until([&] { return dead > 0; }));
        watches.clear();
        run_for(settle);
    });
}

TEST_F(WatchTest, SeesChangesOnOtherDrives) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        fs::create_directory(path("real"));
        {
            testing::SlowFolder slow(drives.connection.get(), path("real"));
            for (const bool late : {false, true}) {
                drive_patience = late ? 0ms : 20s;
                const auto &drive = late ? drives.dead : drives.live;
                FileWatcher watcher(*loop);
                const auto file = drive + "/new/folder/a";
                int count = 0;
                {
                    if (late) {
                        slow.hang();
                    }
                    auto watch = watcher.file(file, [&] { ++count; }, settle);
                    ASSERT_TRUE(watch);
                    if (late) {
                        // Nobody knows what happened before it was watched.
                        slow.go_on();
                        ASSERT_TRUE(until([&] { return count == 1; }));
                        count = 0;
                    }
                    run_for(settle * 3);
                    EXPECT_EQ(count, 0);
                    fs::create_directories(drive + "/new/folder");
                    std::ofstream(file) << "1";
                    ASSERT_TRUE(until([&] { return count > 0; }));
                    run_for(500ms);
                    count = 0;
                    std::ofstream(file) << "2";
                    ASSERT_TRUE(until([&] { return count > 0; }));
                    run_for(500ms);
                    count = 0;
                    fs::remove(file);
                    ASSERT_TRUE(until([&] { return count > 0; }));
                }
                fs::remove_all(drive + "/new");
            }
        }
        drives.connection.reset();
    });
}

} // namespace
} // namespace minnow
