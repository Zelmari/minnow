#include "shell/ending.hpp"

#include <csignal>
#include <gtest/gtest.h>
#include <unistd.h>

namespace minnow::shell {
namespace {

using testing::ExitedWithCode;
using testing::KilledBySignal;

// All of this runs in a process of its own, which the signal ends.
class EndingTest : public testing::Test {
  protected:
    static void check(bool worked) {
        if (!worked) {
            _exit(100);
        }
    }
    static void end_with(int signal) {
        const auto loop = Loop::create();
        check(loop.has_value());
        const auto ending = Ending::create(**loop);
        check(ending.has_value());
        check(raise(signal) == 0);
        _exit((*loop)->run());
    }
    [[noreturn]] static void hang(bool before_the_loop) {
        const auto loop = Loop::create();
        check(loop.has_value());
        const auto ending = Ending::create(**loop);
        check(ending.has_value());
        check(raise(SIGTERM) == 0);
        if (!before_the_loop) {
            (*loop)->run();
        }
        while (true) {
            pause();
        }
    }
};

TEST_F(EndingTest, TheLoopEndsInGoodOrder) {
    EXPECT_EXIT(end_with(SIGTERM), ExitedWithCode(0), "");
    EXPECT_EXIT(end_with(SIGINT), ExitedWithCode(0), "");
}

TEST_F(EndingTest, ByForceIfItHangs) {
    EXPECT_EXIT(hang(true), KilledBySignal(SIGTERM), "it hung");
}

TEST_F(EndingTest, ByForceIfClosingHangs) {
    EXPECT_EXIT(hang(false), KilledBySignal(SIGTERM), "it hung");
}

TEST_F(EndingTest, NothingIsLeftBehind) {
    const auto loop = Loop::create();
    ASSERT_TRUE(loop);
    for (int i = 0; i < 2; ++i) {
        const auto ending = Ending::create(**loop);
        ASSERT_TRUE(ending);
        raise(SIGINT);
        EXPECT_EQ((*loop)->run(), 0);
    }
    EXPECT_EQ(alarm(0), 0U);
    EXPECT_EQ(std::signal(SIGTERM, SIG_DFL), SIG_DFL);
}

} // namespace
} // namespace minnow::shell
