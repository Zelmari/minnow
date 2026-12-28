#include "lock/unlocker.hpp"

#include "fixture.hpp"
#include "support/memory_search.hpp"

#include <algorithm>
#include <csignal>
#include <filesystem>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace minnow::lock {
namespace {

class UnlockerTest : public LoopTest {
  protected:
    void SetUp() override { std::signal(SIGPIPE, SIG_IGN); }

    void press(std::uint32_t symbol, std::string_view text = {}, bool repeated = false,
               wayland::Modifiers modifiers = {}) {
        unlocker->key({.pressed = true,
                       .repeated = repeated,
                       .symbol = symbol,
                       .shortcut = symbol,
                       .text = text,
                       .modifiers = modifiers});
        unlocker->key({.pressed = false, .symbol = symbol, .shortcut = symbol});
    }
    void type(std::string_view text) {
        while (!text.empty()) {
            std::size_t size = 1;
            while (size < text.size() && (static_cast<unsigned char>(text[size]) & 0xc0) == 0x80) {
                ++size;
            }
            press(0, text.substr(0, size));
            text.remove_prefix(size);
        }
    }
    void enter() { press(XKB_KEY_Return); }
    const Status &status() const { return unlocker->status(); }
    void until_checked() {
        until([&] { return !status().checking; });
    }

