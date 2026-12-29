#include "lock/supervisor.hpp"

#include "support/drives.hpp"
#include "support/slow_folder.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <new>
#include <poll.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace minnow::lock {
namespace {

using namespace std::chrono_literals;
using OneRun = Run; // GoogleTest has a Run too

// The lock screens run in child processes, so they count in shared memory.
struct Shared {
    int runs = 0;
    int again = 0;
    int alone = 0;
    pid_t first = 0;
    std::atomic<bool> visible = false;
    bool in_time = false;
};

class SupervisorTest : public ::testing::Test {
  protected:
    void SetUp() override {
        void *memory = mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE,
                            MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        ASSERT_NE(memory, MAP_FAILED);
        shared = new (memory) Shared;
    }
    void TearDown() override { munmap(shared, sizeof(Shared)); }

    using Report = std::function<void(Progress)>;

    // screen gets the number of the run, starting with 1.
    int run_with(const std::function<int(int number, OneRun &run)> &screen) {
        return supervise({.connect = [this] { return connect(); },
                          .run = [&](OneRun run) -> int {
                              shared->again += run.again ? 1 : 0;
                              shared->alone += run.alone ? 1 : 0;
                              shared->first = shared->first == 0 ? getpid() : shared->first;
                              _exit(screen(++shared->runs, run));
                          },
                          .locked = [this] { ++locked; },
                          .visible =
                              [this] {
                                  ++visible;
                                  shared->visible = true;
                              },
                          .patience = 200ms,
                          .pause = 100ms});
    }
    int run(const std::function<int(int number, const Report &report)> &screen) {
        return run_with([&](int number, OneRun &run) { return screen(number, run.report); });
    }
    // The other end takes the place of the compositor.
    Fd connect() {
        std::array<int, 2> ends{};
        if (shared->runs > 0 && gone > 0) {
            --gone;
            return {};
        }
        if (!compositor || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends.data()) != 0) {
            return {};
        }
        if (!connections.empty()) {
            pollfd last{.fd = connections.back().get(), .events = POLLIN, .revents = 0};
            EXPECT_EQ(poll(&last, 1, 0), 1) << "the last connection is still open";
        }
        connections.emplace_back(ends[1]);
        return Fd(ends[0]);
    }

    bool compositor = true;
    int gone = 0; // so often there is no compositor after the first run
    std::vector<Fd> connections;
    Shared *shared = nullptr;
    int locked = 0;
    int visible = 0;
};

