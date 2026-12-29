#include "service/polkit_helper.hpp"

#include "fake_polkit.hpp"

namespace minnow {
namespace {

using namespace std::chrono_literals;
using Outcome = PolkitHelper::Outcome;

class PolkitHelperTest : public testing::Test {
  protected:
    PolkitHelperTest() {
        std::string name = std::filesystem::temp_directory_path() / "minnow-helper-XXXXXX";
        folder = mkdtemp(name.data());
        helper = make();
    }
    ~PolkitHelperTest() override { std::filesystem::remove_all(folder); }

    std::unique_ptr<PolkitHelper> make() {
        return std::make_unique<PolkitHelper>(
            *loop,
            PolkitHelper::Paths{.socket = folder + "/socket", .programs = {folder + "/program"}},
            PolkitHelper::Events{.asked =
                                     [this](std::string question, bool hidden) {
                                         heard.push_back((hidden ? "hidden: " : "shown: ") +
                                                         question);
                                         if (on_event) {
                                             on_event();
                                         }
                                     },
                                 .said =
                                     [this](std::string text, bool error) {
                                         heard.push_back((error ? "error: " : "info: ") + text);
                                         if (on_event) {
                                             on_event();
                                         }
                                     },
                                 .ended =
                                     [this](Outcome result) {
                                         outcomes.push_back(result);
                                         if (on_event) {
                                             on_event();
                                         }
                                     }});
    }
    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            ASSERT_LT(Loop::Clock::now(), deadline) << "waited too long";
            loop->turn(20ms);
        }
    }
    void wait_for_end() {
        until([&] { return !outcomes.empty(); });
    }
    void write_program(const std::string &text) const {
        std::ofstream(folder + "/program") << "#!/bin/sh\n" << text;
        chmod((folder + "/program").c_str(), 0700);
    }
    Result<void> answer(std::string_view text) { return helper->answer(text); }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    std::string folder;
    std::vector<std::string> heard;
    std::vector<Outcome> outcomes;
    std::function<void()> on_event;
    std::unique_ptr<PolkitHelper> helper;
};

TEST_F(PolkitHelperTest, AsksAndAnswersThroughTheSocket) {
    test::FakeHelper fake(*loop, folder + "/socket");
    ASSERT_TRUE(helper->start("anna", "3-secret"));
    until([&] { return fake.lines.size() == 2; });
    EXPECT_EQ(fake.lines, (std::vector<std::string>{"anna", "3-secret"}));
    EXPECT_FALSE(answer("too early"));

    fake.say("PAM_TEXT_INFO Place your finger on the reader\nPAM_PROMPT_ECHO_OFF Password: \n");
    until([&] { return heard.size() == 2; });
    EXPECT_EQ(heard[0], "info: Place your finger on the reader");
    EXPECT_EQ(heard[1], "hidden: Password: ");
    EXPECT_TRUE(answer("open sesame"));
    EXPECT_FALSE(answer("twice"));
    until([&] { return fake.lines.size() == 3; });
    EXPECT_EQ(fake.lines[2], "open sesame");

    fake.say("PAM_PROMPT_ECHO_ON Code: \n");
    until([&] { return heard.size() == 3; });
    EXPECT_EQ(heard[2], "shown: Code: ");
    EXPECT_TRUE(answer(""));
    until([&] { return fake.lines.size() == 4; });
    EXPECT_EQ(fake.lines[3], "");
    EXPECT_TRUE(helper->running());
    fake.say("SUCCESS\n");
    wait_for_end();
    EXPECT_EQ(outcomes, std::vector{Outcome::accepted});
    EXPECT_FALSE(helper->running());
}

TEST_F(PolkitHelperTest, StartsTheProgramOfOlderVersions) {
    // It gets no files of ours, not even careless ones.
    const Fd careless(dup(STDERR_FILENO));
    write_program("read -r cookie\n"
                  "for file in /proc/$$/fd/*; do\n"
                  "  [ $file -ef /proc/$$/fd/2 ] && [ ${file##*/} -gt 2 ] && cookie=leak\n"
                  "done\n"
                  "echo \"PAM_TEXT_INFO $1 $cookie\"\n"
                  "echo 'PAM_PROMPT_ECHO_OFF Password: '\n"
                  "read -r answer\n"
                  "[ \"$answer\" = right ] && echo SUCCESS || echo FAILURE\n");
    for (const auto *text : {"right", "wrong"}) {
        heard.clear();
        outcomes.clear();
        ASSERT_TRUE(helper->start("anna", "3-secret"));
        until([&] { return heard.size() == 2; });
        EXPECT_EQ(heard[0], "info: anna 3-secret");
        EXPECT_TRUE(answer(text));
        wait_for_end();
        EXPECT_EQ(outcomes[0], text == std::string("right") ? Outcome::accepted : Outcome::refused);
    }
}

TEST_F(PolkitHelperTest, StopsTheProgram) {
    write_program("echo \"PAM_TEXT_INFO $$\"\nexec sleep 1000\n");
    ASSERT_TRUE(helper->start("anna", "3-secret"));
    until([&] { return !heard.empty(); });
    const pid_t pid = std::stoi(heard[0].substr(6));
    EXPECT_EQ(kill(pid, 0), 0);
    helper->stop();
    until([&] { return kill(pid, 0) != 0; });
    EXPECT_TRUE(outcomes.empty());

    heard.clear();
    ASSERT_TRUE(helper->start("anna", "3-secret"));
    until([&] { return !heard.empty(); });
    const pid_t second = std::stoi(heard[0].substr(6));
    helper.reset();
    EXPECT_NE(kill(second, 0), 0);
}

