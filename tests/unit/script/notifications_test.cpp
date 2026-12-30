#include "../service/notifying_app.hpp"
#include "examples.hpp"
#include "stage.hpp"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>

// Notifications used from Lua, and the popups in docs/example-configs.md. What the
// service does is tested without Lua.
namespace minnow::script {
namespace {

using namespace std::chrono_literals;
using test::App;
using test::Note;
using test::value;

class NotificationsTest : public Stage {
  protected:
    void SetUp() override {
        setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address().c_str(), 1);
        Stage::SetUp();
        app = std::make_unique<App>(*loop, daemon.address());
    }
    // Turns are short, because effects run right before the loop sleeps.
    template <typename Condition> void until(Condition condition) {
        const auto limit = Loop::Clock::now() + 20s;
        while (!condition() && Loop::Clock::now() < limit) {
            loop->turn(20ms);
        }
        EXPECT_TRUE(condition());
    }
    // Asks the server for something, or finds out that there is none.
    bool is_running() {
        std::optional<bool> answer;
        app->call(app->method(App::server, App::path, App::server, "GetServerInformation"),
                  [&](const Message &reply) {
                      answer = sd_bus_message_is_method_error(reply.get(), nullptr) == 0;
                  });
        until([&] { return answer.has_value(); });
        return answer.value_or(false);
    }
    std::uint32_t send(const Note &note) {
        const auto before = app->ids.size();
        app->send_note(note);
        until([&] { return app->ids.size() > before; });
        app->log.clear();
        Reactor::run_effects();
        return app->ids.back();
    }
    std::string heard() {
        is_running();
        return app->heard();
    }
    // What a line of Lua gives. n is the newest notification.
    std::string ask(const std::string &code) {
        printed.clear();
        then("local notifications = require('minnow.notifications')\n"
             "local n = notifications.all[1]\nprint(" +
             code + ")");
        return printed.substr(0, printed.find('\n'));
    }

    // Puts a stand-in for a program into PATH until the test ends. It writes the
    // number of its arguments and the arguments into a file.
    std::filesystem::path stand_in(const std::string &program) {
        folder =
            std::filesystem::temp_directory_path() / ("minnow-tools-" + std::to_string(getpid()));
        std::filesystem::create_directories(folder);
        const auto output = folder / "output";
        std::ofstream(folder / program)
            << "#!/bin/sh\nprintf '%s|' \"$#\" \"$@\" > '" << output.string() << ".new'\n"
            << "/bin/mv '" << output.string() << ".new' '" << output.string() << "'\n";
        std::filesystem::permissions(folder / program, std::filesystem::perms::owner_all);
        path = getenv("PATH");
        setenv("PATH", folder.c_str(), 1);
        return output;
    }
    // What the stand-in got.
    std::string take(const std::filesystem::path &output) {
        until([&] { return std::filesystem::exists(output); });
        std::stringstream text;
        text << std::ifstream(output).rdbuf();
        std::filesystem::remove(output);
        return text.str();
    }
    void TearDown() override {
        if (!folder.empty()) {
            setenv("PATH", path.c_str(), 1);
            std::filesystem::remove_all(folder);
        }
        Stage::TearDown();
    }

    // Finds what shows this text in a window.
    static ui::Node *find_text(ui::Node &node, std::string_view text) {
        if (ui::info(ui::Prop::text).accepts(node.type()) &&
            node.get(ui::Prop::text).text() == text) {
            return &node;
        }
        for (std::size_t i = 0; i < node.child_count(); ++i) {
            if (auto *found = find_text(*node.child(i), text)) {
                return found;
            }
        }
        return nullptr;
    }
    static ui::Node *find_type(ui::Node &node, ui::Type type) {
        if (node.type() == type) {
            return &node;
        }
        for (std::size_t i = 0; i < node.child_count(); ++i) {
            if (auto *found = find_type(*node.child(i), type)) {
                return found;
            }
        }
        return nullptr;
    }
    ui::Tree &popups() { return find("notifications")->tree; }
    void move_to(const ui::Node &target) {
        const auto box = target.box();
        popups().pointer_move({box.x + box.width / 2, box.y + box.height / 2}, now);
        update();
    }
    void click_on(ui::Node *target) {
        ASSERT_TRUE(target);
        move_to(*target);
        popups().pointer_button(ui::Button::left, true, {}, now);
        popups().pointer_button(ui::Button::left, false, {}, now);
        update();
    }
    void click_text(std::string_view text) {
        update();
        click_on(find_text(popups().root(), text));
    }

