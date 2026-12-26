#include "service/admin.hpp"

#include "fake_polkit.hpp"

#include <pwd.h>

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
    // Lets the helper ask, and waits until the user can see it.
    void question(const std::string &text = "PAM_PROMPT_ECHO_OFF Password: \n") {
        until([&] { return helper.lines.size() == 2; });
        helper.say(text);
        until([&] { return prompt && prompt->question; });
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

TEST_F(AdminTest, NeverStartsPolkit) {
    polkit.reset();
    if (test::Daemon::wants_broker()) {
        GTEST_SKIP() << "the broker cannot start programs here";
    }
    const auto proof = add_lazy_service("org.freedesktop.PolicyKit1");
    show();
    settle();
    EXPECT_FALSE(std::filesystem::exists(proof));
}

TEST_F(AdminTest, ShowsWhoAsksAndForWhat) {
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
        until([&] { return helper.lines.size() == 2; });
        EXPECT_TRUE(answer(text));
        EXPECT_TRUE(answer("another"));
        until([&] { return prompt->checking; });
        helper.say("PAM_PROMPT_ECHO_OFF Password: \n");
        until([&] { return helper.lines.size() == 3; });
        EXPECT_EQ(helper.lines[2], text);
        EXPECT_TRUE(prompt->checking);
        // It is used only once.
        helper.say("PAM_PROMPT_ECHO_ON Code: \n");
        until([&] { return prompt->question.has_value(); });
        EXPECT_FALSE(prompt->hidden);
        EXPECT_FALSE(prompt->checking);
        EXPECT_EQ(helper.lines.size(), 3U);
        helper.lines.clear();
        helper.say("SUCCESS\n");
        EXPECT_EQ(outcome(), "yes");
        until([&] { return !prompt; });
    }
}

TEST_F(AdminTest, RefusesPasswordsThatTheConfigKnows) {
    start();
    ask({});
    const std::string text = "in the config";
    EXPECT_FALSE(admin.answer(prompt->id, text, true));
    question();
    EXPECT_FALSE(admin.answer(prompt->id, text, true));
    EXPECT_FALSE(answer("two\nlines"));
    EXPECT_TRUE(answer("fine"));
    until([&] { return helper.lines.size() == 3; });
    EXPECT_EQ(helper.lines[2], "fine");
    // A code from a phone is no secret for long, and is shown while it is typed.
    helper.say("PAM_PROMPT_ECHO_ON Code: \n");
    until([&] { return prompt->question.has_value(); });
    EXPECT_TRUE(admin.answer(prompt->id, text, true));
    until([&] { return helper.lines.size() == 4; });
    helper.say("SUCCESS\n");
    EXPECT_EQ(outcome(), "yes");
}

TEST_F(AdminTest, LetsTheUserTryAgainWhenTheHelperFails) {
    start();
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
    EXPECT_EQ(prompt->problem, AdminProblem::failed);
    EXPECT_TRUE(prompt->info.contains("polkit's helper")) << prompt->info;
    EXPECT_TRUE(answer("password"));
    until([&] { return prompt->problem.has_value(); });
    EXPECT_FALSE(prompt->checking);
    admin.cancel(prompt->id);
    EXPECT_EQ(outcome(), cancelled);
}

TEST_F(AdminTest, LetsTheUserPickAnotherUser) {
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

} // namespace
} // namespace minnow
