#include "service/admin.hpp"

#include "base/files.hpp"
#include "base/limits.hpp"
#include "fake_polkit.hpp"

#include <algorithm>
#include <array>
#include <csignal>
#include <fcntl.h>
#include <pwd.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace minnow {
namespace {

using test::FakeHelper;
using test::FakePolkit;
using namespace std::chrono_literals;

class AdminTest : public test::BusTest {
  protected:
    AdminTest()
        : own_name(getpwuid(getuid())->pw_name),
          admin(bus, {.helper = {.socket = daemon.folder() + "/helper", .programs = {}},
                      .session = "c7"}) {}

    void show() {
        effects.add<Watch>(runs, [this] {
            const auto &prompts = admin.prompts();
            prompt = prompts.empty() ? std::nullopt : std::optional(prompts.front());
        });
    }
    void start() {
        show();
        until([&] { return admin.status().ready(); });
    }
    void ask(const FakePolkit::Request &request) {
        polkit->ask(request);
        until([&] { return prompt.has_value(); });
    }
    void helper_ready() {
        until([&] { return helper.lines.size() == 2; });
    }
    // In the middle of an attempt.
    void question_again(const std::string &text) {
        helper.say(text);
        until([&] { return prompt && prompt->question; });
    }
    // Lets the helper ask, and waits until the user can see it.
    void question(const std::string &text = "PAM_PROMPT_ECHO_OFF Password: \n") {
        helper_ready();
        helper.say(text);
        until([&] { return prompt && prompt->question; });
    }
    // Answers, and waits until the helper has the answer.
    void submit(std::string_view text) {
        const bool asked = prompt->question.has_value();
        const int before = helper.attempts;
        EXPECT_TRUE(answer(text));
        if (!asked) {
            until([&] { return helper.attempts == before + 1; });
            helper_ready();
            helper.say(password_question);
        }
        until([&] { return helper.lines.size() >= 3 && helper.lines.back() == text; });
    }
    Result<void> answer(std::string_view text) {
        return admin.answer(prompt ? prompt->id : "", text, false);
    }
    const std::string &outcome(const std::string &cookie = "cookie") {
        until([&] { return !polkit->outcomes[cookie].empty(); });
        return polkit->outcomes[cookie];
    }

