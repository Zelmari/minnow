#include "service/notifications.hpp"

#include "base/picture.hpp"
#include "notifying_app.hpp"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <gtest/gtest.h>
#include <limits>
#include <random>
#include <thread>

namespace minnow {
namespace {

using namespace test;
using api::NotificationEnd;
using api::Urgency;

struct Raw {
    int width, height, stride;
    bool alpha;
    int bits, channels;
    std::vector<std::uint8_t> bytes;
};
Value pixels(Raw raw) {
    return [raw = std::move(raw)](sd_bus_message *message) {
        sd_bus_message_open_container(message, 'v', "(iiibiiay)");
        sd_bus_message_open_container(message, 'r', "iiibiiay");
        sd_bus_message_append(message, "iiibii", raw.width, raw.height, raw.stride,
                              static_cast<int>(raw.alpha), raw.bits, raw.channels);
        sd_bus_message_append_array(message, 'y', raw.bytes.data(), raw.bytes.size());
        sd_bus_message_close_container(message);
        sd_bus_message_close_container(message);
    };
}
// A picture of one color.
Raw solid(int side, std::uint8_t red) {
    Raw raw{side, side, side * 4, true, 8, 4, {}};
    for (int i = 0; i < side * side; ++i) {
        raw.bytes.insert(raw.bytes.end(), {red, 20, 30, 255});
    }
    return raw;
}

class NotificationsTest : public BusTest {
  protected:
    void SetUp() override {
        until([&] { return notifications.available(); });
    }
    std::unique_ptr<App> program() { return std::make_unique<App>(*loop, daemon.address()); }
    // Sends it and waits for the answer.
    api::Notification *send(App &from, const Note &note) {
        const auto before = from.ids.size();
        from.send_note(note);
        until([&] { return from.ids.size() > before; });
        return find(from.ids.back());
    }
    api::Notification *send(const Note &note) { return send(*app, note); }
    api::Notification *find(std::uint32_t id) {
        for (auto *item : notifications.all()) {
            if (item->id() == id) {
                return item;
            }
        }
        return nullptr;
    }
    static std::string titles(const std::vector<api::Notification *> &items) {
        std::string text;
        for (auto *item : items) {
            text += item->title() + " ";
        }
        return text;
    }
    std::string popups() { return titles(notifications.popups()); }
    std::string all() { return titles(notifications.all()); }
    // The bus keeps the order: once a new call is answered, all before it is there.
    std::string heard(App &from) {
        bool done = false;
        from.call(from.method(App::server, App::path, App::server, "GetServerInformation"),
                  [&](const Message &) { done = true; });
        until([&] { return done; });
        return from.heard();
    }
    std::string heard() { return heard(*app); }
    std::vector<std::string> capabilities() {
        std::vector<std::string> names;
        bool done = false;
        app->call(app->method(App::server, App::path, App::server, "GetCapabilities"),
                  [&](const Message &reply) {
                      EXPECT_TRUE(reply.read().read(names));
                      done = true;
                  });
        until([&] { return done; });
        return names;
    }

