#include "base/loop.hpp"

#include <csignal>
#include <deque>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <string>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>

namespace minnow {
namespace {

using namespace std::chrono_literals;

class LoopTest : public testing::Test {
  protected:
    // Runs the loop until the condition holds.
    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 10s;
        while (!condition()) {
            ASSERT_LT(Loop::Clock::now(), deadline);
            loop->turn(20ms);
        }
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
};

TEST_F(LoopTest, TimersRunInOrderAndNeverEarly) {
    std::string order;
    const auto start = Loop::Clock::now();
    Loop::Timer late(*loop, [&] {
        EXPECT_GE(Loop::Clock::now() - start, 30ms);
        order += "late ";
    });
    Loop::Timer early(*loop, [&] {
        EXPECT_GE(Loop::Clock::now() - start, 10ms);
        order += "early ";
    });
    Loop::Timer never(*loop, [&] { order += "never "; });
    late.start(30ms);
    early.start(10ms);
    never.start(5ms);
    never.stop();
    until([&] { return !late.running(); });
    EXPECT_EQ(order, "early late ");
}

TEST_F(LoopTest, StartingAgainMovesATimer) {
    int runs = 0;
    Loop::Timer timer(*loop, [&] { ++runs; });
    timer.start(1ms);
    const auto start = Loop::Clock::now();
    timer.start(40ms);
    until([&] { return runs > 0; });
    EXPECT_GE(Loop::Clock::now() - start, 40ms);
    loop->turn(5ms);
    EXPECT_EQ(runs, 1);
}

TEST_F(LoopTest, SkippedTimeCountsForEveryTimer) {
    std::string order;
    Loop::Timer late(*loop, [&] { order += "late "; });
    Loop::Timer early(*loop, [&] { order += "early "; });
    Loop::Timer never(*loop, [&] { order += "never "; });
    late.start(2h, 1h);
    early.start(1h);
    never.start(1000h);
    loop->skip(50min);
    loop->turn(0ms);
    EXPECT_EQ(order, "");
    loop->skip(3h);
    loop->turn();
    EXPECT_EQ(order, "early late ");
    never.stop();
    EXPECT_FALSE(never.running());
}

TEST_F(LoopTest, SlackLetsTimersShareAWakeup) {
    std::string order;
    Loop::Timer flexible(*loop, [&] { order += "flexible "; });
    Loop::Timer exact(*loop, [&] { order += "exact "; });
    flexible.start(5ms, 10s);
    exact.start(40ms);
    // One wakeup handles both.
    loop->turn();
    EXPECT_EQ(order, "flexible exact ");
}

TEST_F(LoopTest, ATimerCanDestroyItselfOrStartAgain) {
    auto once = std::make_unique<std::optional<Loop::Timer>>();
    bool gone = false;
    once->emplace(*loop, [&] {
        once->reset();
        gone = true;
    });
    (*once)->start(0ms);
    until([&] { return gone; });

    int runs = 0;
    std::optional<Loop::Timer> repeating;
    repeating.emplace(*loop, [&] {
        if (++runs < 3) {
            repeating->start(1ms);
        }
    });
    repeating->start(0ms);
    until([&] { return runs == 3; });
}

TEST_F(LoopTest, VeryManyTimersRunInOrder) {
    // Looking at all of them for each one would take minutes.
    constexpr int count = 200'000;
    std::deque<Loop::Timer> timers;
    int next = 0;
    bool in_order = true;
    for (int i = 0; i < count; ++i) {
        timers.emplace_back(*loop, [&, i] { in_order = in_order && next++ == i; });
        timers.back().start(1h);
    }
    for (auto &timer : timers) {
        timer.start(0ms);
    }
    until([&] { return next == count; });
    EXPECT_TRUE(in_order);
}

TEST_F(LoopTest, WatchesStopWhenDestroyedEvenDuringACall) {
    int ends[2][2];
    ASSERT_EQ(pipe(ends[0]), 0);
    ASSERT_EQ(pipe(ends[1]), 0);
    std::array<Loop::Watch, 2> watches;
    int calls = 0;
    for (int i = 0; i < 2; ++i) {
        auto watch = loop->watch(ends[i][0], EPOLLIN, [&](std::uint32_t events) {
            EXPECT_TRUE(events & EPOLLIN);
            ++calls;
            // Whichever comes first removes both.
            watches = {};
        });
        ASSERT_TRUE(watch);
        watches[static_cast<std::size_t>(i)] = std::move(*watch);
        ASSERT_EQ(write(ends[i][1], "x", 1), 1);
    }
    until([&] { return calls > 0; });
    loop->turn(1ms);
    EXPECT_EQ(calls, 1);
    for (const auto &pair : ends) {
        close(pair[0]);
        close(pair[1]);
    }
}

TEST_F(LoopTest, WatchingAFileThatCannotBeWatchedFails) {
    const auto watch = loop->watch(-1, EPOLLIN, [](std::uint32_t) {});
    ASSERT_FALSE(watch);
    EXPECT_EQ(watch.error().message, "Could not watch a file descriptor: Bad file descriptor");
}

TEST_F(LoopTest, DeferredWorkRunsBeforeSleeping) {
    std::string order;
    const auto hook = loop->on_prepare([&] { order += "prepare "; });
    loop->defer([&] {
        order += "first ";
        loop->defer([&] { order += "second "; });
    });
    loop->turn();
    EXPECT_EQ(order, "first prepare ");
    loop->turn(0ms);
    EXPECT_EQ(order, "first prepare second prepare ");
}

TEST_F(LoopTest, DeferredWorkRunsBeforeTimersOfTheSameEvent) {
    std::string order;
    Loop::Timer timer(*loop, [&] { order += "timer "; });
    const Fd event(eventfd(1, EFD_CLOEXEC | EFD_NONBLOCK));
    auto watch = loop->watch(event.get(), EPOLLIN, [&](std::uint32_t) {
        loop->defer([&] { order += "deferred "; });
        timer.start(0ms);
    });
    ASSERT_TRUE(watch);
    loop->turn();
    EXPECT_EQ(order, "deferred timer ");
}

TEST_F(LoopTest, TheNewestHookRunsFirst) {
    std::string order;
    const auto connection = loop->on_prepare([&] { order += "flush "; });
    const auto user = loop->on_prepare([&] { order += "draw "; });
    loop->turn(0ms);
    EXPECT_EQ(order, "draw flush ");
}

TEST_F(LoopTest, SaysWhenItSleeps) {
    std::string order;
    const auto hook = loop->on_prepare([&] { order += "prepare "; });
    Loop::Timer timer(*loop, [&] { order += "timer "; });
    loop->on_sleep([&](bool asleep) { order += asleep ? "asleep " : "awake "; });
    timer.start(1ms);
    loop->turn();
    EXPECT_EQ(order, "prepare asleep awake timer ");
}

TEST_F(LoopTest, QuitEndsRunWithItsCode) {
    loop->defer([&] { loop->quit(3); });
    EXPECT_EQ(loop->run(), 3);
    loop->defer([&] { loop->quit(); });
    EXPECT_EQ(loop->run(), 0);
}

TEST_F(LoopTest, WallTimersFollowTheClock) {
    std::optional<bool> result;
    const auto time = std::chrono::system_clock::now() + 30ms;
    auto timer = WallTimer::create(*loop, [&](bool changed) { result = changed; });
    ASSERT_TRUE(timer);
    ASSERT_TRUE((*timer)->start(time));
    until([&] { return result.has_value(); });
    if (!*result) {
        EXPECT_GE(std::chrono::system_clock::now(), time);
    }
    result.reset();
    ASSERT_TRUE((*timer)->start(std::chrono::system_clock::now() + 1ms));
    (*timer)->stop();
    loop->turn(20ms);
    EXPECT_FALSE(result);
}

TEST(WallTime, IsNeverBehindAtAFullSecond) {
    using std::chrono::system_clock;
    const auto next = std::chrono::ceil<std::chrono::seconds>(system_clock::now());
    std::this_thread::sleep_until(next - 5ms);
    while (system_clock::now() < next) {
    }
    EXPECT_GE(wall_time(), system_clock::to_time_t(next));
}

TEST_F(LoopTest, SignalsArriveThroughTheLoop) {
    int received = 0;
    const auto signals = Signals::create(*loop, {SIGUSR1}, [&](int signal) { received = signal; });
    ASSERT_TRUE(signals);
    ASSERT_EQ(raise(SIGUSR1), 0);
    EXPECT_EQ(received, 0);
    until([&] { return received != 0; });
    EXPECT_EQ(received, SIGUSR1);
}

} // namespace
} // namespace minnow