    const std::string own_name;
    std::optional<FakePolkit> polkit{std::in_place, *loop, daemon.address()};
    FakeHelper helper{*loop, daemon.folder() + "/helper"};
    Admin admin;
    std::optional<AdminPrompt> prompt;
    int runs = 0;
    static constexpr const char *password_question = "PAM_PROMPT_ECHO_OFF Password: \n";
    static constexpr const char *cancelled = "org.freedesktop.PolicyKit1.Error.Cancelled";
    static constexpr const char *failed = "org.freedesktop.PolicyKit1.Error.Failed";
};

TEST_F(AdminTest, IsTheAgentOnlyWhileAConfigShowsPrompts) {
    // Only looking whether there are prompts takes nothing away from others.
    int looks = 0;
    effects.add<Watch>(looks, [this] {
        admin.status().ready();
        admin.status().taken();
        admin.status().waiting();
        admin.status().asks_at_once();
    });
    settle();
    EXPECT_EQ(polkit->requests, 0);
    show();
    until([&] { return admin.status().ready(); });
    EXPECT_EQ(polkit->requests, 1);
    EXPECT_EQ(polkit->session, "c7");
    EXPECT_FALSE(polkit->locale.empty());
    settle();
    EXPECT_EQ(polkit->requests, 1) << "its own registration is a change too";

    effects.clear();
    until([&] { return polkit->agent.empty(); });
    EXPECT_FALSE(admin.status().ready());
    show();
    until([&] { return admin.status().ready(); });
    EXPECT_EQ(polkit->requests, 2);
}

TEST_F(AdminTest, TakesOverFromOtherAgents) {
    polkit->taken = true;
    show();
    until([&] { return admin.status().taken(); });
    EXPECT_FALSE(admin.status().ready());
    polkit->tell();
    until([&] { return polkit->requests == 2; });
    settle();
    EXPECT_EQ(polkit->requests, 2);
    polkit->taken = false;
    polkit->tell();
    until([&] { return admin.status().ready(); });
    EXPECT_FALSE(admin.status().taken());
}

TEST_F(AdminTest, SurvivesARestartOfPolkit) {
    admin.set_asks_at_once(true);
    start();
    ask({});
    question();
    polkit.reset();
    until([&] { return !prompt; });
    EXPECT_FALSE(admin.status().ready());
    until([&] { return !helper.listening; });
    polkit.emplace(*loop, daemon.address());
    until([&] { return admin.status().ready(); });
    ask({});
    EXPECT_EQ(prompt->message, "Authentication is needed");
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
}

TEST_F(AdminTest, StartsPolkitForPromptsOnly) {
    polkit.reset();
    if (test::Daemon::wants_broker()) {
        GTEST_SKIP() << "the broker cannot start programs here";
    }
    const auto proof = add_lazy_service("org.freedesktop.PolicyKit1");
    int looks = 0;
    effects.add<Watch>(looks, [this] {
        admin.status().ready();
        admin.status().taken();
        admin.status().waiting();
        admin.status().asks_at_once();
    });
    settle();
    EXPECT_FALSE(std::filesystem::exists(proof));
    show();
    until([&] { return std::filesystem::exists(proof); });
}

// PAM counts a conversation that ends without an answer as a failed login.
TEST_F(AdminTest, TalksToPamOnlyForAnAnswer) {
    start();
    // The user closes it, after looking at another user.
    ask({.users = {0, getuid()}});
    settle();
    EXPECT_TRUE(prompt->hidden);
    EXPECT_FALSE(prompt->question);
    EXPECT_EQ(wakeups(300ms), 0) << "while it waits for the user";
    EXPECT_TRUE(admin.pick_user(prompt->id, "root"));
    EXPECT_TRUE(admin.pick_user(prompt->id, own_name));
    settle();
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
    until([&] { return !prompt; });
    // The program ends.
    ask({});
    polkit->cancel("cookie");
    EXPECT_EQ(outcome(), cancelled);
    until([&] { return !prompt; });
    // Answers that are refused start nothing either.
    ask({});
    EXPECT_FALSE(admin.answer(prompt->id, std::string_view("known"), true));
    EXPECT_FALSE(answer("two\nlines"));
    EXPECT_FALSE(prompt->checking);
    // The bus and polkit go.
    polkit.reset();
    until([&] { return !prompt; });
    polkit.emplace(*loop, daemon.address());
    until([&] { return admin.status().ready(); });
    // The config goes, as in a reload or at the end.
    ask({});
    effects.clear();
    EXPECT_EQ(outcome(), cancelled);
    settle();
    EXPECT_EQ(helper.attempts, 0);
}

TEST_F(AdminTest, ANewAttemptWaitsForAnAnswer) {
    start();
    ask({.users = {getuid(), 0}});
    submit("wrong");
    helper.say("FAILURE\n");
    until([&] { return prompt->rejected == 1; });
    settle();
    EXPECT_EQ(helper.attempts, 1);
    EXPECT_FALSE(prompt->checking);
    EXPECT_FALSE(prompt->question);
    // The first password does not come back for another user.
    EXPECT_TRUE(admin.pick_user(prompt->id, "root"));
    settle();
    EXPECT_EQ(helper.attempts, 1);
    submit("next");
    EXPECT_EQ(helper.attempts, 2);
    EXPECT_EQ(helper.lines, (std::vector<std::string>{"root", "cookie", "next"}));
    // Picking someone else while it is checked ends that attempt, and starts none.
    EXPECT_TRUE(admin.pick_user(prompt->id, own_name));
    // The copy in `prompt` changes only with the next effects.
    EXPECT_FALSE(admin.prompts().front().checking);
    until([&] { return !helper.listening; });
    settle();
    EXPECT_EQ(helper.attempts, 2);
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
}

TEST_F(AdminTest, AsksAtOnceIfTheConfigWantsIt) {
    int looks = 0;
    bool at_once = false;
    effects.add<Watch>(looks, [&] { at_once = admin.status().asks_at_once(); });
    admin.set_asks_at_once(true);
    until([&] { return at_once; });
    start();
    ask({.users = {getuid(), 0}});
    question("PAM_TEXT_INFO Place your finger\nPAM_PROMPT_ECHO_OFF Password: \n");
    EXPECT_EQ(prompt->info, "Place your finger");
    EXPECT_TRUE(admin.pick_user(prompt->id, "root"));
    until([&] { return helper.attempts == 2 && helper.lines.size() == 2; });
    EXPECT_EQ(helper.lines[0], "root");
    helper.say("SUCCESS\n");
    EXPECT_EQ(outcome(), "yes") << "the finger was enough";
    until([&] { return !prompt; });
    admin.set_asks_at_once(false);
    ask({});
    settle();
    EXPECT_EQ(helper.attempts, 2);
}

// The password must not end up in a question for a name or a code.
TEST_F(AdminTest, APasswordWaitsForAHiddenQuestion) {
    start();
    ask({});
    EXPECT_TRUE(answer("password"));
    question("PAM_PROMPT_ECHO_ON Code: \n");
    EXPECT_FALSE(prompt->hidden);
    EXPECT_FALSE(prompt->checking);
    settle();
    EXPECT_EQ(helper.lines.size(), 2U);
    EXPECT_TRUE(admin.answer(prompt->id, std::string_view("123"), true));
    until([&] { return helper.lines.size() == 3; });
    EXPECT_EQ(helper.lines.back(), "123");
    helper.say(password_question);
    until([&] { return helper.lines.size() == 4; });
    EXPECT_EQ(helper.lines.back(), "password");
    // It is used only once.
    question_again("PAM_PROMPT_ECHO_OFF PIN: \n");
    EXPECT_EQ(helper.lines.size(), 4U);
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
}

TEST_F(AdminTest, ForgetsAPasswordThatNobodyAskedFor) {
    start();
    ask({});
    EXPECT_TRUE(answer("first"));
    helper_ready();
    helper.say("PAM_ERROR_MSG Not today\nFAILURE\n");
    until([&] { return prompt->problem.has_value(); });
    EXPECT_EQ(prompt->problem, AdminProblem::rejected);
    EXPECT_EQ(prompt->rejected, 0) << "nobody looked at the password";
    submit("second");
    EXPECT_EQ(helper.lines.back(), "second");
    helper.say("SUCCESS\n");
    EXPECT_EQ(outcome(), "yes");
}

TEST_F(AdminTest, KeepsAllLinesOfAnAttempt) {
    start();
    ask({});
    EXPECT_TRUE(answer("password"));
    helper_ready();
    helper.say("PAM_TEXT_INFO The account is locked due to 3 failed logins.\n"
               "PAM_TEXT_INFO (10 minutes left to unlock)\nPAM_PROMPT_ECHO_OFF Password: \n");
    until([&] { return helper.lines.size() == 3; });
    helper.say("PAM_ERROR_MSG Try later\nFAILURE\n");
    until([&] { return prompt->problem.has_value(); });
    EXPECT_EQ(prompt->info, "The account is locked due to 3 failed logins.\n"
                            "(10 minutes left to unlock)\nTry later");
    // The next attempt starts anew.
    EXPECT_TRUE(answer("password"));
    until([&] { return prompt->info.empty(); });
    // Of too many lines, the last ones stay.
    until([&] { return helper.attempts == 2 && helper.lines.size() == 2; });
    for (int i = 0; i < 6; ++i) {
        helper.say("PAM_TEXT_INFO " + std::string(1000, static_cast<char>('a' + i)) + "\n");
    }
    until([&] { return prompt->info.contains('f'); });
    EXPECT_LE(prompt->info.size(), limits::text);
    EXPECT_FALSE(prompt->info.contains('a'));
    EXPECT_TRUE(prompt->info.starts_with('c'));
    admin.cancel(prompt->id);
}

// A program of the same user can hide its path and pick its name.
TEST_F(AdminTest, AHiddenProgramCannotPickItsName) {
    std::array<int, 2> ends{};
    ASSERT_EQ(pipe2(ends.data(), O_CLOEXEC), 0);
    const pid_t child = fork();
    if (child == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        prctl(PR_SET_NAME, "pacman");
        prctl(PR_SET_DUMPABLE, 0);
        static_cast<void>(write(ends[1], "x", 1));
        pause();
        _exit(0);
    }
    char byte = 0;
    ASSERT_EQ(read(ends[0], &byte, 1), 1);
    start();
    ask({.pid = std::to_string(child)});
    EXPECT_EQ(prompt->program, "");
    EXPECT_EQ(prompt->path, "");
    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
    close(ends[0]);
    close(ends[1]);
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
    until([&] { return !prompt; });
    // The name is all there is for programs of other users.
    ask({.pid = "1"});
    std::string name = read_file("/proc/1/comm").value_or("");
    name.resize(std::min(name.find('\n'), name.size()));
    EXPECT_EQ(prompt->program, name);
    EXPECT_EQ(prompt->path, "");
}

TEST_F(AdminTest, TextsCannotChangeTheirDirection) {
    start();
    ask({.message = "a\u202eb\u2066c\u2028d", .command = "/bin/\u202els"});
    EXPECT_EQ(prompt->message, "a\ufffdb\ufffdc d");
    EXPECT_EQ(prompt->command, "/bin/\ufffdls");
}

TEST_F(AdminTest, ShowsWhoAsksAndForWhat) {
    admin.set_asks_at_once(true);
    start();
    ask({.message = "Run\nthis?", .pid = std::to_string(getpid()), .command = "/usr/bin/ls /root"});
    EXPECT_EQ(prompt->message, "Run this?");
    EXPECT_EQ(prompt->action, "org.example.act");
    EXPECT_EQ(prompt->icon, "an-icon");
    EXPECT_EQ(prompt->path, std::filesystem::read_symlink("/proc/self/exe"));
    EXPECT_EQ(prompt->program, "test-admin");
    EXPECT_EQ(prompt->command, "/usr/bin/ls /root");
    EXPECT_EQ(prompt->user, own_name);
    EXPECT_FALSE(prompt->question);
    question("PAM_TEXT_INFO Hello\nPAM_PROMPT_ECHO_OFF Password: \n");
    EXPECT_EQ(prompt->question, "Password: ");
    EXPECT_EQ(prompt->info, "Hello");
    EXPECT_TRUE(prompt->hidden);
    EXPECT_EQ(helper.lines, (std::vector<std::string>{own_name, "cookie"}));
    settle();
    EXPECT_EQ(wakeups(500ms), 0) << "while it waits for the user";
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
}

TEST_F(AdminTest, ChecksPasswordsUntilOneIsRight) {
    admin.set_asks_at_once(true);
    start();
    ask({});
    question();
    EXPECT_TRUE(answer("wrong"));
    until([&] { return prompt->checking; });
    EXPECT_FALSE(prompt->question);
    // Someone who presses Enter twice does not use up two attempts.
    EXPECT_TRUE(answer("wrong"));
    until([&] { return helper.lines.size() == 3; });
    helper.say("PAM_ERROR_MSG Two more\nFAILURE\n");
    until([&] { return prompt->problem.has_value(); });
    EXPECT_EQ(prompt->problem, AdminProblem::rejected);
    EXPECT_EQ(prompt->rejected, 1);
    EXPECT_EQ(prompt->info, "Two more");
    EXPECT_FALSE(prompt->checking);

    question();
    EXPECT_EQ(helper.attempts, 2);
    EXPECT_EQ(helper.lines.size(), 2U);
    EXPECT_EQ(prompt->problem, AdminProblem::rejected) << "still worth showing";
    EXPECT_TRUE(answer("right"));
    until([&] { return helper.lines.size() == 3; });
    EXPECT_EQ(helper.lines[2], "right");
    EXPECT_FALSE(prompt->problem);
    EXPECT_TRUE(polkit->outcomes["cookie"].empty());
    helper.say("SUCCESS\n");
    EXPECT_EQ(outcome(), "yes");
    until([&] { return !prompt; });
}

TEST_F(AdminTest, KeepsAnAnswerThatComesBeforeTheQuestion) {
    start();
    for (const std::string text : {"quick", ""}) {
        ask({});
        EXPECT_TRUE(answer(text));
        helper_ready();
        EXPECT_TRUE(answer("another"));
        until([&] { return prompt->checking; });
        helper.say("PAM_PROMPT_ECHO_OFF Password: \n");
        until([&] { return helper.lines.size() == 3; });
        EXPECT_EQ(helper.lines[2], text);
        EXPECT_TRUE(prompt->checking);
        // It is used only once.
        question_again("PAM_PROMPT_ECHO_OFF PIN: \n");
        EXPECT_FALSE(prompt->checking);
        EXPECT_EQ(helper.lines.size(), 3U);
        helper.lines.clear();
        helper.say("SUCCESS\n");
        EXPECT_EQ(outcome(), "yes");
        until([&] { return !prompt; });
    }
}

// Closing the helper before PAM has the password would count as a failed login, even
// for the right one. polkit grants nothing after a cancel anyway.
TEST_F(AdminTest, ACancelRightAfterEnterLetsPamHaveThePassword) {
    start();
    ask({});
    EXPECT_TRUE(answer("password"));
    helper_ready();
    admin.cancel(prompt->id);
    EXPECT_TRUE(admin.answer(prompt->id, std::string_view("another"), false));
    EXPECT_TRUE(admin.pick_user(prompt->id, own_name));
    settle();
    EXPECT_EQ(polkit->outcomes["cookie"], "") << "it waits for the question";
    EXPECT_TRUE(helper.listening);
    helper.say(password_question);
    EXPECT_EQ(outcome(), cancelled);
    until([&] { return !prompt && !helper.listening; });
    EXPECT_EQ(helper.lines, (std::vector<std::string>{own_name, "cookie", "password"}));

    // Anything else ends it at once, without the password.
    const std::pair<std::string, std::string> others[] = {
        {"info", "PAM_TEXT_INFO Place your finger\n"},
        {"visible", "PAM_PROMPT_ECHO_ON Name: \n"},
        {"failure", "FAILURE\n"},
        {"success", "SUCCESS\n"}};
    for (const auto &[cookie, said] : others) {
        SCOPED_TRACE(cookie);
        const int before = helper.attempts;
        ask({.cookie = cookie});
        EXPECT_TRUE(answer("password"));
        until([&] { return helper.attempts > before; });
        helper_ready();
        admin.cancel(prompt->id);
        helper.say(said);
        EXPECT_EQ(outcome(cookie), cancelled);
        until([&] { return !prompt && !helper.listening; });
        EXPECT_EQ(helper.lines.size(), 2U);
    }

    // A second cancel does not wait.
    const int before = helper.attempts;
    ask({.cookie = "twice"});
    EXPECT_TRUE(answer("password"));
    until([&] { return helper.attempts > before; });
    helper_ready();
    admin.cancel(prompt->id);
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome("twice"), cancelled);
    until([&] { return !prompt && !helper.listening; });
    EXPECT_EQ(helper.lines.size(), 2U);
}

