#include "lock/checker.hpp"

#include "fixture.hpp"

#include <csignal>
#include <fstream>
#include <string>
#include <vector>

namespace minnow::lock {
namespace {

using Outcome = Checker::Outcome;

class CheckerTest : public LoopTest {
  protected:
    void SetUp() override { std::signal(SIGPIPE, SIG_IGN); }

    Outcome run(const std::string &steps, const std::string &answer = "secret") {
        play(steps);
        outcomes.clear();
        reply = answer;
        const auto started = checker.start();
        EXPECT_TRUE(started) << started.error().message;
        until([&] { return !outcomes.empty(); });
        EXPECT_FALSE(checker.running());
        return outcomes.at(0);
    }
    // Children of this process, also those that nobody has waited for.
    static std::string children() {
        std::ifstream file("/proc/self/task/" + std::to_string(getpid()) + "/children");
        std::string result;
        std::getline(file, result);
        return result;
    }

    std::vector<Outcome> outcomes;
    std::vector<std::string> log;
    std::string reason;
    std::optional<std::string> reply;
    Checker checker{*loop,
                    MINNOW_FAKE,
                    {.asked =
                         [this](std::string_view question, bool hidden) {
                             log.push_back((hidden ? "hidden " : "visible ") +
                                           std::string(question));
                             if (reply) {
                                 EXPECT_TRUE(checker.answer(*reply));
                             }
                         },
                     .said =
                         [this](std::string_view text, bool error) {
                             log.push_back((error ? "error " : "info ") + std::string(text));
                         },
                     .ended =
                         [this](Outcome outcome, std::string_view why) {
                             outcomes.push_back(outcome);
                             reason = why;
                         }}};
};

TEST_F(CheckerTest, PassesOnTheWholeConversation) {
    EXPECT_EQ(run("iHello|eDark|hPassword: |read|expect secret|vCode|read|echo|y|exit 0"),
              Outcome::accepted);
    EXPECT_EQ(log, (std::vector<std::string>{"info Hello", "error Dark", "hidden Password: ",
                                             "visible Code", "info got secret"}));
    EXPECT_EQ(run("h?|read|expect secret|y|exit 0", "wrong"), Outcome::refused);
    EXPECT_EQ(run("fNo network|exit 1"), Outcome::failed);
    EXPECT_EQ(reason, "No network");
}

// Each of these must keep the screen locked.
TEST_F(CheckerTest, OnlyACleanYesCounts) {
    for (const char *steps : {
             "",                 // says nothing
             "exit 0",           // ends well, but says nothing
             "y|exit 1",         // says yes and ends badly
             "y|die",            // is killed after yes
             "die",              //
             "half|exit 0",      // half a yes
             "y|half|exit 0",    //
             "y|n|exit 0",       // changes its mind
             "n|y|exit 0",       //
             "y|y|exit 0",       //
             "y|iBut...|exit 0", // goes on talking
             "y|h?|exit 0",      //
             "Y|exit 0",         // not a message
             "zyes|exit 0",      //
             "huge|exit 0",      //
             "iyes|exit 0",      //
             "close|exit 0",     //
             "fyes|exit 0",      //
         }) {
        EXPECT_NE(run(steps), Outcome::accepted) << steps;
    }
    EXPECT_EQ(run("y|exit 0"), Outcome::accepted);
}

TEST_F(CheckerTest, ARefusalMayEndInAnyWay) {
    EXPECT_EQ(run("n|exit 0"), Outcome::refused);
    EXPECT_EQ(run("n|die"), Outcome::refused);
    EXPECT_EQ(run("die"), Outcome::failed);
    EXPECT_FALSE(reason.empty());
}

TEST_F(CheckerTest, FloodsAreStopped) {
    EXPECT_EQ(run("flood"), Outcome::failed);
    EXPECT_LT(log.size(), 200U);
}

TEST_F(CheckerTest, StopsWhatHangs) {
    play("hang");
    ASSERT_TRUE(checker.start());
    loop->turn(20ms);
    EXPECT_TRUE(checker.running());
    checker.stop();
    EXPECT_FALSE(checker.running());
    // A new attempt does not wait for the old one.
    EXPECT_EQ(run("y|exit 0"), Outcome::accepted);
    until([&] {
        loop->turn(1ms);
        return children().empty();
    });
    EXPECT_EQ(outcomes.size(), 1U) << "the stopped attempt is not reported";
}

TEST_F(CheckerTest, MayBeStoppedAndStartedFromItsEvents) {
    int asked = 0;
    std::vector<Outcome> ended;
    std::unique_ptr<Checker> other;
    other = std::make_unique<Checker>(
        *loop, MINNOW_FAKE,
        Checker::Events{.asked =
                            [&](std::string_view, bool) {
                                if (++asked == 1) {
                                    other->stop();
                                    EXPECT_TRUE(other->start());
                                } else {
                                    EXPECT_TRUE(other->answer(std::string_view("a")));
                                }
                            },
                        .said = {},
                        .ended =
                            [&](Outcome outcome, std::string_view) {
                                ended.push_back(outcome);
                                if (ended.size() == 1) {
                                    EXPECT_TRUE(other->start());
                                }
                            }});
    play("h?|read|n|exit 1");
    ASSERT_TRUE(other->start());
    until([&] { return ended.size() == 2; });
    EXPECT_EQ(asked, 3);
    other.reset();
    until([&] { return children().empty(); });
}

TEST_F(CheckerTest, AMissingProgramIsAnError) {
    Checker missing(*loop, "/nowhere/minnow-auth", {});
    const auto started = missing.start();
    ASSERT_FALSE(started);
    EXPECT_TRUE(started.error().message.contains("/nowhere/minnow-auth"));
    EXPECT_FALSE(missing.running());
    EXPECT_FALSE(missing.answer(std::string_view("a")));
}

TEST_F(CheckerTest, AnswersAreLimitedAndMayComeTooLate) {
    reply.reset();
    play("h?|die");
    ASSERT_TRUE(checker.start());
    until([&] { return !log.empty(); });
    EXPECT_FALSE(checker.answer(std::string(512, 'x')));
    until([&] { return !outcomes.empty(); });
    EXPECT_FALSE(checker.answer(std::string_view("a")));
    EXPECT_EQ(outcomes, std::vector{Outcome::failed});
}

TEST_F(CheckerTest, EndsItsProcessWithItself) {
    play("hang");
    {
        Checker inner(*loop, MINNOW_FAKE, {});
        ASSERT_TRUE(inner.start());
        EXPECT_FALSE(children().empty());
    }
    int status = 0;
    EXPECT_GT(wait(&status), 0);
    EXPECT_TRUE(WIFSIGNALED(status));
}

} // namespace
} // namespace minnow::lock
