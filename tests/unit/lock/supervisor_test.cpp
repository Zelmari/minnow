#include "lock/supervisor.hpp"

#include <csignal>
#include <functional>
#include <gtest/gtest.h>
#include <new>
#include <sys/mman.h>
#include <unistd.h>

namespace minnow::lock {
namespace {

// The lock screens run in child processes, so they count in shared memory.
struct Shared {
    int runs = 0;
    int again = 0;
};

class SupervisorTest : public testing::Test {
  protected:
    void SetUp() override {
        void *memory = mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE,
                            MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        ASSERT_NE(memory, MAP_FAILED);
        shared = new (memory) Shared;
    }
    void TearDown() override { munmap(shared, sizeof(Shared)); }

    // screen gets the number of the run, starting with 1.
    int run(const std::function<int(int run, const Report &report)> &screen) {
        return supervise(
            [&](bool again, const Report &report) -> int {
                shared->again += again ? 1 : 0;
                _exit(screen(++shared->runs, report));
            },
            [this] { ++locked; });
    }

    Shared *shared = nullptr;
    int locked = 0;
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