TEST_F(PolkitHelperTest, SaysWhyNothingCanBeChecked) {
    const auto missing = helper->start("anna", "3-secret");
    ASSERT_FALSE(missing);
    EXPECT_TRUE(missing.error().message.contains("No such file")) << missing.error().message;
    EXPECT_FALSE(helper->running());
    test::FakeHelper fake(*loop, folder + "/socket");
    EXPECT_FALSE(helper->start("", "cookie"));
    EXPECT_FALSE(helper->start("anna", ""));
    EXPECT_FALSE(helper->start("anna\nroot", "cookie"));
    EXPECT_FALSE(helper->start("anna", "cookie\nmore"));
}

TEST_F(PolkitHelperTest, NoticesHelpersThatMakeNoSense) {
    test::FakeHelper fake(*loop, folder + "/socket");
    const auto after = [&](const std::string &text, bool vanish) {
        outcomes.clear();
        fake.lines.clear();
        EXPECT_TRUE(helper->start("anna", "3-secret"));
        until([&] { return fake.lines.size() == 2; });
        fake.say(text);
        if (vanish) {
            fake.vanish();
        }
        wait_for_end();
        return outcomes.at(0);
    };
    EXPECT_EQ(after("", true), Outcome::failed);
    EXPECT_EQ(after("SUCCESS", true), Outcome::failed) << "only half a line";
    EXPECT_EQ(after("PAM_PROMPT_ECHO_OFF Password: \n", true), Outcome::failed);
    EXPECT_EQ(after("HELLO\n", false), Outcome::failed);
    EXPECT_EQ(after("\n", false), Outcome::failed);
    EXPECT_EQ(after("SUCCESS really\n", false), Outcome::failed);
    EXPECT_EQ(after(std::string(100'000, 'x'), false), Outcome::failed) << "endless line";
    EXPECT_EQ(after("FAILURE\nSUCCESS\n", false), Outcome::refused) << "the first word counts";
    EXPECT_EQ(outcomes.size(), 1U);
}

TEST_F(PolkitHelperTest, UnderstandsEscapedText) {
    test::FakeHelper fake(*loop, folder + "/socket");
    ASSERT_TRUE(helper->start("anna", "3-secret"));
    until([&] { return fake.lines.size() == 2; });
    fake.say("PAM_ERROR_MSG Pa\\303\\237wort \\\"x\\\" \\\\ a\\nb\\tc\n"
             "PAM_TEXT_INFO \\377\\\nPAM_TEXT_INFO\nPAM_TEXT_INFO \\7\\1011\n");
    until([&] { return heard.size() == 4; });
    EXPECT_EQ(heard[0], "error: Paßwort \"x\" \\ a b c");
    EXPECT_EQ(heard[1], "info: \xef\xbf\xbd\\");
    EXPECT_EQ(heard[2], "info: ");
    EXPECT_EQ(heard[3], "info:  A1");
}

TEST_F(PolkitHelperTest, RefusesAnswersThatPamWouldSplit) {
    test::FakeHelper fake(*loop, folder + "/socket");
    ASSERT_TRUE(helper->start("anna", "3-secret"));
    until([&] { return fake.lines.size() == 2; });
    fake.say("PAM_PROMPT_ECHO_OFF Password: \n");
    until([&] { return !heard.empty(); });
    EXPECT_FALSE(answer("one\ntwo"));
    EXPECT_FALSE(answer(std::string_view("one\0two", 7)));
    EXPECT_FALSE(answer(std::string(PolkitHelper::longest_answer + 1, 'x')));
    // It can still be answered properly.
    const std::string longest(PolkitHelper::longest_answer, 'x');
    EXPECT_TRUE(answer(longest));
    until([&] { return fake.lines.size() == 3; });
    EXPECT_EQ(fake.lines[2], longest);
}

// Every event may stop, restart or destroy the helper that reports it.
TEST_F(PolkitHelperTest, MayGoWhileItReports) {
    test::FakeHelper fake(*loop, folder + "/socket");
    const std::string all = "PAM_TEXT_INFO a\nPAM_PROMPT_ECHO_OFF b\nFAILURE\n";
    for (std::size_t at = 1; at <= 3; ++at) {
        for (const bool destroy : {false, true}) {
            on_event = nullptr;
            helper = make();
            heard.clear();
            outcomes.clear();
            fake.lines.clear();
            ASSERT_TRUE(helper->start("anna", "3-secret"));
            until([&] { return fake.lines.size() == 2; });
            on_event = [&] {
                if (heard.size() + outcomes.size() == at) {
                    destroy ? helper.reset() : helper->stop();
                }
            };
            fake.say(all);
            until([&] { return heard.size() + outcomes.size() >= at; });
            loop->turn(1ms);
            EXPECT_EQ(heard.size() + outcomes.size(), at);
        }
    }
    // Starting again from inside.
    on_event = nullptr;
    helper = make();
    outcomes.clear();
    fake.lines.clear();
    const int before = fake.attempts;
    ASSERT_TRUE(helper->start("anna", "first"));
    until([&] { return fake.lines.size() == 2; });
    on_event = [&] {
        on_event = nullptr;
        EXPECT_TRUE(helper->start("anna", "second"));
    };
    fake.say("FAILURE\nSUCCESS\n");
    until([&] { return fake.attempts == before + 2 && fake.lines.size() == 2; });
    EXPECT_EQ(fake.lines[1], "second");
    EXPECT_EQ(outcomes, std::vector{Outcome::refused});
}

} // namespace
} // namespace minnow