    int unlocked = 0;
    std::vector<Status> history;
    std::unique_ptr<Unlocker> make(Patience patience) {
        return std::make_unique<Unlocker>(
            *loop, MINNOW_FAKE,
            Unlocker::Events{.changed = [this] { history.push_back(unlocker->status()); },
                             .unlock = [this] { ++unlocked; }},
            patience);
    }
    std::unique_ptr<Unlocker> unlocker = make({.slow = 100ms, .too_slow = 400ms});
};

constexpr const char *usual = "hPassword: |read|expect secret|y|exit 0";

TEST_F(UnlockerTest, UnlocksWithTheRightPassword) {
    play(usual);
    type("secret");
    EXPECT_EQ(status().typed, 6U);
    enter();
    EXPECT_TRUE(status().checking);
    EXPECT_EQ(status().typed, 0U);
    until([&] { return unlocked > 0; });
    // Nothing happens afterwards.
    type("more");
    enter();
    loop->turn(50ms);
    EXPECT_EQ(unlocked, 1);
    EXPECT_EQ(status().typed, 0U);
}

TEST_F(UnlockerTest, SaysThatAPasswordIsWrongUntilTheNextIsTyped) {
    play(usual);
    type("Secret");
    enter();
    until_checked();
    EXPECT_EQ(status().problem, "Wrong password");
    EXPECT_EQ(unlocked, 0);
    type("s");
    EXPECT_EQ(status().problem, "");
    type("ecret");
    press(XKB_KEY_KP_Enter);
    until([&] { return unlocked > 0; });
}

TEST_F(UnlockerTest, EditsWholeCharacters) {
    play("hPassword: |read|expect Käs🧀e|y|exit 0");
    type("xx");
    press(XKB_KEY_BackSpace);
    press(XKB_KEY_BackSpace);
    press(XKB_KEY_BackSpace);
    EXPECT_EQ(status().typed, 0U);
    type("forget this");
    press(XKB_KEY_u, {}, false, {.control = true});
    EXPECT_EQ(status().typed, 0U);
    type("and this");
    press(XKB_KEY_BackSpace, {}, false, {.control = true});
    type("and this");
    press(XKB_KEY_Escape);
    type("Käs🧀ü");
    EXPECT_EQ(status().typed, 5U);
    press(XKB_KEY_BackSpace);
    EXPECT_EQ(status().typed, 4U);
    type("e");
    // Keys without text and held keys do nothing or their usual job.
    press(XKB_KEY_Left);
    press(XKB_KEY_Shift_L);
    enter();
    until([&] { return unlocked > 0; });
}

TEST_F(UnlockerTest, TakesNoMoreThanFits) {
    play("hPassword: |read|expect " + std::string(511, 'x') + "|y|exit 0");
    type(std::string(600, 'x'));
    EXPECT_EQ(status().typed, 511U);
    enter();
    until([&] { return unlocked > 0; });
}

TEST_F(UnlockerTest, EnterAloneDoesNotUseUpAnAttempt) {
    // Fails the test if it gets an empty password.
    play("hPassword: |read|expect secret|y|exit 0");
    enter();
    until_checked();
    EXPECT_EQ(status().problem, "");
    EXPECT_EQ(status().message, "");
    enter();
    enter();
    press(XKB_KEY_Return, {}, true);
    loop->turn(20ms);
    EXPECT_EQ(status().problem, "");
    type("secret");
    enter();
    until([&] { return unlocked > 0; });
}

TEST_F(UnlockerTest, AHeldEnterKeyDoesNothing) {
    play("fchecked|exit 1");
    type("a");
    press(XKB_KEY_Return, "", true);
    EXPECT_FALSE(status().checking);
    EXPECT_EQ(status().typed, 1U);
}

TEST_F(UnlockerTest, OtherQuestionsAreShown) {
    play("hPassword: |read|expect secret|vYour code: |read|expect 123|"
         "hTouch your key, then press Enter|read|expect |y|exit 0");
    type("secret");
    enter();
    until_checked();
    EXPECT_EQ(status().message, "Your code:");
    type("123");
    enter();
    EXPECT_EQ(status().message, "");
    until_checked();
    EXPECT_EQ(status().message, "Touch your key, then press Enter");
    enter();
    until([&] { return unlocked > 0; });
}

TEST_F(UnlockerTest, ThePasswordIsNotGivenToAVisibleQuestion) {
    play("vYour code: |read|expect 123|hPassword: |read|expect secret|y|exit 0");
    type("secret");
    enter();
    until_checked();
    EXPECT_EQ(status().message, "Your code:");
    type("123");
    enter();
    until([&] { return unlocked > 0; });
}

TEST_F(UnlockerTest, MessagesFromPamAreShown) {
    play("iPlace your finger on the reader |eNo match\n|iPlace your finger on the reader|"
         "iAgain|hPassword: |read|n|exit 1");
    enter();
    until_checked();
    EXPECT_EQ(status().message, "Place your finger on the reader\nAgain");
    EXPECT_EQ(status().problem, "No match");
    type("x");
    enter();
    until([&] { return !status().problem.empty(); });
    EXPECT_EQ(status().problem, "No match") << "says more than that something was wrong";

    play("iThe account is locked due to 3 failed logins.|i(10 minutes left to unlock)|n|exit 1");
    type("x");
    enter();
    until_checked();
    EXPECT_EQ(status().message,
              "The account is locked due to 3 failed logins.\n(10 minutes left to unlock)");
    EXPECT_EQ(status().problem, "Wrong password");

    // PAM asks for the password even if it will not accept it.
    play("iThe account is locked due to 3 failed logins.|i(10 minutes left to unlock)|"
         "hPassword: |read|n|exit 1");
    type("x");
    enter();
    until_checked();
    EXPECT_EQ(status().message,
              "The account is locked due to 3 failed logins.\n(10 minutes left to unlock)");
    EXPECT_EQ(status().problem, "Wrong password");
    play("hPassword: |read|n|exit 1");
    type("x");
    enter();
    until_checked();
    EXPECT_EQ(status().message, "") << "from the attempt before";

    play("i1|i2|i3|i4|i5|n|exit 1");
    type("x");
    enter();
    until_checked();
    EXPECT_EQ(status().message, "3\n4\n5");
}

TEST_F(UnlockerTest, TypingGoesOnDuringACheck) {
    play("hPassword: |read|expect secret|y|exit 0");
    type("wrong");
    enter();
    type("secret");
    enter(); // Both before the first answer.
    EXPECT_EQ(status().typed, 6U);
    until([&] { return unlocked > 0; });
    EXPECT_EQ(unlocked, 1);
}

TEST_F(UnlockerTest, AChangedPasswordIsNotCheckedByItself) {
    play("hPassword: |read|expect secret|y|exit 0");
    type("wrong");
    enter();
    type("secret");
    enter();
    press(XKB_KEY_BackSpace);
    until_checked();
    EXPECT_EQ(status().typed, 5U);
    EXPECT_EQ(status().problem, "Wrong password");
}

TEST_F(UnlockerTest, SaysWhenACheckTakesLongAndGivesUp) {
    play("hang");
    type("secret");
    const auto start = Loop::Clock::now();
    enter();
    until([&] { return !status().message.empty(); });
    EXPECT_GE(Loop::Clock::now() - start, 100ms);
    EXPECT_TRUE(status().message.contains("Escape"));
    EXPECT_TRUE(status().checking);
    until_checked();
    EXPECT_GE(Loop::Clock::now() - start, 400ms);
    EXPECT_TRUE(status().problem.contains("too long")) << status().problem;
    // The next attempt is as good as the first.
    play(usual);
    type("secret");
    enter();
    until([&] { return unlocked > 0; });
}

TEST_F(UnlockerTest, EscapeEndsAHangingCheck) {
    play("hang");
    type("secret");
    enter();
    press(XKB_KEY_Escape);
    EXPECT_FALSE(status().checking);
    EXPECT_EQ(status().problem, "");
    play(usual);
    type("secret");
    enter();
    until([&] { return unlocked > 0; });
}

// PAM makes everybody wait after a wrong password, and Escape must not change that.
TEST_F(UnlockerTest, EscapeDoesNotEndACheckThatHasThePassword) {
    unlocker = make({});
    const auto finished = testing::TempDir() + "minnow-finished-" + std::to_string(getpid());
    play("hPassword: |read|iWait|wait 60|touch " + finished + "|n|exit 1");
    type("wrong");
    enter();
    until([&] { return status().message == "Wait"; });
    press(XKB_KEY_Escape);
    EXPECT_EQ(status(), Status{});
    play(usual);
    type("secret");
    press(XKB_KEY_Escape); // Once more changes nothing.
    type("secret");
    EXPECT_FALSE(status().checking);
    enter();
    EXPECT_TRUE(status().checking);
    EXPECT_EQ(status().typed, 6U);
    until([&] { return unlocked > 0; });
    EXPECT_TRUE(std::filesystem::remove(finished));
    EXPECT_TRUE(std::ranges::none_of(history, [](const Status &shown) {
        return !shown.problem.empty();
    })) << "nobody wants to know about the first one";
}

TEST_F(UnlockerTest, AfterEscapeNothingUnlocks) {
    unlocker = make({});
    const auto finished = testing::TempDir() + "minnow-finished-" + std::to_string(getpid());
    play("hPassword: |read|iGot it|wait 20|y|touch " + finished + "|exit 0");
    type("secret");
    enter();
    until([&] { return status().message == "Got it"; });
    press(XKB_KEY_Escape);
    type("xx");
    enter();
    EXPECT_TRUE(status().checking);
    press(XKB_KEY_BackSpace); // Changed, so it is not checked by itself.
    EXPECT_FALSE(status().checking);
    until([&] { return std::filesystem::exists(finished); });
    for (int i = 0; i < 5; ++i) {
        loop->turn(20ms);
    }
    std::filesystem::remove(finished);
    EXPECT_EQ(unlocked, 0);
    EXPECT_FALSE(status().checking);
    EXPECT_EQ(status().typed, 1U);
}

TEST_F(UnlockerTest, WhatWasLeftDoesNotGoOnForever) {
    const auto got_it = testing::TempDir() + "minnow-got-it-" + std::to_string(getpid());
    // One says nothing more, and the other asks somebody who has gone.
    for (const std::string rest : {"hang", "wait 50|hAgain: |read|hang"}) {
        unlocked = 0;
        unlocker = make({.slow = 300ms, .too_slow = 60s});
        play("hPassword: |read|touch " + got_it + "|" + rest);
        type("wrong");
        enter();
        until([&] { return std::filesystem::exists(got_it); });
        std::filesystem::remove(got_it);
        press(XKB_KEY_Escape);
        play(usual);
        type("secret");
        enter();
        until([&] { return unlocked > 0; });
        EXPECT_EQ(unlocked, 1);
    }
}

TEST_F(UnlockerTest, EscapeEndsACheckWithoutAPassword) {
    unlocker = make({.slow = 60s, .too_slow = 90s});
    play(usual);
    type("wrong");
    enter();
    until_checked();
    play("iPlace your finger on the reader|hang");
    enter();
    until([&] { return !status().message.empty(); });
    press(XKB_KEY_Escape);
    play(usual);
    type("secret");
    enter(); // Need not wait for the finger.
    until([&] { return unlocked > 0; });
}

TEST_F(UnlockerTest, SaysWhenNothingCanBeChecked) {
    for (const auto &[steps, problem] : std::vector<std::pair<const char *, const char *>>{
             {"die", "The password could not be checked: minnow-auth ended unexpectedly"},
             {"y|die", "The password could not be checked: minnow-auth ended unexpectedly"},
             {"fNo such service|exit 1", "The password could not be checked: No such service"}}) {
        play(steps);
        type("secret");
        enter();
        until_checked();
        EXPECT_EQ(status().problem, problem);
        EXPECT_EQ(unlocked, 0);
    }
    Unlocker lost(*loop, "/nowhere/minnow-auth",
                  {.changed = [] {}, .unlock = [this] { ++unlocked; }});
    lost.key({.pressed = true, .symbol = XKB_KEY_a, .text = "a"});
    lost.key({.pressed = true, .symbol = XKB_KEY_Return});
    EXPECT_FALSE(lost.status().checking);
    EXPECT_TRUE(lost.status().problem.contains("/nowhere/minnow-auth"));
    EXPECT_EQ(unlocked, 0);
}

TEST_F(UnlockerTest, ShowsTheKeyboard) {
    unlocker->keyboard({.caps_lock = true, .layout = "German", .layouts = 2});
    EXPECT_TRUE(status().caps_lock);
    EXPECT_EQ(status().layout, "German");
    unlocker->keyboard({.caps_lock = true, .num_lock = true, .layout = "German", .layouts = 2});
    EXPECT_EQ(history.size(), 1U) << "nothing new to show";
}

// Only what is still needed may be in memory, and only in the protected page.
TEST_F(UnlockerTest, LeavesNoCopyOfThePassword) {
    if (!test::can_search_memory) {
        GTEST_SKIP() << "the address sanitizer has memory that cannot be read";
    }
    // Typed letter by letter from here, so that the test itself has no copy.
    const std::string backwards = "yromem-ruoy-ni-ton";
    const auto type_it = [&] {
        for (auto at = backwards.rbegin(); at != backwards.rend(); ++at) {
            press(0, std::string_view(&*at, 1));
        }
    };
    EXPECT_EQ(test::count_in_memory(backwards), 0);
    type_it();
    EXPECT_EQ(test::count_in_memory(backwards), 1);
    press(XKB_KEY_Escape);
    EXPECT_EQ(test::count_in_memory(backwards), 0);

    play("hPassword: |read|hang");
    type_it();
    enter();
    until([&] { return test::count_in_memory(backwards) == 0; });
    EXPECT_TRUE(status().checking);
}

} // namespace
} // namespace minnow::lock
