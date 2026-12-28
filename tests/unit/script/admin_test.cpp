#include "../service/fake_polkit.hpp"
#include "service/admin_module.hpp"
#include "stage.hpp"

#include <pwd.h>

// The way of a password from the entry of a config to polkit's helper.
namespace minnow::script {
namespace {

using test::FakeHelper;
using test::FakePolkit;

class AdminModuleTest : public Stage {
  protected:
    void SetUp() override {
        setenv("DBUS_SYSTEM_BUS_ADDRESS", daemon.address().c_str(), 1);
        Stage::SetUp();
        modules->provide(Admin_type, [this] {
            return make_admin(*loop,
                              {.helper = {.socket = daemon.folder() + "/helper", .programs = {}},
                               .session = "c7"});
        });
        polkit.emplace(*loop, daemon.address());
        helper.emplace(*loop, daemon.folder() + "/helper");
    }
    void TearDown() override {
        helper.reset();
        polkit.reset();
        Stage::TearDown();
    }
    template <typename Condition> void until(Condition condition) {
        const auto limit = Loop::Clock::now() + std::chrono::seconds(20);
        while (!condition() && Loop::Clock::now() < limit) {
            loop->turn(std::chrono::milliseconds(20));
            update();
        }
        EXPECT_TRUE(condition()) << printed << all_problems();
    }
    // Waits until this has been printed.
    void expect(const std::string &text) {
        until([&] { return printed.contains(text) || !problems.empty(); });
        EXPECT_TRUE(printed.contains(text)) << printed << all_problems();
        printed.clear();
    }
    void type(const std::vector<const char *> &letters) {
        node("password").focus();
        for (const char *letter : letters) {
            press("admin", static_cast<ui::Key>(*letter), letter);
        }
        press("admin", ui::Key::enter);
    }

    test::Daemon daemon;
    std::optional<FakePolkit> polkit;
    std::optional<FakeHelper> helper;
};

constexpr const char *config = R"(
local admin = require('minnow.admin')
minnow.watch(function() print('available', admin.available, admin.taken, admin.waiting) end)
ui.panel {
  id = 'admin', keyboard = 'always',
  open = function() return admin.prompt ~= nil end,
  content = function()
    return ui.column {
      ui.each {
        items = function() return { admin.prompt } end,
        key = 'id',
        function(prompt)
          shared = prompt
          print(prompt.id, prompt.message, prompt.action, prompt.icon, prompt.command, #prompt.users)
          return ui.column {
            ui.text {
              function()
                print('state', prompt.question, prompt.hidden, prompt.checking, prompt.rejected,
                      prompt.problem, prompt.info)
                return prompt.info
              end,
            },
            ui.entry {
              id = 'password', width = 200, password = function() return prompt.hidden end,
              password_for = prompt,
              on_submit = function(it) prompt:answer(it) end,
            },
          }
        end,
      },
    }
  end,
}
)";

TEST_F(AdminModuleTest, GivesThePasswordToTheHelper) {
    ASSERT_TRUE(show(config)) << all_problems();
    expect("available\ttrue\tfalse\t0");
    polkit->ask({.message = "Install it?", .command = "/bin/true"});
    expect("1\tInstall it?\torg.example.act\tan-icon\t/bin/true\t1");
    type({"b", "a", "d"});
    until([&] { return helper->lines.size() == 2; });
    helper->say("PAM_TEXT_INFO Hello\nPAM_TEXT_INFO you\nPAM_PROMPT_ECHO_OFF Password: \n");
    until([&] { return helper->lines.size() == 3; });
    EXPECT_EQ(helper->lines[2], "bad");
    expect("state\tnil\ttrue\ttrue\t0\tnil\tHello\nyou");
    helper->say("FAILURE\n");
    expect("state\tnil\ttrue\tfalse\t1\trejected\tHello\nyou");
    EXPECT_EQ(helper->attempts, 1);

    type({"o", "k"});
    until([&] { return helper->attempts == 2 && helper->lines.size() == 2; });
    helper->say("PAM_PROMPT_ECHO_OFF Password: \n");
    until([&] { return helper->lines.size() == 3; });
    EXPECT_EQ(helper->lines[2], "ok");
    EXPECT_FALSE(printed.contains("ok") || printed.contains("bad"));
    helper->say("SUCCESS\n");
    until([&] { return polkit->outcomes["cookie"] == "yes" && !find("admin"); });
    EXPECT_EQ(all_problems(), "");
    then("print(shared.exists)");
    expect("false");
}

TEST_F(AdminModuleTest, CancelsAndExplainsMistakes) {
    ASSERT_TRUE(show(config)) << all_problems();
    expect("available\ttrue\tfalse\t0");
    polkit->ask({.users = {0, getuid()}});
    until([&] { return find("admin") != nullptr; });
    EXPECT_TRUE(message("global shared shared:answer('secret')").contains("password = true"));
    EXPECT_TRUE(message("global shared shared.user = 'nobody'").contains("not good enough"));
    problems.clear();
    then("print(shared.user, shared.users[1]) shared.user = 'root'");
    expect(getpwuid(getuid())->pw_name + std::string("\troot\n"));
    then("print(shared.user)");
    expect("root\n");
    then("shared:cancel()");
    until([&] { return !polkit->outcomes["cookie"].empty() && !find("admin"); });
    EXPECT_EQ(polkit->outcomes["cookie"], "org.freedesktop.PolicyKit1.Error.Cancelled");
    EXPECT_EQ(all_problems(), "");
    EXPECT_EQ(helper->attempts, 0);
}

// PAM would count a conversation without an answer as a failed login.
TEST_F(AdminModuleTest, AReloadAndTheEndTalkToNobody) {
    ASSERT_TRUE(show(config)) << all_problems();
    expect("available\ttrue\tfalse\t0");
    polkit->ask({});
    until([&] { return find("admin") != nullptr; });
    node("password").focus();
    press("admin", static_cast<ui::Key>('x'), "x");
    restart_with_windows();
    ASSERT_TRUE(show(config)) << all_problems();
    until([&] { return find("admin") != nullptr; });
    EXPECT_EQ(polkit->outcomes["cookie"], "") << "the new config shows it again";
    EXPECT_EQ(node("password").secret().size(), 0U);
    restart_with_windows();
    until([&] { return !polkit->outcomes["cookie"].empty(); });
    EXPECT_EQ(polkit->outcomes["cookie"], "org.freedesktop.PolicyKit1.Error.Cancelled");
    EXPECT_EQ(helper->attempts, 0);
}

TEST_F(AdminModuleTest, AsksAtOnceIfTheConfigSaysSo) {
    ASSERT_TRUE(show(std::string("require('minnow.admin').ask_at_once = true\n") + config))
        << all_problems();
    expect("available\ttrue\tfalse\t0");
    polkit->ask({});
    until([&] { return helper->lines.size() == 2; });
    helper->say("PAM_TEXT_INFO Place your finger\nPAM_PROMPT_ECHO_OFF Password: \n");
    expect("state\tPassword: \ttrue\tfalse\t0\tnil\tPlace your finger");
    then("shared:cancel()");
    until([&] { return !polkit->outcomes["cookie"].empty(); });
    then("print(require('minnow.admin').ask_at_once)");
    expect("true");
}

} // namespace
} // namespace minnow::script