TEST_F(AdminTest, RefusesPasswordsThatTheConfigKnows) {
    start();
    ask({});
    const std::string text = "in the config";
    EXPECT_FALSE(admin.answer(prompt->id, text, true));
    submit("fine");
    question_again(password_question);
    EXPECT_FALSE(admin.answer(prompt->id, text, true));
    EXPECT_FALSE(answer("two\nlines"));
    // A code from a phone is no secret for long, and is shown while it is typed.
    helper.say("PAM_PROMPT_ECHO_ON Code: \n");
    until([&] { return !prompt->hidden; });
    EXPECT_TRUE(admin.answer(prompt->id, text, true));
    until([&] { return helper.lines.size() == 4; });
    helper.say("SUCCESS\n");
    EXPECT_EQ(outcome(), "yes");
}

TEST_F(AdminTest, LetsTheUserTryAgainWhenTheHelperFails) {
    start();
    admin.set_asks_at_once(true);
    ask({});
    // It fails before it asks. Trying by itself would never end.
    until([&] { return helper.lines.size() == 2; });
    helper.say("PAM_ERROR_MSG The account is locked\n");
    helper.vanish();
    until([&] { return prompt->problem.has_value(); });
    EXPECT_EQ(prompt->problem, AdminProblem::failed);
    EXPECT_EQ(prompt->info, "The account is locked");
    EXPECT_EQ(prompt->rejected, 0);
    settle();
    EXPECT_EQ(helper.attempts, 1);
    EXPECT_TRUE(polkit->outcomes["cookie"].empty());

    // The next answer does, and is not lost.
    helper.lines.clear();
    EXPECT_TRUE(answer("again"));
    until([&] { return helper.attempts == 2 && helper.lines.size() == 2; });
    helper.say("PAM_PROMPT_ECHO_OFF Password: \n");
    until([&] { return helper.lines.size() == 3; });
    EXPECT_EQ(helper.lines[2], "again");
    helper.say("SUCCESS\n");
    EXPECT_EQ(outcome(), "yes");
}