    Notifications notifications{bus};
    std::optional<Source::Hold> hold{std::in_place, notifications};
    std::unique_ptr<App> app = program();
};

TEST_F(NotificationsTest, SaysWhatItIsAndCanDo) {
    std::vector<std::string> words(4);
    bool done = false;
    app->call(app->method(App::server, App::path, App::server, "GetServerInformation"),
              [&](const Message &reply) {
                  auto reader = reply.read();
                  for (auto &word : words) {
                      EXPECT_TRUE(reader.read(word));
                  }
                  done = true;
              });
    until([&] { return done; });
    EXPECT_EQ(words[0], "Minnow");
    EXPECT_FALSE(words[2].empty());
    EXPECT_EQ(words[3], "1.3");

    using Names = std::vector<std::string>;
    EXPECT_EQ(capabilities(), (Names{"actions", "action-icons", "body", "body-markup",
                                     "icon-static", "persistence"}));
    // The rest is up to the config.
    EXPECT_TRUE(notifications.set_history_limit(0));
    EXPECT_FALSE(std::ranges::contains(capabilities(), "persistence"));
    EXPECT_TRUE(notifications.set_shows_links(true));
    EXPECT_TRUE(notifications.set_takes_replies(true));
    EXPECT_TRUE(notifications.set_plays_sounds(true));
    EXPECT_EQ(capabilities(), (Names{"actions", "action-icons", "body", "body-markup",
                                     "icon-static", "body-hyperlinks", "inline-reply", "sound"}));
}

TEST_F(NotificationsTest, ReadsEverything) {
    const auto before = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    auto *item =
        send({.app = "Chat",
              .icon = "chat-icon",
              .title = "Anna\nhas <b>news</b>",
              .body = "Look: <b>new</b> <i>and</i> <u>good</u> <a href=\"https://x.org\">page</a>",
              .actions = {"default", "Open", "yes", "Accept", "no", "Decline"},
              .hints = {{"urgency", value("y", 0)},
                        {"category", value("s", "im.received")},
                        {"desktop-entry", value("s", "org.example.Chat")},
                        {"value", value("i", 40)},
                        {"sound-name", value("s", "message")},
                        {"resident", value("b", 1)},
                        {"image-path", value("s", "/tmp/face.png")},
                        {"sender-pid", value("x", 1234L)},
                        {"x-note", value("s", "hello")},
                        {"x-size", value("d", 0.5)},
                        {"x-on", value("b", 1)}},
              .timeout = 2500});
    ASSERT_NE(item, nullptr);
    EXPECT_EQ(item->app_name(), "Chat");
    EXPECT_EQ(item->app_id(), "org.example.Chat");
    EXPECT_EQ(item->icon(), "chat-icon");
    EXPECT_EQ(item->image(), "/tmp/face.png");
    // The title never has markup.
    EXPECT_EQ(item->title(), "Anna has <b>news</b>");
    EXPECT_EQ(item->body(), "Look: new and good page");
    EXPECT_EQ(item->links(), std::vector<std::string>{"https://x.org"});
    std::string parts;
    for (const auto &part : item->body_parts()) {
        parts += "[" + part.text + (part.weight ? "|" + std::to_string(*part.weight) : "") +
                 (part.italic ? "|italic" : "") + (part.underline ? "|underline" : "") +
                 (part.link ? "|" + *part.link : "") + "]";
    }
    EXPECT_EQ(parts, "[Look: ][new|700][ ][and|italic][ ][good|underline][ ][page|https://x.org]");
    EXPECT_EQ(item->urgency(), Urgency::low);
    EXPECT_EQ(item->category(), "im.received");
    EXPECT_EQ(item->percent(), 40);
    EXPECT_GE(item->time(), before);
    EXPECT_EQ(item->timeout(), 2.5);
    EXPECT_TRUE(item->popup());
    EXPECT_TRUE(item->can_activate());
    EXPECT_FALSE(item->can_reply());
    EXPECT_EQ(item->sound(), "message");
    EXPECT_FALSE(item->silent());
    EXPECT_TRUE(item->resident());
    EXPECT_FALSE(item->transient());
    std::string actions;
    for (const auto &action : item->actions()) {
        actions += action.id + "=" + action.label + action.icon + " ";
    }
    EXPECT_EQ(actions, "yes=Accept no=Decline ");
    EXPECT_EQ(item->hints(), (Data{Data::Table{{"sender-pid", {std::int64_t{1234}}},
                                               {"x-note", {std::string("hello")}},
                                               {"x-on", {true}},
                                               {"x-size", {0.5}}}}));
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, UnderstandsLooseTypes) {
    auto *item =
        send({.icon = "file:///usr/share/a.png",
              .actions = {"media-play", "Play", "/x/y", "Path"},
              .hints = {{"urgency", value("u", 2U)},
                        {"desktop-entry", value("s", "/usr/share/applications/a.b.desktop")},
                        {"value", value("d", 250.0)},
                        {"transient", value("i", 1)},
                        {"suppress-sound", value("s", "yes")},
                        {"action-icons", value("b", 1)},
                        {"sound-file", value("s", "/a.oga")},
                        {"sound-name", value("s", "bell")}}});
    EXPECT_EQ(item->urgency(), Urgency::critical);
    EXPECT_EQ(item->app_id(), "a.b");
    EXPECT_EQ(item->icon(), "file:///usr/share/a.png");
    EXPECT_EQ(item->percent(), 100);
    EXPECT_TRUE(item->transient());
    EXPECT_FALSE(item->silent());
    EXPECT_EQ(item->sound(), "/a.oga");
    EXPECT_EQ(item->actions()[0].icon, "media-play");
    // Programs that play sounds want a path.
    EXPECT_EQ(send({.hints = {{"sound-file", value("s", "file:///b.oga")}}})->sound(), "/b.oga");

    item = send({.actions = {"only-an-id"},
                 .hints = {{"urgency", value("s", "high")},
                           {"value", value("d", std::numeric_limits<double>::quiet_NaN())},
                           {"suppress-sound", value("b", 1)},
                           {"sound-name", value("s", "bell")},
                           {"desktop-entry", value("s", "firefox")},
                           {"image-data", value("s", "nonsense")},
                           {"image-path", value("i", 5)}}});
    EXPECT_EQ(item->urgency(), Urgency::normal);
    EXPECT_EQ(item->percent(), std::nullopt);
    EXPECT_TRUE(item->silent());
    EXPECT_EQ(item->sound(), std::nullopt);
    EXPECT_EQ(item->icon(), "firefox");
    EXPECT_EQ(item->image(), "");
    EXPECT_TRUE(item->actions().empty());
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, OnlyTakesNamesAndPathsForPictures) {
    const auto secret = Picture::create({.icon = "other"});
    for (const auto &name :
         {secret->name(), std::string("http://x/y.png"), std::string("../x"), std::string("a/b"),
          std::string("--option"), std::string("file://host/x"), std::string(10000, 'x')}) {
        auto *item =
            send({.icon = name,
                  .hints = {{"image-path", value("s", name)}, {"sound-name", value("s", name)}}});
        EXPECT_EQ(item->icon(), "") << name;
        EXPECT_EQ(item->image(), "") << name;
        EXPECT_EQ(item->sound(), std::nullopt) << name;
    }
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, ReplacesInPlace) {
    auto *first = send({.title = "1", .actions = {"a", "A"}});
    send({.title = "2"});
    int runs = 0;
    int other_runs = 0;
    std::string log;
    const auto added = notifications.on_added.listen([&](auto *) { log += "added "; });
    const auto changed = notifications.on_changed.listen(
        [&](auto *item) { log += "changed:" + item->title() + " "; });
    effects.add<Watch>(runs, [&] {
        first->read(api::Notification::title_field);
        first->read(api::Notification::actions_field);
    });
    effects.add<Watch>(other_runs, [&] { first->read(api::Notification::icon_field); });
    const auto id = static_cast<std::uint32_t>(first->id());
    EXPECT_EQ(send({.replaces = id, .title = "new"}), first);
    EXPECT_EQ(app->ids.back(), id);
    EXPECT_EQ(popups(), "2 new ");
    EXPECT_TRUE(first->actions().empty());
    Reactor::run_effects();
    // Once for everything that is different, and only for that.
    EXPECT_EQ(runs, 2);
    EXPECT_EQ(other_runs, 1);
    EXPECT_EQ(log, "changed:new ");

    // One that was already in the list only is news again.
    EXPECT_TRUE(first->set_popup(false));
    EXPECT_EQ(popups(), "2 ");
    send({.title = "3"});
    send({.replaces = id, .title = "again"});
    EXPECT_EQ(popups(), "again 3 2 ");
    // An unknown number is kept, as the specification says.
    send({.replaces = 77, .title = "old"});
    EXPECT_EQ(app->ids.back(), 77U);
    EXPECT_EQ(popups(), "old again 3 2 ");
    // Anybody may do it, because scripts have a new connection for each call.
    auto other = program();
    send(*other, {.replaces = 77, .title = "other"});
    EXPECT_EQ(popups(), "other again 3 2 ");
    effects.clear();
    notifications.dismiss_all();
    EXPECT_EQ(heard(*other), "id NotificationClosed(2) ");
}

TEST_F(NotificationsTest, ReplacesThoseWithTheSameTag) {
    const Properties volume = {{"x-canonical-private-synchronous", value("s", "volume")}};
    send({.title = "10%", .hints = volume});
    send({.title = "20%", .hints = volume});
    EXPECT_EQ(app->ids[0], app->ids[1]);
    send({.app = "Other", .title = "other", .hints = volume});
    EXPECT_EQ(popups(), "other 20% ");
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, NumbersAreNotUsedAgain) {
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    send({});
    send({});
    EXPECT_GT(app->ids[0], now - 100);
    EXPECT_EQ(app->ids[1], app->ids[0] + 1);
    // One that a program made up is skipped.
    send({.replaces = app->ids[1] + 1});
    send({});
    EXPECT_EQ(app->ids[3], app->ids[1] + 2);
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, ProgramsTakeThemBack) {
    send({.title = "1"});
    std::string log;
    const auto closed = notifications.on_closed.listen([&](auto *item, NotificationEnd reason) {
        log += item->title() + (reason == NotificationEnd::withdrawn ? " withdrawn" : " ?");
    });
    app->close(app->ids[0]);
    until([&] { return notifications.all().empty(); });
    EXPECT_EQ(heard(), "id ok NotificationClosed(3) ");
    EXPECT_EQ(log, "1 withdrawn");
    app->close(app->ids[0]);
    app->close(0);
    EXPECT_EQ(heard(), "error() error() ");
}

TEST_F(NotificationsTest, PopupsHaveATime) {
    EXPECT_TRUE(notifications.set_timeout(0.2));
    const auto start = Loop::Clock::now();
    send({.title = "default"});
    send({.title = "own", .timeout = 100});
    send({.title = "never", .timeout = 0});
    send({.title = "critical", .hints = {{"urgency", value("y", 2)}}});
    send({.title = "both", .hints = {{"urgency", value("y", 2)}}, .timeout = 100});
    EXPECT_EQ(find(app->ids[0])->timeout(), 0.2);
    EXPECT_EQ(find(app->ids[2])->timeout(), std::nullopt);
    EXPECT_EQ(find(app->ids[3])->timeout(), std::nullopt);
    until([&] { return !popups().contains("own"); });
    EXPECT_GE(Loop::Clock::now() - start, 100ms);
    until([&] { return !popups().contains("default"); });
    EXPECT_GE(Loop::Clock::now() - start, 200ms);
    until([&] { return !popups().contains("both"); });
    EXPECT_EQ(popups(), "critical never ");
    // They are still in the list, so their programs still wait.
    EXPECT_EQ(all(), "both critical never own default ");
    EXPECT_EQ(heard(), "id id id id id ");

    // A change starts the time again.
    send({.replaces = app->ids[2], .title = "never", .timeout = 100});
    until([&] { return popups() == "critical "; });
    // And 0 means that the user decides.
    EXPECT_TRUE(notifications.set_timeout(0));
    EXPECT_EQ(send({})->timeout(), std::nullopt);
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, TimeStandsStillDuringAPause) {
    auto *one = send({.title = "one", .timeout = 150});
    auto *two = send({.title = "two", .timeout = 200});
    EXPECT_TRUE(one->set_paused(true));
    until([&] { return popups() == "one "; });
    // Nothing is left to wait for.
    settle();
    EXPECT_EQ(wakeups(200ms), 0);
    EXPECT_FALSE(two->popup());
    EXPECT_TRUE(notifications.set_paused(true));
    EXPECT_TRUE(one->set_paused(false));
    send({.title = "three", .timeout = 100});
    settle();
    EXPECT_EQ(wakeups(200ms), 0);
    EXPECT_EQ(popups(), "three one ");
    auto start = Loop::Clock::now();
    EXPECT_TRUE(notifications.set_paused(false));
    until([&] { return popups().empty(); });
    // The user gets a moment to look at them.
    EXPECT_GE(Loop::Clock::now() - start, 1s);

    // Or as long as the config says.
    EXPECT_TRUE(notifications.set_resume_timeout(0.3));
    auto *four = send({.title = "four", .timeout = 100});
    EXPECT_TRUE(four->set_paused(true));
    start = Loop::Clock::now();
    EXPECT_TRUE(four->set_paused(false));
    until([&] { return popups().empty(); });
    EXPECT_GE(Loop::Clock::now() - start, 300ms);
    EXPECT_TRUE(notifications.set_resume_timeout(0));
    four = send({.title = "five", .timeout = 60'000});
    EXPECT_TRUE(four->set_paused(true) && four->set_paused(false));
    settle();
    EXPECT_EQ(popups(), "five ");
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, ConfigsDecideHowLong) {
    const auto times = [](api::Notification *item) {
        EXPECT_TRUE(item->set_timeout(item->title() == "short" ? 0.2 : 0));
    };
    const auto added = notifications.on_added.listen(times);
    const auto start = Loop::Clock::now();
    send({.title = "short", .timeout = 60'000});
    auto *item = send({.title = "long", .timeout = 10});
    EXPECT_EQ(item->timeout(), std::nullopt);
    until([&] { return popups() == "long "; });
    EXPECT_GE(Loop::Clock::now() - start, 200ms);
    settle();
    EXPECT_EQ(wakeups(100ms), 0);
    // A new value starts from the beginning.
    EXPECT_TRUE(item->set_timeout(60));
    EXPECT_TRUE(item->set_timeout(0.1));
    until([&] { return popups().empty(); });
    // One that is only in the list stays there.
    EXPECT_TRUE(item->set_timeout(0.01));
    settle();
    EXPECT_EQ(wakeups(50ms), 0);
    EXPECT_EQ(all(), "long short ");
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, PopupsWaitForRoom) {
    EXPECT_TRUE(notifications.set_popup_limit(2));
    int runs = 0;
    std::string seen;
    effects.add<Watch>(runs, [&] {
        notifications.read(Notifications::popups_field);
        notifications.read(Notifications::waiting_field);
        seen = popups() + std::to_string(notifications.waiting());
    });
    const auto start = Loop::Clock::now();
    for (int i = 0; i < 5; ++i) {
        send({.title = std::to_string(i), .timeout = 200});
    }
    auto *last = find(app->ids.back());
    EXPECT_TRUE(last->popup());
    Reactor::run_effects();
    EXPECT_EQ(seen, "1 0 3");
    // Each has all of its time on the screen, two at once.
    until([&] { return popups().contains("4"); });
    EXPECT_GE(Loop::Clock::now() - start, 400ms);
    until([&] { return popups().empty(); });
    EXPECT_GE(Loop::Clock::now() - start, 600ms);
    Reactor::run_effects();
    EXPECT_EQ(seen, "0");
    EXPECT_EQ(all(), "4 3 2 1 0 ");
    effects.clear();
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, SomePopupsNeedTheRoomMore) {
    const Properties critical = {{"urgency", value("y", 2)}};
    const auto state = [&] { return popups() + std::to_string(notifications.waiting()); };
    EXPECT_TRUE(notifications.set_popup_limit(2));
    auto *held = send({.title = "held", .timeout = 60'000});
    auto *normal = send({.title = "normal", .timeout = 60'000});
    EXPECT_TRUE(held->set_paused(true));
    send({.title = "alarm", .hints = critical});
    EXPECT_EQ(state(), "alarm held 1");
    // Not even another one takes the place of what the pointer is on.
    auto *second = send({.title = "alarm2", .hints = critical});
    EXPECT_EQ(state(), "alarm held 2");
    EXPECT_TRUE(held->set_paused(false));
    EXPECT_EQ(state(), "alarm2 alarm 2");
    // Those that were on the screen come back in the order of their arrival.
    second->dismiss();
    EXPECT_EQ(state(), "alarm held 1");
    EXPECT_TRUE(notifications.set_popup_limit(3));
    EXPECT_EQ(state(), "alarm normal held 0");
    EXPECT_TRUE(notifications.set_popup_limit(1));
    EXPECT_EQ(state(), "alarm 2");
    // One that waits can be taken off, and one from the list has to wait.
    EXPECT_TRUE(normal->set_popup(false));
    EXPECT_EQ(state(), "alarm 1");
    EXPECT_TRUE(normal->set_popup(true));
    EXPECT_EQ(state(), "alarm 2");
    EXPECT_TRUE(notifications.set_do_not_disturb(true));
    EXPECT_EQ(state(), "alarm 0");
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, WaitingCostsNoTimeAndNoWakeups) {
    EXPECT_TRUE(notifications.set_popup_limit(1));
    EXPECT_TRUE(notifications.set_resume_timeout(0));
    auto *normal = send({.title = "normal", .timeout = 500});
    auto *alarm = send({.title = "alarm", .hints = {{"urgency", value("y", 2)}}});
    EXPECT_EQ(popups(), "alarm ");
    settle();
    EXPECT_EQ(wakeups(700ms), 0);
    // What was left is still left.
    alarm->dismiss();
    EXPECT_EQ(popups(), "normal ");
    EXPECT_TRUE(normal->popup());
    until([&] { return popups().empty(); });
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, AFloodDoesNotReplaceWhatIsOnTheScreen) {
    EXPECT_TRUE(notifications.set_popup_limit(2));
    send({.title = "first", .timeout = 0});
    send({.title = "second", .timeout = 0});
    for (std::size_t i = 0; i < Notifications::max_popups + 5; ++i) {
        send({.title = std::to_string(i), .timeout = 0});
    }
    EXPECT_EQ(popups(), "second first ");
    EXPECT_EQ(notifications.waiting(), static_cast<int>(Notifications::max_popups) - 2);
    // With room for all, the newest is there and the oldest goes.
    EXPECT_TRUE(notifications.set_popup_limit(100));
    send({.title = "new", .timeout = 0});
    EXPECT_EQ(notifications.waiting(), 0);
    EXPECT_TRUE(popups().starts_with("new "));
    EXPECT_FALSE(popups().contains("first"));
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, WithoutHistoryTheyEndWithTheirPopup) {
    std::string log;
    const auto closed = notifications.on_closed.listen([&](auto *item, NotificationEnd reason) {
        log += item->title() + (reason == NotificationEnd::expired ? " expired " : " ? ");
    });
    send({.title = "short", .hints = {{"transient", value("b", 1)}}, .timeout = 50});
    until([&] { return notifications.all().empty(); });
    EXPECT_TRUE(send({.title = "1"})->set_popup(false));
    EXPECT_EQ(all(), "1 ");
    EXPECT_TRUE(notifications.set_history_limit(0));
    EXPECT_EQ(all(), "");
    send({.title = "2", .timeout = 50});
    until([&] { return notifications.all().empty(); });
    EXPECT_EQ(log, "short expired 1 expired 2 expired ");
    EXPECT_EQ(heard(),
              "id id id NotificationClosed(1) NotificationClosed(1) NotificationClosed(1) ");
}

TEST_F(NotificationsTest, DropsTheOldestUnimportantFirst) {
    EXPECT_TRUE(notifications.set_history_limit(3));
    std::vector<std::unique_ptr<App>> programs;
    const auto keep = [&](const std::string &title, int urgency, const std::string &from) {
        // Scripts have a new connection for each of them.
        auto &sender = *programs.emplace_back(program());
        if (auto *item =
                send(sender,
                     {.app = from, .title = title, .hints = {{"urgency", value("y", urgency)}}})) {
            EXPECT_TRUE(item->set_popup(false));
        }
    };
    keep("critical", 2, "a");
    keep("normal", 1, "b");
    keep("low", 0, "c");
    keep("normal2", 1, "d");
    EXPECT_EQ(all(), "normal2 normal critical ");
    keep("normal3", 1, "e");
    EXPECT_EQ(all(), "normal3 normal2 critical ");
    // One app that takes more than half of the space loses its own.
    keep("flood1", 2, "e");
    EXPECT_EQ(all(), "flood1 normal3 critical ");
    keep("flood2", 2, "e");
    EXPECT_EQ(all(), "flood2 flood1 critical ");
    keep("flood3", 2, "e");
    EXPECT_EQ(all(), "flood3 flood2 critical ");
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, ProgramsCannotHideBehindManyNames) {
    EXPECT_TRUE(notifications.set_history_limit(4));
    const auto friendly = program();
    EXPECT_TRUE(send(*friendly, {.app = "Friend", .title = "hello"})->set_popup(false));
    const Properties critical = {{"urgency", value("y", 2)}};
    for (int i = 0; i < 20; ++i) {
        const auto name = std::to_string(i);
        EXPECT_TRUE(
            send({.app = "App " + name, .title = name, .hints = critical})->set_popup(false));
    }
    EXPECT_EQ(all(), "19 18 17 hello ");
    // The same for what is on the screen.
    send(*friendly, {.app = "Friend", .title = "popup"});
    for (std::size_t i = 0; i < Notifications::max_popups + 20; ++i) {
        send({.app = "App " + std::to_string(i), .hints = critical});
    }
    EXPECT_EQ(notifications.popups().size(), Notifications::max_popups);
    EXPECT_TRUE(popups().ends_with(" popup "));
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, DoNotDisturb) {
    send({.title = "before"});
    send({.title = "alarm", .hints = {{"urgency", value("y", 2)}}});
    EXPECT_TRUE(notifications.set_do_not_disturb(true));
    EXPECT_EQ(popups(), "alarm ");
    std::string log;
    const auto added = notifications.on_added.listen([&](auto *item) {
        log += item->title() + (item->popup() ? "+ " : "- ");
        if (item->title() == "wanted") {
            EXPECT_TRUE(item->set_popup(true));
        }
    });
    send({.title = "quiet"});
    send({.title = "loud", .hints = {{"urgency", value("y", 2)}}});
    send({.title = "gone", .hints = {{"transient", value("b", 1)}}});
    send({.title = "wanted"});
    EXPECT_EQ(log, "quiet- loud+ gone- wanted- ");
    EXPECT_EQ(popups(), "wanted loud alarm ");
    EXPECT_EQ(all(), "wanted loud quiet alarm before ");
    // Old ones do not come back.
    EXPECT_TRUE(notifications.set_do_not_disturb(false));
    EXPECT_EQ(popups(), "wanted loud alarm ");
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, TellsOnlyTheProgramAboutClicks) {
    auto spy = program();
    spy->listen("type='signal',interface='org.freedesktop.Notifications'");
    notifications.activation_token = [] { return std::string("token"); };
    auto *item = send({.actions = {"default", "Open", "b", "B"}});
    item->activate();
    EXPECT_EQ(heard(), "id ActivationToken(token) ActionInvoked(default) NotificationClosed(2) ");
    // The object is there until the loop turns, and does nothing any more.
    item = send({.actions = {"b", "B"}});
    ASSERT_TRUE(item->invoke("b"));
    EXPECT_FALSE(item->invoke("b"));
    item->activate();
    item->dismiss();
    EXPECT_FALSE(item->reply("x"));
    EXPECT_EQ(heard(), "id ActivationToken(token) ActionInvoked(b) NotificationClosed(2) ");

    notifications.activation_token = nullptr;
    item = send({.actions = {"b", "B"}, .hints = {{"resident", value("b", 1)}}});
    EXPECT_FALSE(item->can_activate());
    EXPECT_FALSE(item->invoke("default"));
    EXPECT_FALSE(item->invoke("c"));
    ASSERT_TRUE(item->invoke("b"));
    ASSERT_TRUE(item->invoke("b"));
    item->activate();
    EXPECT_EQ(heard(), "id ActionInvoked(b) ActionInvoked(b) ");
    item->dismiss();
    // Without an action, a click only removes it.
    send({})->activate();
    EXPECT_EQ(heard(), "id NotificationClosed(2) NotificationClosed(2) ");
    EXPECT_EQ(heard(*spy), "");
}

TEST_F(NotificationsTest, SendsAnswers) {
    auto *item = send({.actions = {"inline-reply", "Send"},
                       .hints = {{"x-kde-reply-placeholder-text", value("s", "To Anna")}}});
    EXPECT_TRUE(item->can_reply());
    EXPECT_TRUE(item->actions().empty());
    EXPECT_EQ(item->reply_label(), "Send");
    EXPECT_EQ(item->reply_placeholder(), "To Anna");
    EXPECT_FALSE(item->reply(std::string(100'000, 'x')));
    ASSERT_TRUE(item->reply("yes\n\xff!"));
    EXPECT_EQ(heard(), "id NotificationReplied(yes\n\ufffd!) NotificationClosed(2) ");
    // Our connection has survived that.
    EXPECT_TRUE(notifications.available());
    EXPECT_FALSE(send({})->reply("x"));
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, OffersNothingWhenTheProgramIsGone) {
    auto other = program();
    auto *item =
        send(*other, {.title = "kept", .actions = {"default", "", "a", "A", "inline-reply", "R"}});
    EXPECT_TRUE(item->can_activate() && item->can_reply());
    int runs = 0;
    effects.add<Watch>(runs, [&] { item->read(api::Notification::actions_field); });
    other.reset();
    until([&] { return item->actions().empty(); });
    EXPECT_FALSE(item->can_activate() || item->can_reply());
    Reactor::run_effects();
    EXPECT_EQ(runs, 2);
    EXPECT_EQ(all(), "kept ");
    effects.clear();
    item->activate();
    EXPECT_EQ(all(), "");
    // It may also be gone before we ask.
    other = program();
    other->send_note({.title = "fast", .actions = {"a", "A"}});
    other.reset();
    until([&] { return all() == "fast " && notifications.all()[0]->actions().empty(); });
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, GroupsByApp) {
    const Properties entry = {{"desktop-entry", value("s", "chat")}};
    send({.app = "Chat", .icon = "i", .title = "1", .hints = entry});
    send({.app = "Mail", .title = "2"});
    send({.app = "Chat!", .icon = "i", .title = "3", .hints = entry});
    std::string text;
    for (const auto &group : notifications.groups()) {
        text +=
            group.id + "(" + group.name + "," + group.icon + "): " + titles(group.notifications);
    }
    EXPECT_EQ(text, "chat(Chat!,i): 3 1 Mail(Mail,): 2 ");
    int runs = 0;
    effects.add<Watch>(runs, [&] { notifications.read(Notifications::groups_field); });
    send({.app = "Third", .replaces = app->ids[1], .title = "2"});
    Reactor::run_effects();
    EXPECT_EQ(runs, 2);
    // Groups show the name and the icon of the newest one, and those can change too.
    send({.app = "New", .replaces = app->ids[2], .icon = "i", .title = "3", .hints = entry});
    Reactor::run_effects();
    EXPECT_EQ(runs, 3);
    send({.app = "New", .replaces = app->ids[2], .icon = "j", .title = "3", .hints = entry});
    Reactor::run_effects();
    EXPECT_EQ(runs, 4);
    EXPECT_EQ(notifications.groups()[0].name + notifications.groups()[0].icon, "Newj");
    // Anything else is up to the notification itself.
    send({.app = "New", .replaces = app->ids[2], .icon = "j", .title = "4", .hints = entry});
    Reactor::run_effects();
    EXPECT_EQ(runs, 4);
    effects.clear();
    notifications.dismiss_all();
}

// The first pixel of what is shown.
std::uint32_t color(const std::string &name) {
    const auto picture = Picture::find(name);
    return picture ? picture->content().pixels->data.at(0) : 0;
}

TEST_F(NotificationsTest, KeepsPicturesSmall) {
    auto *item = send(
        {.icon = "icon",
         .hints = {{"image-data", pixels(solid(400, 10))}, {"image-path", value("s", "/x.png")}}});
    auto picture = Picture::find(item->image());
    ASSERT_TRUE(picture);
    EXPECT_EQ(picture->content().pixels->width, 128);
    EXPECT_EQ(picture->content().pixels->height, 128);
    EXPECT_EQ(color(item->image()), 0xff0a141eU);
    const auto name = item->image();
    // The same picture again takes no more memory.
    EXPECT_EQ(send({.hints = {{"image-data", pixels(solid(400, 10))}}})->image(), name);
    EXPECT_TRUE(notifications.set_image_size(16));
    item = send({.hints = {{"image_data", pixels(solid(400, 10))}}});
    EXPECT_NE(item->image(), name);
    EXPECT_EQ(Picture::find(item->image())->content().pixels->width, 16);
    picture = nullptr;
    notifications.dismiss_all();
    settle();
    EXPECT_FALSE(Picture::find(name));
}

TEST_F(NotificationsTest, ReadsRowsWithGaps) {
    // Two rows of one pixel, three bytes each. The last one ends early.
    const Raw rgb{1, 2, 4, false, 8, 3, {1, 2, 3, 99, 4, 5, 6}};
    auto *item = send({.hints = {{"icon_data", pixels(rgb)}}});
    EXPECT_EQ(Picture::find(item->image())->content().pixels->data,
              (std::vector<std::uint32_t>{0xff010203, 0xff040506}));
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, FallsBackFromBrokenPictures) {
    const std::vector<std::uint8_t> bytes(16, 1);
    constexpr int large = std::numeric_limits<int>::max();
    for (const auto &raw :
         {Raw{2, 2, 8, true, 16, 4, bytes}, Raw{2, 2, 8, true, 8, 3, bytes},
          Raw{2, 2, 8, false, 8, 4, bytes}, Raw{3, 2, 8, true, 8, 4, bytes},
          Raw{2, 3, 8, true, 8, 4, bytes}, Raw{2, 2, -8, true, 8, 4, bytes},
          Raw{0, 0, 0, true, 8, 4, {}}, Raw{-1, -1, -4, true, 8, 4, bytes},
          Raw{large, large, large, true, 8, 4, bytes}, Raw{2, 2, 4, true, 8, 4, bytes}}) {
        auto *item =
            send({.hints = {{"image-data", pixels(raw)}, {"image-path", value("s", "face")}}});
        EXPECT_EQ(item->image(), "face") << raw.width << " x " << raw.height;
        EXPECT_EQ(send({.hints = {{"image-data", pixels(raw)}}})->image(), "");
    }
    // The old kind only counts if there is nothing better.
    auto *item =
        send({.hints = {{"icon_data", pixels(solid(2, 5))}, {"image-path", value("s", "face")}}});
    EXPECT_EQ(item->image(), "face");
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, PicturesHaveALimitTogether) {
    EXPECT_TRUE(notifications.set_image_size(512));
    // One megabyte each.
    for (int i = 0; i < 4; ++i) {
        send({.hints = {{"image-data", pixels(solid(512, static_cast<std::uint8_t>(i)))}}});
    }
    const auto pictures = [&] {
        std::string text;
        for (auto *item : notifications.all()) {
            text += item->image().empty() ? '-' : '+';
        }
        return text;
    };
    EXPECT_EQ(pictures(), "++++");
    // The first to lose theirs are not on the screen.
    EXPECT_TRUE(notifications.all()[1]->set_popup(false));
    send({.hints = {{"image-data", pixels(solid(512, 100))}}});
    EXPECT_EQ(pictures(), "++-++");
    send({.hints = {{"image-data", pixels(solid(512, 101))}}});
    EXPECT_EQ(pictures(), "+++-+-");
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, SurvivesAFlood) {
    send({.app = "Friend", .title = "important"});
    int events = 0;
    const auto added = notifications.on_added.listen([&](auto *) { ++events; });
    constexpr int count = 3000;
    for (int i = 0; i < count; ++i) {
        app->send_note({.app = "Flood",
                        .title = std::to_string(i),
                        .body = std::string(5000, 'x'),
                        .timeout = i % 3});
        // The bus allows 128 open calls.
        until([&] { return app->ids.size() + 100 > static_cast<std::size_t>(i); });
    }
    until([&] { return app->ids.size() == count + 1; });
    EXPECT_EQ(events, count);
    EXPECT_LE(notifications.popups().size(), Notifications::max_popups);
    EXPECT_LE(notifications.all().size(),
              Notifications::max_popups + static_cast<std::size_t>(notifications.history_limit()));
    EXPECT_TRUE(all().contains("important"));
    EXPECT_TRUE(all().starts_with(std::to_string(count - 1) + " "));

    // A program does not have to wait for answers.
    for (int i = 0; i < count; ++i) {
        auto message = app->method(App::server, App::path, App::server, "Notify");
        message.add("susssasa{sv}i", "Flood", 0U, "", "quiet", "", 0, 0, -1);
        sd_bus_message_set_expect_reply(message.get(), 0);
        app->send(message);
    }
    until([&] { return events == 2 * count; });
    EXPECT_LE(notifications.all().size(),
              Notifications::max_popups + static_cast<std::size_t>(notifications.history_limit()));
    EXPECT_TRUE(all().contains("important"));
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, CutsWhatIsTooLong) {
    const std::string huge(3'000'000, 'x');
    std::vector<std::string> actions;
    for (int i = 0; i < 5000; ++i) {
        actions.insert(actions.end(), {"id" + std::to_string(i % 4000), huge.substr(0, 500)});
    }
    actions.insert(actions.begin(), {huge.substr(0, 500), "too long"});
    Properties hints = {{"category", value("s", huge)},
                        {"desktop-entry", value("s", huge)},
                        {"x-big", value("s", huge)},
                        {huge.substr(0, 1000), value("s", "x")}};
    for (int i = 0; i < 5000; ++i) {
        hints["x-" + std::to_string(i)] = value("i", i);
    }
    auto *item = send({.app = huge,
                       .icon = huge,
                       .title = huge,
                       .body = huge,
                       .actions = actions,
                       .hints = hints});
    EXPECT_EQ(item->app_name().size(), limits::name);
    EXPECT_EQ(item->icon(), "");
    EXPECT_EQ(item->title().size(), limits::notification_title);
    EXPECT_EQ(item->body().size(), limits::notification_body);
    EXPECT_EQ(item->category().size(), limits::name);
    EXPECT_EQ(item->app_id(), "");
    ASSERT_EQ(item->actions().size(), 16U);
    EXPECT_EQ(item->actions()[0].id, "id0");
    EXPECT_EQ(item->actions()[0].label.size(), limits::name);
    const auto data = item->hints();
    EXPECT_LT(std::get<Data::Table>(data.value).size(), 100U);
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, HandlersMayDoAnything) {
    std::vector<Signal<api::Notification *>::Listener> listeners;
    listeners.push_back(notifications.on_added.listen([&](auto *item) {
        item->dismiss();
        notifications.dismiss_all();
    }));
    // The next one still gets a notification that exists.
    std::string log;
    listeners.push_back(
        notifications.on_added.listen([&](auto *item) { log += item->title() + " "; }));
    const auto closed = notifications.on_closed.listen([&](auto *item, NotificationEnd) {
        item->dismiss();
        EXPECT_TRUE(item->set_popup(true));
        notifications.dismiss_all();
        log += "closed ";
    });
    send({.title = "1"});
    EXPECT_EQ(all(), "");
    EXPECT_EQ(log, "closed 1 ");
    EXPECT_EQ(heard(), "id NotificationClosed(2) ");
}

TEST_F(NotificationsTest, KeepsItsLimitsWhateverHandlersDo) {
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): a failure must be repeatable
    std::mt19937 random(1);
    const auto below = [&](std::size_t limit) { return random() % limit; };
    int depth = 0;
    const auto interfere = [&](api::Notification *item) {
        if (depth == 3) {
            return;
        }
        ++depth;
        const auto all = notifications.all();
        auto *other = all.empty() ? item : all[below(all.size())];
        switch (below(9)) {
        case 0:
            item->dismiss();
            break;
        case 1:
            EXPECT_TRUE(other->set_popup(below(2) == 0));
            break;
        case 2:
            EXPECT_TRUE(other->set_paused(below(2) == 0));
            break;
        case 3:
            EXPECT_TRUE(notifications.set_popup_limit(static_cast<int>(below(4)) + 1));
            break;
        case 4:
            EXPECT_TRUE(notifications.set_history_limit(static_cast<int>(below(5))));
            break;
        case 5:
            EXPECT_TRUE(notifications.set_do_not_disturb(below(3) == 0));
            break;
        case 6:
            EXPECT_TRUE(other->set_timeout(static_cast<double>(below(3)) / 1000));
            break;
        default:
            break;
        }
        --depth;
    };
    const auto added = notifications.on_added.listen(interfere);
    const auto changed = notifications.on_changed.listen(interfere);
    const auto closed = notifications.on_closed.listen([&](auto *item, auto) { interfere(item); });
    std::size_t sent = 0;
    for (int i = 0; i < 300; ++i) {
        for (int each = 0; each < 5; ++each, ++sent) {
            app->send_note({.replaces = below(3) == 0 && !app->ids.empty() ? app->ids.back() : 0,
                            .hints = {{"urgency", value("y", static_cast<int>(below(3)))},
                                      {"transient", value("b", static_cast<int>(below(4) == 0))}},
                            .timeout = static_cast<int>(below(4)) - 1});
        }
        until([&] { return app->ids.size() == sent; });
        const auto shown = notifications.popups().size();
        const auto room = static_cast<std::size_t>(notifications.popup_limit());
        const auto wanted = static_cast<std::size_t>(
            std::ranges::count_if(notifications.all(), [](auto *item) { return item->popup(); }));
        ASSERT_EQ(shown, std::min(wanted, room)) << i;
        ASSERT_EQ(static_cast<std::size_t>(notifications.waiting()), wanted - shown) << i;
        ASSERT_LE(notifications.all().size() - wanted,
                  static_cast<std::size_t>(notifications.history_limit()))
            << i;
    }
    depth = 3;
    notifications.dismiss_all();
}

// Runs a program from the system on the private bus, and collects what it prints.
class Tool {
  public:
    Tool(const Daemon &daemon, const std::string &command)
        : thread_([this, line = "DBUS_SESSION_BUS_ADDRESS='" + daemon.address() + "' " + command +
                                " 2>&1"] {
              auto *pipe = popen(line.c_str(), "r");
              for (int byte = 0; pipe && (byte = fgetc(pipe)) != EOF;) {
                  output_ += static_cast<char>(byte);
              }
              result_ = pipe ? pclose(pipe) : -1;
              done_ = true;
          }) {}
    bool done() const { return done_; }
    std::string output() {
        thread_.join();
        EXPECT_EQ(result_, 0) << output_;
        return output_;
    }
    static bool exists(const std::string &name) {
        return std::filesystem::exists("/usr/bin/" + name);
    }

  private:
    std::string output_;
    int result_ = 0;
    std::atomic<bool> done_ = false;
    std::thread thread_;
};

TEST_F(NotificationsTest, WorksWithNotifySend) {
    if (!Tool::exists("notify-send")) {
        GTEST_SKIP() << "notify-send is not installed";
    }
    Tool wait(daemon, "notify-send --wait -a Tool -u critical -c mail -i mail-unread -t 60000 "
                      "-h int:value:30 -h string:x-key:text -A yes=Accept -A no=Decline "
                      "'A title' 'Some <b>bold</b> text'");
    until([&] { return !notifications.all().empty(); });
    auto *item = notifications.all()[0];
    EXPECT_EQ(item->app_name() + "|" + item->title() + "|" + item->body() + "|" + item->category() +
                  "|" + item->image(),
              "Tool|A title|Some bold text|mail|mail-unread");
    EXPECT_EQ(item->urgency(), Urgency::critical);
    EXPECT_EQ(item->percent(), 30);
    EXPECT_EQ(item->timeout(), 60);
    ASSERT_EQ(item->actions().size(), 2U);
    ASSERT_TRUE(item->invoke("no"));
    until([&] { return wait.done(); });
    EXPECT_EQ(wait.output(), "no\n");
    EXPECT_EQ(all(), "");

    Tool first(daemon, "notify-send -p one");
    until([&] { return first.done(); });
    Tool second(daemon, "notify-send -r " + std::to_string(std::stoul(first.output())) + " two");
    until([&] { return second.done(); });
    second.output();
    EXPECT_EQ(all(), "two ");
    notifications.dismiss_all();
}

// Whether a script that waits goes on depends on who keeps the notification.
TEST_F(NotificationsTest, NotifySendWaitsAsLongAsItIsInTheList) {
    if (!Tool::exists("notify-send")) {
        GTEST_SKIP() << "notify-send is not installed";
    }
    EXPECT_TRUE(notifications.set_timeout(0.1));
    const auto wait_for_list = [&] {
        until([&] { return !notifications.all().empty(); });
        until([&] { return popups().empty(); });
    };
    Tool kept(daemon, "notify-send --wait -A yes=Accept kept");
    wait_for_list();
    settle();
    EXPECT_FALSE(kept.done());
    // A click in the list still reaches it.
    ASSERT_EQ(all(), "kept ");
    EXPECT_TRUE(notifications.all()[0]->invoke("yes"));
    until([&] { return kept.done(); });
    EXPECT_EQ(kept.output(), "yes\n");

    // With a time of its own it does not wait for us, and the notification stays.
    Tool timed(daemon, "notify-send --wait -t 300 timed");
    until([&] { return timed.done(); });
    timed.output();
    EXPECT_EQ(all(), "timed ");
    notifications.dismiss_all();

    Tool transient(daemon, "notify-send --wait --transient short");
    until([&] { return transient.done(); });
    EXPECT_EQ(transient.output(), "");
    EXPECT_TRUE(notifications.set_history_limit(0));
    Tool unkept(daemon, "notify-send --wait short");
    until([&] { return unkept.done(); });
    EXPECT_EQ(unkept.output(), "");
    EXPECT_EQ(all(), "");
}

TEST_F(NotificationsTest, WorksWithGdbus) {
    if (!Tool::exists("gdbus")) {
        GTEST_SKIP() << "gdbus is not installed";
    }
    const std::string call = "gdbus call --session --dest org.freedesktop.Notifications "
                             "--object-path /org/freedesktop/Notifications --method "
                             "org.freedesktop.Notifications.";
    Tool notify(daemon, call + "Notify App 0 icon Title Body '[]' '{\"urgency\": <byte 0>}' 0");
    until([&] { return notify.done(); });
    ASSERT_EQ(all(), "Title ");
    const auto id = std::to_string(notifications.all()[0]->id());
    EXPECT_EQ(notify.output(), "(uint32 " + id + ",)\n");
    Tool close(daemon, call + "CloseNotification " + id);
    until([&] { return close.done(); });
    EXPECT_EQ(close.output(), "()\n");
    EXPECT_EQ(all(), "");
    // What we offer is described for tools like this one.
    Tool introspect(daemon, "gdbus introspect --session --dest org.freedesktop.Notifications "
                            "--object-path /org/freedesktop/Notifications");
    until([&] { return introspect.done(); });
    EXPECT_TRUE(introspect.output().contains("NotificationReplied"));
}

TEST_F(NotificationsTest, WaitsForAnotherServer) {
    hold.reset();
    Reactor::stop_unused_services();
    settle();
    std::string problems;
    notifications.on_problem = [&](const Error &error) { problems += error.message; };
    auto mako =
        std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{App::server});
    mako->on_call = [&](const Message &call) {
        EXPECT_EQ(call.member(), "GetServerInformation");
        mako->send(Bus::answer(call).add("ssss", "mako", "x", "1", "1.2"));
        return true;
    };
    hold.emplace(notifications);
    until([&] { return notifications.blocked_by().has_value(); });
    EXPECT_FALSE(notifications.available());
    EXPECT_EQ(notifications.blocked_by(), "mako");
    EXPECT_EQ(problems, "Notifications go to mako, because it was there first. Minnow takes over "
                        "when it ends.");
    mako.reset();
    until([&] { return notifications.available(); });
    EXPECT_EQ(notifications.blocked_by(), std::nullopt);
    send({.title = "ours"});
    EXPECT_EQ(all(), "ours ");
    notifications.dismiss_all();
}

TEST_F(NotificationsTest, NamesAServerThatDoesNotAnswer) {
    hold.reset();
    Reactor::stop_unused_services();
    settle();
    auto strange =
        std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{App::server});
    hold.emplace(notifications);
    until([&] { return notifications.blocked_by().has_value(); });
    EXPECT_EQ(notifications.blocked_by(), "");
    strange.reset();
    until([&] { return notifications.available(); });
}

TEST_F(NotificationsTest, GivesTheNameBack) {
    send({.title = "open"});
    EXPECT_TRUE(notifications.set_history_limit(7));
    hold.reset();
    Reactor::stop_unused_services();
    EXPECT_EQ(heard(), "id NotificationClosed(4) ");
    EXPECT_FALSE(notifications.available());
    EXPECT_TRUE(notifications.all().empty());
    // Now anybody else can have it. The peer checks that it got it.
    {
        const Peer other(*loop, daemon.address(), {App::server});
    }
    settle();
    hold.emplace(notifications);
    until([&] { return notifications.available(); });
    EXPECT_EQ(notifications.history_limit(), 7);
}

TEST_F(NotificationsTest, SurvivesANewBus) {
    send({.title = "old", .actions = {"a", "A"}});
    app.reset();
    daemon.stop();
    until([&] { return !notifications.available(); });
    EXPECT_EQ(all(), "old ");
    EXPECT_TRUE(notifications.all()[0]->actions().empty());
    EXPECT_TRUE(notifications.all()[0]->set_popup(false));
    daemon.start();
    until([&] { return notifications.available(); });
    app = program();
    send({.title = "new"});
    EXPECT_EQ(all(), "new old ");
    notifications.dismiss_all();
}

} // namespace
} // namespace minnow