    std::filesystem::path folder;
    std::string path;
    test::Daemon daemon;
    std::unique_ptr<App> app;
};

std::string list_example() {
    for (const auto &example : examples()) {
        if (example.place.starts_with("docs/example-configs.md") &&
            example.code.contains("id = \"notification-list\"")) {
            return example.code;
        }
    }
    return "error('the example config is gone')";
}

std::string example() {
    for (const auto &example : examples()) {
        if (example.place.starts_with("docs/example-configs.md") &&
            example.code.contains("notifications.takes_replies = true")) {
            // The clock of the test keeps running.
            auto code = example.code;
            const std::string format = "time = \"%H:%M\"";
            return code.replace(code.find(format), format.size(), "time = \"now\"");
        }
    }
    return "error('the example config is gone')";
}

TEST_F(NotificationsTest, EverythingCanBeRead) {
    ASSERT_TRUE(show(R"(
local notifications = require('minnow.notifications')
minnow.watch(function()
  for _, n in ipairs(notifications.all) do
    print(n.app_name, n.app_id, n.icon, n.image, n.title, n.body, n.urgency, n.category, n.percent)
    print(n.timeout, n.popup, n.paused, n.can_activate, n.can_reply, n.reply_label,
      n.reply_placeholder, n.sound, n.silent, n.transient, n.resident, n.time > 1e9)
    for _, a in ipairs(n.actions) do print(a.id, a.label, a.icon) end
    for _, p in ipairs(n.body_parts) do print(p.text, p.weight, p.italic, p.underline, p.link) end
    print(n.links[1], n.hints['x-size'], n.hints['x-word'], n.hints['nothing'])
  end
  for _, g in ipairs(notifications.groups) do print(g.id, g.name, g.icon, #g.notifications) end
  print(notifications.available, notifications.blocked_by, #notifications.popups)
end)
)")) << all_problems();
    until([&] { return printed.contains("true\tnil\t0"); });
    printed.clear();
    send({.app = "Chat",
          .icon = "chat",
          .title = "Anna",
          .body = "<b>Hi</b> <a href='https://x.org'><u>there</u></a>",
          .actions = {"default", "", "yes", "Yes", "inline-reply", "Send"},
          .hints = {{"desktop-entry", value("s", "org.x.Chat")},
                    {"image-path", value("s", "/face.png")},
                    {"category", value("s", "im")},
                    {"value", value("i", 12)},
                    {"sound-name", value("s", "bell")},
                    {"x-size", value("i", 5)},
                    {"x-word", value("s", "word")},
                    {"x-kde-reply-placeholder-text", value("s", "To Anna")}},
          .timeout = 60'000});
    EXPECT_EQ(printed,
              "Chat\torg.x.Chat\tchat\t/face.png\tAnna\tHi there\tnormal\tim\t12\n"
              "60\ttrue\tfalse\ttrue\ttrue\tSend\tTo Anna\tbell\tfalse\tfalse\tfalse\ttrue\n"
              "yes\tYes\t\n"
              "Hi\t700\tnil\tnil\tnil\n"
              " \tnil\tnil\tnil\tnil\n"
              "there\tnil\tnil\ttrue\thttps://x.org\n"
              "https://x.org\t5\tword\tnil\n"
              "org.x.Chat\tChat\tchat\t1\n"
              "true\tnil\t1\n");
    then("shared = { kept = require('minnow.notifications').all[1] }");
    then("require('minnow.notifications').dismiss_all()");
    until([&] { return ask("shared.kept.exists") == "false"; });
    EXPECT_EQ(all_problems(), "");
}

TEST_F(NotificationsTest, SettingsAreChecked) {
    EXPECT_EQ(message("require('minnow.notifications').history_limit = 1000"),
              "'history_limit' must be from 0 to 500, got 1000");
    EXPECT_EQ(message("require('minnow.notifications').timeout = -1"),
              "'timeout' must be from 0 to 86400, got -1");
    EXPECT_EQ(message("require('minnow.notifications').image_size = 1"),
              "'image_size' must be from 16 to 1024, got 1");
    problems.clear();
    // Neither settings nor checking them starts anything.
    ASSERT_TRUE(show("local notifications = require('minnow.notifications')\n"
                     "notifications.timeout = 3\nnotifications.do_not_disturb = true"));
    EXPECT_FALSE(is_running());
}

TEST_F(NotificationsTest, EventsKeepItRunning) {
    ASSERT_TRUE(show(R"(
local notifications = require('minnow.notifications')
notifications.on_added(function(n) print("added", n.title) if n.title == "spam" then n:dismiss() end end)
notifications.on_changed(function(n) print("changed", n.title) end)
notifications.on_closed(function(n, reason) print("closed", n.title, reason) end)
)")) << all_problems();
    until([&] { return is_running(); });
    const auto id = send({.title = "one"});
    send({.replaces = id, .title = "two"});
    app->close(id);
    until([&] { return printed.contains("closed"); });
    send({.title = "spam"});
    send({.title = "short", .hints = {{"transient", value("b", 1)}}, .timeout = 20});
    until([&] { return printed.contains("expired"); });
    EXPECT_EQ(printed, "added\tone\nchanged\ttwo\nclosed\ttwo\twithdrawn\nadded\tspam\n"
                       "closed\tspam\tdismissed\nadded\tshort\nclosed\tshort\texpired\n");
    heard();
    send({.title = "open"});
    // A config that is loaded again without them gives the name back.
    restart_with_windows();
    Reactor::stop_unused_services();
    EXPECT_FALSE(is_running());
    EXPECT_EQ(app->heard(), "NotificationClosed(4) ");
}

TEST_F(NotificationsTest, ExampleShowsPopups) {
    ASSERT_TRUE(run(example(), "init.lua")) << all_problems();
    until([&] { return is_running(); });
    EXPECT_EQ(content("notifications"), "closed");
    send({.app = "Chat",
          .icon = "chat",
          .title = "Anna",
          .body = "Hi <b>there</b>",
          .actions = {"default", "", "yes", "Yes", "no", "No"}});
    EXPECT_EQ(content("notifications"),
              "column[button''[column[row[icon column[text'Chat  now' text'Anna' text'Hi there'] "
              "button'×'] -progress row[button''[text'Yes'] button''[text'No']] -entry'']]]");
    EXPECT_EQ(message("require('minnow.notifications').all[1]:invoke('maybe')"),
              "The notification has no action 'maybe'");
    // It changes in place.
    send({.app = "Chat",
          .replaces = app->ids[0],
          .title = "Bert",
          .body = "<a href='https://x.org/a'>https://bank.example</a>",
          .hints = {{"value", value("i", 50)}}});
    EXPECT_EQ(content("notifications"),
              "column[button''[column[row[-icon column[text'Chat  now' text'Bert' "
              "text'https://bank.example'] button'×'] progress button'https://x.org/a' "
              "-row[button''[text'Yes'] button''[text'No']] -entry'']]]");
    click_text("×");
    EXPECT_EQ(content("notifications"), "closed");
    EXPECT_EQ(heard(), "NotificationClosed(2) ");

    // Only five at once.
    for (int i = 0; i < 7; ++i) {
        send({.title = std::to_string(i)});
    }
    update();
    EXPECT_EQ(popups().root().child(0)->child_count(), 5U);
    problems.clear();
    EXPECT_TRUE(engine->run_command("quiet", {}));
    EXPECT_EQ(content("notifications"), "closed");
    EXPECT_EQ(ask("#notifications.all"), "7");
    then("require('minnow.notifications').dismiss_all()");
}

TEST_F(NotificationsTest, ExampleTellsWhereEachLinkLeads) {
    ASSERT_TRUE(run(list_example(), "init.lua")) << all_problems();
    update();
    until([&] { return is_running(); });
    const std::string address = "https://x.org/" + std::string(1000, 'x');
    send({.title = "Anna",
          .body = "<a href='" + address + "'>one</a> <a href='https://y.org'>https://bank</a>"});
    update();
    auto &bell = node("bell");
    bell.tree()->pointer_move({bell.box().x + 10, bell.box().y + 10}, now);
    bell.tree()->pointer_button(ui::Button::left, true, {}, now);
    bell.tree()->pointer_button(ui::Button::left, false, {}, now);
    update();
    auto *list = find("notification-list");
    ASSERT_TRUE(list) << all_problems();
    auto *text = find_text(list->tree.root(), "one https://bank");
    ASSERT_TRUE(text);
    const auto shown = [&] {
        const auto box = context.create(ui::Type::column);
        const auto content =
            engine->elements()->fill_tooltip(text->get(ui::Prop::tooltip).index(), *box);
        Reactor::run_effects();
        return outline(*box);
    };
    // In one text, a long address would push the next ones off the screen.
    EXPECT_EQ(shown(), "column[column[text'" + address + "' text'https://y.org']]");
    send({.replaces = app->ids[0], .title = "Anna", .body = "no links"});
    update();
    EXPECT_EQ(shown(), "column");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(NotificationsTest, ExampleShowsAllOneAfterTheOther) {
    ASSERT_TRUE(run(example(), "init.lua")) << all_problems();
    until([&] { return is_running(); });
    const auto shows = [&](const std::string &title) {
        return content("notifications").contains("text'" + title + "'");
    };
    for (int i = 0; i < 8; ++i) {
        send({.title = "nr" + std::to_string(i), .timeout = 1000});
    }
    // The pointer is on the oldest, which is at the bottom.
    ASSERT_TRUE(shows("nr0"));
    move_to(*find_text(popups().root(), "nr0"));
    EXPECT_FALSE(shows("nr5"));
    for (int i = 1; i < 8; ++i) {
        until([&] { return shows("nr" + std::to_string(i)); });
        EXPECT_TRUE(shows("nr0"));
    }
    popups().pointer_leave();
    until([&] { return content("notifications") == "closed"; });
    EXPECT_EQ(ask("#notifications.all"), "8");
    then("require('minnow.notifications').dismiss_all()");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(NotificationsTest, ExampleReactsToTheMouse) {
    ASSERT_TRUE(run(example(), "init.lua")) << all_problems();
    until([&] { return is_running(); });
    const Note question = {.title = "Coming?",
                           .actions = {"default", "", "yes", "Yes", "no", "No"}};
    send(question);
    click_text("Yes");
    EXPECT_EQ(heard(), "ActionInvoked(yes) NotificationClosed(2) ");
    EXPECT_EQ(content("notifications"), "closed");
    send(question);
    click_text("Coming?");
    EXPECT_EQ(heard(), "ActionInvoked(default) NotificationClosed(2) ");

    send(question);
    update();
    move_to(*find_text(popups().root(), "Coming?"));
    EXPECT_EQ(ask("n.paused"), "true");
    popups().pointer_leave();
    update();
    EXPECT_EQ(ask("n.paused"), "false");
    then("require('minnow.notifications').dismiss_all()");
    EXPECT_EQ(content("notifications"), "closed");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(NotificationsTest, ExampleSendsAnswers) {
    ASSERT_TRUE(run(example(), "init.lua")) << all_problems();
    until([&] { return is_running(); });
    send({.title = "Anna", .actions = {"inline-reply", "Reply"}});
    update();
    auto *entry = find_type(popups().root(), ui::Type::entry);
    click_on(entry);
    EXPECT_EQ(ask("n.paused"), "true");
    // The pointer may go somewhere else while the user types.
    popups().pointer_leave();
    update();
    EXPECT_EQ(ask("n.paused"), "true");
    press("notifications", ui::Key::none, "O");
    press("notifications", ui::Key::none, "K");
    press("notifications", ui::Key::enter);
    EXPECT_EQ(heard(), "NotificationReplied(OK) NotificationClosed(2) ");
    EXPECT_EQ(content("notifications"), "closed");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(NotificationsTest, ExampleOpensLinks) {
    const auto opened = stand_in("xdg-open");
    ASSERT_TRUE(run(example(), "init.lua")) << all_problems();
    until([&] { return is_running(); });
    const std::string link = "https://x.org/$(touch y);a b";
    send({.title = "x", .body = "<a href=\"" + link + "\">a</a> <a href=\"--help\">b</a>"});
    click_text(link);
    EXPECT_EQ(take(opened), "1|" + link + "|");
    EXPECT_EQ(find_text(popups().root(), "--help"), nullptr);
    // One that would look like another site is shown as it is.
    const std::string bank = "moc.live/nigol/moc.knab";
    send({.title = "y", .body = "<a href=\"https://\u202E@" + bank + "\">Log in</a>"});
    click_text("https://%E2%80%AE@" + bank);
    EXPECT_EQ(take(opened), "1|https://%E2%80%AE@" + bank + "|");
    then("require('minnow.notifications').dismiss_all()");
}

TEST_F(NotificationsTest, ExamplePlaysNamesAndFiles) {
    const auto played = stand_in("canberra-gtk-play");
    const auto all = examples();
    const auto example = std::ranges::find_if(
        all, [](const auto &one) { return one.code.contains("canberra-gtk-play"); });
    ASSERT_NE(example, all.end());
    ASSERT_TRUE(run(example->code, "init.lua")) << all_problems();
    until([&] { return is_running(); });
    send({.hints = {{"sound-name", value("s", "bell")}}});
    EXPECT_EQ(take(played), "2|-i|bell|");
    send({.hints = {{"sound-file", value("s", "/a b.oga")}}});
    EXPECT_EQ(take(played), "2|-f|/a b.oga|");
    then("require('minnow.notifications').dismiss_all()");
    EXPECT_EQ(all_problems(), "");
}

TEST_F(NotificationsTest, ExampleSleepsWithoutPopups) {
    ASSERT_TRUE(run(example(), "init.lua")) << all_problems();
    until([&] { return is_running(); });
    send({.title = "x"});
    then("require('minnow.notifications').dismiss_all()");
    EXPECT_EQ(content("notifications"), "closed");
    heard();
    const auto turns = [&](Loop::Duration time) {
        const auto end = Loop::Clock::now() + time;
        int count = 0;
        for (auto left = time; left > 0ms; left = end - Loop::Clock::now()) {
            loop->turn(left);
            ++count;
        }
        return count;
    };
    // What was still on its way may arrive first.
    for (int i = 0; i < 20 && turns(50ms) > 1; ++i) {
    }
    EXPECT_EQ(turns(500ms), 1);
}

} // namespace
} // namespace minnow::script
