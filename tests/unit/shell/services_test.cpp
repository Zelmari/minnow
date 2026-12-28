#include "fixture.hpp"
#include "unit/service/notifying_app.hpp"

#include <functional>

namespace minnow::shell {
namespace {

// Modules that need something from the shell.
class ServicesTest : public ShellTest {
  protected:
    bool shows(std::string_view text) const {
        return shell->config()->windows().shown().front().view.scene()->tree().dump().contains(
            "\"" + std::string(text) + "\"");
    }
};

TEST_F(ServicesTest, ConfigsSeeTheClipboard) {
    start(R"(
        local ui = require("minnow.ui")
        local clipboard = require("minnow.clipboard")
        ui.bar { id = "main", height = 30, content = function()
          return ui.text { function()
            local entry = clipboard.current
            return entry and "copied " .. entry.preview or "nothing"
          end }
        end }
        require("minnow").command("copy", function(text) clipboard.copy(text) end)
    )");
    until([this] { return shows("nothing"); });
    compositor->offer({{"text/plain", "one"}});
    until([this] { return shows("copied one"); });
    command("copy", "two");
    until([this] { return shows("copied two"); });
}

TEST_F(ServicesTest, TrayIconsGetATokenWithTheClick) {
    const test::Daemon daemon;
    setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address().c_str(), 1);
    constexpr const char *interface = "org.kde.StatusNotifierItem";
    test::Peer app(*loop, daemon.address());
    app.objects["/StatusNotifierItem"][interface] = {{"Id", test::value("s", "mail")},
                                                     {"Status", test::value("s", "Active")},
                                                     {"IconName", test::value("s", "")}};
    std::string log;
    app.on_call = [&](const Message &call) {
        if (call.interface() != interface) {
            return false;
        }
        std::string token;
        call.read().read(token);
        log += std::string(call.member()) + "(" + token + ") ";
        app.answer(call);
        return true;
    };

    start(R"(
        local ui = require("minnow.ui")
        local tray = require("minnow.tray")
        ui.bar { id = "main", height = 30, content = function()
          return ui.row { ui.each { items = function() return tray.items end, key = "id",
            function(item)
              return ui.button { width = 50, height = 30, text = item.app_id,
                                 on_click = function() item:click("left") end }
            end } }
        end }
    )");
    // Like real programs, it waits until something can show its icon.
    static constexpr const char *watcher = "org.kde.StatusNotifierWatcher";
    const std::function<void()> enroll = [&] {
        app.call(
            app.method(watcher, "/StatusNotifierWatcher", watcher, "RegisterStatusNotifierItem")
                .add("s", app.name().c_str()),
            [&](const Message &answer) {
                if (sd_bus_message_is_method_error(answer.get(), nullptr)) {
                    enroll();
                }
            });
    };
    enroll();
    until([this] { return shows("mail"); });
    settle();
    auto &bar = window("minnow-main");
    seat().enter(bar, 10, 10);
    seat().button(BTN_LEFT, true);
    settle();
    seat().button(BTN_LEFT, false);
    until([&] { return log.contains("Activate"); });
    EXPECT_EQ(log, "ProvideXdgActivationToken(token-1) Activate() ");
}

// A click on a button starts a program, with what the module can do. It is the
// first time that the config uses the module.
class LaunchTest : public ServicesTest {
  protected:
    LaunchTest() {
        std::filesystem::create_directories(folder / "data/applications");
        write("[Desktop Entry]\nType=Application\nName=Editor\nExec=sh " + program_file + "\n",
              "data/applications/editor.desktop");
        write("echo \"$XDG_ACTIVATION_TOKEN\" > " + output + ".new\nmv " + output + ".new " +
                  output + "\n",
              "editor.sh");
        setenv("XDG_DATA_HOME", (folder / "data").c_str(), 1);
        setenv("XDG_STATE_HOME", (folder / "state").c_str(), 1);
    }
    ~LaunchTest() override {
        unsetenv("XDG_DATA_HOME");
        unsetenv("XDG_STATE_HOME");
    }

    // Returns the token that the program got.
    std::string launch(const std::string &module, const std::string &options) {
        start("local ui, module = require('minnow.ui'), require('" + module + R"(')
            ui.bar { id = "main", height = 30, content = function()
              return ui.button { "Editor", width = 50, height = 30,
                                 on_click = function() module.launch )" +
              options + R"( end }
            end }
        )");
        seat().enter(window("minnow-main"), 10, 10);
        seat().button(BTN_LEFT, true);
        settle();
        seat().button(BTN_LEFT, false);
        until([&] { return std::filesystem::exists(output); });
        std::ifstream file(output);
        std::string token;
        std::getline(file, token);
        return token;
    }

    const std::string program_file = (folder / "editor.sh").string();
    const std::string output = (folder / "output").string();
};

TEST_F(LaunchTest, AppsGetATokenFromTheClick) {
    EXPECT_EQ(launch("minnow.apps", "{ id = 'editor' }"), "token-1");
}

TEST_F(LaunchTest, ProgramsGetATokenFromTheClick) {
    EXPECT_EQ(launch("minnow.process", "{ command = { 'sh', '" + program_file + "' } }"),
              "token-1");
}

TEST_F(LaunchTest, TheConfigCanChooseTheToken) {
    EXPECT_EQ(
        launch("minnow.process", "{ command = { 'sh', '" + program_file +
                                     "' }, environment = { XDG_ACTIVATION_TOKEN = 'mine' } }"),
        "mine");
}

TEST_F(ServicesTest, ProgramsGetATokenWhenTheirNotificationIsClicked) {
    const test::Daemon daemon;
    setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address().c_str(), 1);
    test::App app(*loop, daemon.address());
    start(R"(
        local ui = require("minnow.ui")
        local notifications = require("minnow.notifications")
        ui.bar { id = "main", height = 30, content = function()
          return ui.row {
            ui.text { function() return notifications.available and "ready" or "waiting" end },
            ui.each { items = function() return notifications.popups end, key = "id",
              function(n)
                return ui.button { width = 50, height = 30, text = n.title,
                                   on_click = function() n:activate() end }
              end },
          }
        end }
    )");
    until([this] { return shows("ready"); });
    app.send_note({.title = "mail", .actions = {"default", "Open"}});
    until([this] { return shows("mail"); });
    settle();
    auto &bar = window("minnow-main");
    // Behind the text.
    seat().enter(bar, 80, 10);
    seat().button(BTN_LEFT, true);
    settle();
    seat().button(BTN_LEFT, false);
    until([&] { return !shows("mail"); });
    std::string heard;
    until([&] {
        heard += app.heard();
        return heard.contains("NotificationClosed");
    });
    EXPECT_EQ(heard, "id ActivationToken(token-1) ActionInvoked(default) NotificationClosed(2) ");
}

} // namespace
} // namespace minnow::shell