TEST_F(SupervisorTest, EndsWithTheRightPassword) {
    EXPECT_EQ(run([](int, const Report &report) {
                  report(Progress::locked);
                  report(Progress::unlocked);
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(shared->runs, 1);
    EXPECT_EQ(locked, 1);
}

TEST_F(SupervisorTest, ACrashAfterUnlockingIsTheEnd) {
    EXPECT_EQ(run([](int, const Report &report) -> int {
                  report(Progress::locked);
                  report(Progress::unlocked);
                  std::raise(SIGKILL);
                  return 1;
              }),
              exit_unlocked);
    EXPECT_EQ(shared->runs, 1);
}

TEST_F(SupervisorTest, StartsAgainAfterACrashOrALostConnection) {
    EXPECT_EQ(run([](int run, const Report &report) {
                  report(Progress::locked);
                  if (run == 1) {
                      std::raise(SIGKILL);
                  } else if (run == 2) {
                      return exit_lost;
                  }
                  report(Progress::unlocked);
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(shared->runs, 3);
    EXPECT_EQ(shared->again, 2);
    EXPECT_EQ(locked, 1) << "whoever waits for it is told once";
}

// Otherwise others believe in a lock that is over.
TEST_F(SupervisorTest, TellsAtOnceThatTheDesktopIsVisible) {
    EXPECT_EQ(run_with([&](int, OneRun &run) {
                  run.report(Progress::locked);
                  run.report(Progress::unlocked);
                  // As if it could not end. The supervisor must not wait for that.
                  const auto end = std::chrono::steady_clock::now() + 20s;
                  while (!shared->visible && std::chrono::steady_clock::now() < end) {
                      usleep(1000);
                  }
                  shared->in_time = shared->visible.load();
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_TRUE(shared->in_time);
    EXPECT_EQ(visible, 1);
}

TEST_F(SupervisorTest, AnotherCompositorIsNotLockedYet) {
    EXPECT_EQ(run([](int number, const Report &report) {
                  report(Progress::locked);
                  if (number == 1) {
                      return exit_lost;
                  }
                  report(Progress::unlocked);
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(locked, 1) << "a lost connection is not the end of the compositor";
    EXPECT_EQ(visible, 1);

    shared->runs = 0;
    gone = 1; // when the first one has ended
    EXPECT_EQ(run([](int number, const Report &report) {
                  report(Progress::locked);
                  if (number == 1) {
                      return exit_lost;
                  }
                  report(Progress::unlocked);
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(locked, 3);
    EXPECT_EQ(visible, 3);
}

TEST_F(SupervisorTest, LocksAgainIfTheCompositorEndsTheLock) {
    EXPECT_EQ(run([](int number, const Report &report) {
                  report(Progress::asked);
                  if (number == 2) {
                      return exit_refused; // nothing has changed since the first one
                  }
                  report(Progress::locked);
                  if (number == 1) {
                      return exit_refused;
                  }
                  report(Progress::unlocked);
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(shared->runs, 3);
    EXPECT_EQ(locked, 2);
    EXPECT_EQ(visible, 2);
}

TEST_F(SupervisorTest, DoesNotWaitForWhatACrashLeavesBehind) {
    EXPECT_EQ(run([](int run, const Report &report) {
                  report(Progress::locked);
                  if (run == 1) {
                      if (fork() == 0) {
                          alarm(20); // Has a copy of the pipe.
                          for (;;) {
                              pause();
                          }
                      }
                      std::raise(SIGKILL);
                  }
                  report(Progress::unlocked);
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(shared->runs, 2);
}

TEST_F(SupervisorTest, EndsOneThatHangs) {
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(run_with([](int number, OneRun &run) {
                  run.busy(true);
                  if (number == 1) {
                      if (fork() == 0) {
                          alarm(20); // Has a copy of the connection.
                      }
                      std::signal(SIGTERM, SIG_IGN);
                      for (;;) {
                          pause();
                      }
                  }
                  // As long as it is not busy, it has all the time in the world.
                  run.busy(false);
                  usleep(600 * 1000);
                  // Every beginning counts anew.
                  for (int i = 0; i < 6; ++i) {
                      run.busy(true);
                      usleep(50 * 1000);
                  }
                  run.report(Progress::unlocked);
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(shared->runs, 2);
    EXPECT_EQ(shared->again, 1);
    EXPECT_GE(std::chrono::steady_clock::now() - start, 200ms);
    EXPECT_EQ(kill(shared->first, 0), -1) << "it is still there";
}

// The plain look may hang too, for example because of the fonts of the user.
TEST_F(SupervisorTest, NeedsLessAfterEveryHang) {
    EXPECT_EQ(run_with([](int number, OneRun &run) -> int {
                  EXPECT_EQ(run.again, number > 1);
                  EXPECT_EQ(run.alone, number > 3) << "a crash is no reason";
                  run.report(Progress::asked);
                  if (number == 2) {
                      std::raise(SIGKILL);
                  } else if (number < 4) {
                      run.busy(true);
                      for (;;) {
                          pause();
                      }
                  }
                  run.report(Progress::unlocked);
                  return ::testing::Test::HasFailure() ? exit_failed : exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(shared->runs, 4);
    EXPECT_EQ(shared->alone, 1);
}

TEST_F(SupervisorTest, NeedsLittleIfNobodyCanWatch) {
    rlimit before{};
    ASSERT_EQ(getrlimit(RLIMIT_NPROC, &before), 0);
    const rlimit none{.rlim_cur = 0, .rlim_max = before.rlim_max};
    ASSERT_EQ(setrlimit(RLIMIT_NPROC, &none), 0);
    const auto process = getpid();
    EXPECT_EQ(supervise({.connect = [this] { return connect(); },
                         .run = [&](OneRun run) -> int {
                             if (getpid() != process) {
                                 _exit(exit_failed); // Root has no such limit.
                             }
                             EXPECT_TRUE(run.again && run.alone);
                             run.report(Progress::locked);
                             return exit_unlocked;
                         },
                         .locked = [this] { ++locked; }}),
              exit_unlocked);
    setrlimit(RLIMIT_NPROC, &before);
    EXPECT_EQ(locked, 1);
}

// Nothing ends a process that waits for such a file system.
TEST_F(SupervisorTest, LeavesOneThatCannotEnd) {
    auto pattern = ::testing::TempDir() + "minnow-supervisor-XXXXXX";
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    std::filesystem::create_directory(pattern + "/files");
    testing::with_drives(pattern, [&](testing::Drives &drives) {
        testing::SlowFolder folder(drives.connection.get(), pattern + "/files");
        folder.hang();
        EXPECT_EQ(run_with([&](int number, OneRun &run) {
                      run.report(Progress::locked);
                      run.busy(true);
                      if (number == 1) {
                          std::ifstream file(drives.dead + "/lock.lua");
                      }
                      run.report(Progress::unlocked);
                      return exit_unlocked;
                  }),
                  exit_unlocked);
        EXPECT_EQ(shared->runs, 2);
        EXPECT_GE(folder.waiting(), 1U) << "the first one still waits";
        folder.go_on();
    });
    std::filesystem::remove_all(pattern);
}

TEST_F(SupervisorTest, NeedsACompositor) {
    compositor = false;
    EXPECT_EQ(run([](int, const Report &) { return exit_unlocked; }), exit_failed);
    EXPECT_EQ(shared->runs, 0);
}

// Once it has asked for the lock, nobody else may be there to unlock the session.
TEST_F(SupervisorTest, GoesOnWithWhatMayBeLocked) {
    EXPECT_EQ(run([](int number, const Report &report) {
                  report(Progress::asked);
                  if (number < 4) {
                      std::raise(SIGKILL);
                  }
                  report(Progress::locked);
                  report(Progress::unlocked);
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(shared->runs, 4);
    EXPECT_EQ(locked, 1);
    shared->runs = 0;
    EXPECT_EQ(run([](int, const Report &report) {
                  report(Progress::asked);
                  return exit_refused;
              }),
              exit_refused);
    EXPECT_EQ(shared->runs, 1) << "it knows the answer";
}

TEST_F(SupervisorTest, GivesUpWhatWasNeverLocked) {
    EXPECT_EQ(run([](int, const Report &) { return exit_refused; }), exit_refused);
    EXPECT_EQ(shared->runs, 1);
    shared->runs = 0;
    EXPECT_EQ(run([](int, const Report &) -> int {
                  std::raise(SIGKILL);
                  return 0;
              }),
              exit_failed);
    EXPECT_EQ(shared->runs, 3);
    EXPECT_EQ(locked, 0);
}

// Crashes say nothing about whether somebody else shows a lock screen.
TEST_F(SupervisorTest, OneRefusalAfterManyCrashesIsNotTheEnd) {
    EXPECT_EQ(run([](int run, const Report &report) {
                  if (run < 10) {
                      report(Progress::locked);
                      std::raise(SIGKILL);
                  } else if (run == 10) {
                      return exit_refused;
                  }
                  report(Progress::locked);
                  report(Progress::unlocked);
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(shared->runs, 11);
    shared->runs = 0;
    EXPECT_EQ(run([](int run, const Report &report) {
                  if (run == 1) {
                      report(Progress::locked);
                      std::raise(SIGKILL);
                  }
                  return exit_refused;
              }),
              exit_refused);
    EXPECT_EQ(shared->runs, 9) << "somebody else has it";
}

TEST_F(SupervisorTest, TriesAgainWhenTheOldOneIsStillThere) {
    EXPECT_EQ(run([](int run, const Report &report) {
                  if (run == 1) {
                      report(Progress::locked);
                      std::raise(SIGKILL);
                  } else if (run == 2) {
                      return exit_refused;
                  }
                  report(Progress::locked);
                  report(Progress::unlocked);
                  return exit_unlocked;
              }),
              exit_unlocked);
    EXPECT_EQ(shared->runs, 3);
}

} // namespace
} // namespace minnow::lock