TEST_F(AdminTest, SaysWhenThereIsNoHelper) {
    start();
    unlink((daemon.folder() + "/helper").c_str());
    ask({});
    for (int i = 0; i < 2; ++i) {
        EXPECT_FALSE(prompt->checking);
        EXPECT_TRUE(answer("password"));
        until([&] { return prompt->problem.has_value(); });
        EXPECT_EQ(prompt->problem, AdminProblem::failed);
        EXPECT_TRUE(prompt->info.contains("polkit's helper")) << prompt->info;
        prompt->problem.reset();
    }
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
}

TEST_F(AdminTest, LetsTheUserPickAnotherUser) {
    admin.set_asks_at_once(true);
    start();
    // Unknown users cannot give a password, and nobody is listed twice.
    ask({.users = {0, 0, 4'000'000'000U}});
    EXPECT_EQ(prompt->users, std::vector<std::string>{"root"});
    EXPECT_EQ(prompt->user, "root") << "the only one";
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
    until([&] { return !prompt; });

    ask({.users = {0, getuid()}});
    EXPECT_EQ(prompt->user, own_name) << "oneself comes first";
    question();
    EXPECT_FALSE(admin.pick_user(prompt->id, "nobody"));
    EXPECT_TRUE(admin.pick_user(prompt->id, own_name));
    EXPECT_TRUE(prompt->question);
    helper.lines.clear();
    const int before = helper.attempts;
    EXPECT_TRUE(admin.pick_user(prompt->id, "root"));
    until([&] { return helper.attempts == before + 1 && helper.lines.size() == 2; });
    EXPECT_EQ(helper.lines[0], "root");
    EXPECT_EQ(prompt->user, "root");
    EXPECT_FALSE(prompt->question);
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
}

TEST_F(AdminTest, ShowsOneRequestAfterTheOther) {
    admin.set_asks_at_once(true);
    start();
    ask({.cookie = "1"});
    question();
    const auto first = prompt->id;
    for (const auto *cookie : {"2", "3", "4"}) {
        polkit->ask({.cookie = cookie, .message = cookie});
    }
    until([&] { return admin.status().waiting() == 3; });
    EXPECT_EQ(prompt->id, first);
    EXPECT_TRUE(prompt->question) << "others do not disturb it";

    // The program that waits second ends.
    polkit->cancel("2");
    EXPECT_EQ(outcome("2"), cancelled);
    EXPECT_EQ(prompt->id, first);
    EXPECT_TRUE(helper.listening);
    // The one on screen ends.
    polkit->cancel("1");
    EXPECT_EQ(outcome("1"), cancelled);
    until([&] { return prompt && prompt->message == "3"; });
    EXPECT_NE(prompt->id, first);
    EXPECT_FALSE(prompt->question);
    // A late click on the old one does nothing to this one.
    admin.cancel(first);
    EXPECT_TRUE(admin.answer(first, std::string_view("late"), false));
    question();
    EXPECT_EQ(helper.lines, (std::vector<std::string>{own_name, "3"}));
    EXPECT_TRUE(answer("right"));
    until([&] { return helper.lines.size() == 3; });
    helper.say("SUCCESS\n");
    EXPECT_EQ(outcome("3"), "yes");
    until([&] { return prompt && prompt->message == "4"; });

    // Nobody shows prompts anymore.
    effects.clear();
    EXPECT_EQ(outcome("4"), cancelled);
    until([&] { return !helper.listening && polkit->agent.empty(); });
}

TEST_F(AdminTest, HasALimit) {
    start();
    for (std::size_t i = 0; i <= Admin::max_requests; ++i) {
        polkit->ask({.cookie = std::to_string(i)});
    }
    EXPECT_EQ(outcome(std::to_string(Admin::max_requests)), failed);
    EXPECT_EQ(admin.status().waiting(), Admin::max_requests - 1);
    for (std::size_t i = 0; i < Admin::max_requests; ++i) {
        EXPECT_EQ(polkit->outcomes[std::to_string(i)], "");
    }
    effects.clear();
    EXPECT_EQ(outcome("0"), cancelled);
}

TEST_F(AdminTest, BelievesOnlyPolkit) {
    start();
    test::Peer stranger(*loop, daemon.address());
    std::string error;
    const auto call = [&](const char *member, Message (*add)(Message)) {
        error.clear();
        stranger.call(
            add(stranger.method(polkit->agent, polkit->path,
                                "org.freedesktop.PolicyKit1.AuthenticationAgent", member)),
            [&](const Message &reply) {
                const auto *problem = sd_bus_message_get_error(reply.get());
                error = problem ? problem->name : "none";
            });
        until([&] { return !error.empty(); });
        return error;
    };
    EXPECT_EQ(call("BeginAuthentication",
                   [](Message message) {
                       return message.add("sssa{ss}sa(sa{sv})", "a", "Give me your password", "",
                                          0U, "cookie", 1U, "unix-user", 1U, "uid", "u", getuid());
                   }),
              "org.freedesktop.DBus.Error.AccessDenied");
    EXPECT_FALSE(prompt);
    ask({});
    EXPECT_EQ(
        call("CancelAuthentication", [](Message message) { return message.add("s", "cookie"); }),
        "org.freedesktop.DBus.Error.AccessDenied");
    EXPECT_TRUE(prompt);
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
}

TEST_F(AdminTest, RefusesRequestsNobodyCanAnswer) {
    start();
    polkit->ask({.cookie = "1", .users = {}});
    EXPECT_EQ(outcome("1"), failed);
    polkit->ask({.cookie = "", .users = {getuid()}});
    EXPECT_EQ(outcome(""), failed);
    EXPECT_FALSE(prompt);
    // A program that is gone already, and numbers that are none.
    for (const auto *pid : {"4194304999", "../self", "", "-1"}) {
        ask({.pid = pid});
        EXPECT_EQ(prompt->program, "") << pid;
        admin.cancel(prompt->id);
        EXPECT_EQ(outcome(), cancelled);
        until([&] { return !prompt; });
    }
}

TEST_F(AdminTest, SameCookieTwice) {
    start();
    ask({});
    polkit->ask({.message = "Another"});
    until([&] { return admin.status().waiting() == 1; });
    admin.cancel(prompt->id);
    until([&] { return prompt && prompt->message == "Another"; });
    admin.cancel(prompt->id);
    until([&] { return !prompt; });
}

// Ends the request at each step of an attempt, in each way, with another waiting.
TEST_F(AdminTest, EndsAtEveryMoment) {
    admin.set_asks_at_once(true);
    start();
    for (int step = 0; step < 6; ++step) {
        for (int way = 0; way < 3; ++way) {
            SCOPED_TRACE(std::to_string(step) + " " + std::to_string(way));
            helper.lines.clear();
            const int before = helper.attempts;
            polkit->ask({.cookie = "1", .message = "first"});
            polkit->ask({.cookie = "2", .message = "second"});
            until([&] { return prompt && admin.status().waiting() == 1; });
            const auto id = prompt->id;
            if (step >= 1) {
                until([&] { return helper.attempts > before && helper.lines.size() == 2; });
            }
            if (step == 2) {
                EXPECT_TRUE(answer("early"));
            }
            if (step >= 3) {
                question();
            }
            if (step >= 4) {
                EXPECT_TRUE(answer("typed"));
            }
            if (step >= 5) {
                until([&] { return helper.lines.size() == 3; });
                helper.say("FAILURE\n");
            }
            if (way == 0) {
                admin.cancel(id);
            } else if (way == 1) {
                polkit->cancel("1");
            } else {
                polkit->cancel("2");
                EXPECT_EQ(outcome("2"), cancelled);
                EXPECT_EQ(prompt->id, id);
                admin.cancel(id);
            }
            // The early password waits for its question, then the cancel goes on.
            if (step == 2 && way != 1) {
                settle();
                EXPECT_EQ(polkit->outcomes["1"], "");
                helper.say(password_question);
            }
            EXPECT_EQ(outcome("1"), cancelled);
            if (way != 2) {
                until([&] { return prompt && prompt->message == "second"; });
                EXPECT_FALSE(prompt->checking);
                EXPECT_FALSE(prompt->problem);
                EXPECT_EQ(prompt->rejected, 0);
                // Nothing typed for the first one gets here.
                question();
                settle();
                EXPECT_EQ(helper.lines, (std::vector<std::string>{own_name, "2"}));
                admin.cancel(prompt->id);
                EXPECT_EQ(outcome("2"), cancelled);
            }
            until([&] { return !prompt; });
        }
    }
}

TEST_F(AdminTest, BusEndsWithAnOpenPrompt) {
    admin.set_asks_at_once(true);
    start();
    ask({});
    question();
    const auto id = prompt->id;
    EXPECT_TRUE(answer("typed"));
    daemon.stop();
    until([&] { return !prompt; });
    until([&] { return !helper.listening; });
    EXPECT_FALSE(admin.status().ready());
    EXPECT_TRUE(admin.answer(id, std::string_view("late"), false));
    EXPECT_TRUE(admin.pick_user(id, "root"));
    admin.cancel(id);
    effects.clear();
    settle();
}

TEST_F(AdminTest, HelperThatAnswersInParts) {
    admin.set_asks_at_once(true);
    start();
    ask({});
    helper_ready();
    for (const char letter : std::string("PAM_TEXT_INFO Hi\nPAM_PROMPT_ECHO_OFF Password: \n")) {
        helper.say(std::string(1, letter));
        settle();
    }
    until([&] { return prompt->question.has_value(); });
    EXPECT_EQ(prompt->question, "Password: ");
    EXPECT_EQ(prompt->info, "Hi");
}

TEST_F(AdminTest, HelperThatSaysTooMuch) {
    admin.set_asks_at_once(true);
    start();
    ask({});
    helper_ready();
    const std::string line = "PAM_TEXT_INFO " + std::string(3000, '\xff') + "\n";
    for (int i = 0; i < 40 && helper.listening && !prompt->problem; ++i) {
        helper.say(line);
        loop->turn(std::chrono::milliseconds(20));
        Reactor::run_effects();
    }
    until([&] { return prompt->problem == AdminProblem::failed; });
    EXPECT_LE(prompt->info.size(), limits::text);
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
}

// While it hangs, everything still works, and nothing wakes up.
TEST_F(AdminTest, HelperThatHangs) {
    admin.set_asks_at_once(true);
    start();
    ask({});
    question();
    EXPECT_TRUE(answer("typed"));
    settle();
    EXPECT_EQ(wakeups(300ms), 0);
    EXPECT_TRUE(prompt->checking);
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
    until([&] { return !helper.listening; });
}

} // namespace
} // namespace minnow
