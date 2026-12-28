#include "service/tray.hpp"

#include "base/picture.hpp"
#include "fake_bus.hpp"

#include <gtest/gtest.h>
#include <set>

namespace minnow {
namespace {

using namespace test;

constexpr const char *watcher = "org.kde.StatusNotifierWatcher";
constexpr const char *watcher_path = "/StatusNotifierWatcher";
constexpr const char *item_interface = "org.kde.StatusNotifierItem";
constexpr const char *menu_interface = "com.canonical.dbusmenu";
const std::string item_path = "/StatusNotifierItem";

struct Map {
    int width, height;
    std::vector<std::uint8_t> bytes;
};
Map solid(int side, std::array<std::uint8_t, 4> pixel) {
    Map map{side, side, {}};
    for (int i = 0; i < side * side; ++i) {
        map.bytes.insert(map.bytes.end(), pixel.begin(), pixel.end());
    }
    return map;
}
Value pixmaps(std::vector<Map> maps) {
    return [maps = std::move(maps)](sd_bus_message *message) {
        sd_bus_message_open_container(message, 'v', "a(iiay)");
        sd_bus_message_open_container(message, 'a', "(iiay)");
        for (const auto &map : maps) {
            sd_bus_message_open_container(message, 'r', "iiay");
            sd_bus_message_append(message, "ii", map.width, map.height);
            sd_bus_message_append_array(message, 'y', map.bytes.data(), map.bytes.size());
            sd_bus_message_close_container(message);
        }
        sd_bus_message_close_container(message);
        sd_bus_message_close_container(message);
    };
}
Value tooltip(const std::string &title, const std::string &text) {
    return [=](sd_bus_message *message) {
        sd_bus_message_append(message, "v", "(sa(iiay)ss)", "", 0U, title.c_str(), text.c_str());
    };
}

// A program with icons and a menu.
class App : public Peer {
  public:
    App(Loop &loop, const std::string &address, const std::vector<std::string> &names = {})
        : Peer(loop, address, names) {
        on_call = [this](const Message &call) { return receive(call); };
    }
    void show(const std::string &argument) {
        call(method(watcher, watcher_path, watcher, "RegisterStatusNotifierItem")
                 .add("s", argument.c_str()),
             [this](const Message &reply) {
                 registered +=
                     sd_bus_message_is_method_error(reply.get(), nullptr) ? "no " : "yes ";
             });
    }
    void announce(const char *member) const { send(signal(item_path, item_interface, member)); }
    bool receive(const Message &call) {
        const auto member = std::string(call.member());
        auto reader = call.read();
        if (call.interface() == item_interface) {
            if (unsupported.contains(member)) {
                refuse(call, SD_BUS_ERROR_UNKNOWN_METHOD);
                return true;
            }
            std::string text;
            std::int32_t x = 0;
            std::int32_t y = 0;
            if (reader.read(text)) {
                log += member + "(" + text + ") ";
            } else if (reader.read(x) && (reader.read(y) || reader.read(text))) {
                log += member + "(" + std::to_string(x) + "," +
                       (text.empty() ? std::to_string(y) : text) + ") ";
            }
            answer(call);
            return true;
        }
        if (call.interface() != menu_interface || !has_menu) {
            return false;
        }
        std::int32_t id = 0;
        reader.read(id);
        if (member == "Event") {
            std::string event;
            reader.read(event);
            log += event + "(" + std::to_string(id) + ") ";
        } else if (member == "AboutToShow") {
            log += "prepare(" + std::to_string(id) + ") ";
            if (prepares) {
                send(Bus::answer(call).add("b", 0));
            }
        } else if (member == "GetLayout") {
            ++layouts;
            std::int32_t depth = 0;
            reader.read(depth);
            EXPECT_EQ(depth, 1);
            auto reply = Bus::answer(call).add("u", 1U);
            reply.open('r', "ia{sv}av").add("i", id);
            append(reply, Properties{});
            reply.open('a', "v");
            for (const auto &[child, properties] : menu[id]) {
                reply.open('v', "(ia{sv}av)").open('r', "ia{sv}av").add("i", child);
                append(reply, properties);
                reply.add("av", 0U).close().close();
            }
            send(reply.close().close());
        }
        return true;
    }

    std::string registered;
    std::string log;
    std::set<std::string> unsupported;
    bool has_menu = true;
    bool prepares = true;
    int layouts = 0;
    std::map<std::int32_t, std::vector<std::pair<std::int32_t, Properties>>> menu;
};

class TrayTest : public BusTest {
  protected:
    std::unique_ptr<App> start_app(const std::string &id, const Properties &more = {},
                                   const std::vector<std::string> &names = {}) {
        auto app = std::make_unique<App>(*loop, daemon.address(), names);
        app->objects[item_path][item_interface] = {{"Id", value("s", id)},
                                                   {"Title", value("s", id + " title")},
                                                   {"Status", value("s", "Active")},
                                                   {"IconName", value("s", id + "-icon")},
                                                   {"Menu", value("o", "/menu")}};
        for (const auto &[name, value] : more) {
            app->objects[item_path][item_interface][name] = value;
        }
        app->menu[0] = {
            {1, {{"label", value("s", "_Open")}}},
            {2, {{"type", value("s", "separator")}}},
            {3,
             {{"label", value("s", "Mute")},
              {"toggle-type", value("s", "checkmark")},
              {"toggle-state", value("i", 1)}}},
            {4, {{"label", value("s", "More")}, {"children-display", value("s", "submenu")}}}};
        app->menu[4] = {{5, {{"label", value("s", "Inner")}}}};
        return app;
    }
    // A program whose icon is shown.
    std::unique_ptr<App> show(const std::string &id, const Properties &more = {}) {
        auto app = start_app(id, more);
        app->show(app->name());
        until([&] { return find(id) != nullptr; });
        return app;
    }
    api::TrayItem *find(const std::string &id) {
        const auto items = tray.items();
        const auto found =
            std::ranges::find_if(items, [&](api::TrayItem *item) { return item->app_id() == id; });
        return found == items.end() ? nullptr : *found;
    }
    std::string ids() {
        std::string text;
        for (auto *item : tray.items()) {
            text += item->app_id() + " ";
        }
        return text;
    }
    static std::string labels(const std::vector<api::MenuEntry *> &entries) {
        std::string text;
        for (auto *entry : entries) {
            text += (entry->separator() ? "---" : entry->label()) + " ";
        }
        return text;
    }
    std::string registered(Peer &peer) {
        std::string text;
        bool done = false;
        peer.call(peer.method(watcher, watcher_path, "org.freedesktop.DBus.Properties", "Get")
                      .add("ss", watcher, "RegisteredStatusNotifierItems"),
                  [&](const Message &reply) {
                      std::vector<std::string> items;
                      auto reader = reply.read();
                      reader.inside([&](Reader &) { reader.read(items); });
                      for (const auto &item : items) {
                          text += item + " ";
                      }
                      done = true;
                  });
        until([&] { return done; });
        return text;
    }

    Tray tray{bus};
    std::optional<Source::Hold> hold{std::in_place, tray};
};

TEST_F(TrayTest, AcceptsEveryWayToRegister) {
    settle();
    const auto one = start_app("one");
    const auto two = start_app("two");
    two->objects["/org/ayatana/two"] = two->objects[item_path];
    const auto three = start_app("three", {}, {"org.example.Three"});
    const auto four = start_app("four");
    one->show(one->name());
    two->show("/org/ayatana/two");
    three->show("org.example.Three");
    four->show(four->name() + item_path);
    four->show(four->name() + item_path);
    until([&] { return tray.items().size() == 4; });
    EXPECT_EQ(find("one")->id(), one->name() + item_path);
    EXPECT_EQ(find("two")->id(), two->name() + "/org/ayatana/two");
    EXPECT_EQ(find("three")->id(), "org.example.Three" + item_path);
    for (const char *text : {"", "no name", "org.example.X/bad//path", "/", ":1.5/a/"}) {
        one->show(text);
    }
    // Without a text it is the usual icon of the sender. "/" is a valid path, but
    // there is nothing.
    until([&] { return one->registered == "yes yes no no yes no "; });
    settle();
    EXPECT_EQ(tray.items().size(), 4U);
}

TEST_F(TrayTest, IsAWatcherForOthers) {
    settle();
    Peer other(*loop, daemon.address());
    other.listen("interface='org.kde.StatusNotifierWatcher'");
    auto app = start_app("one");
    app->objects["/second"] = app->objects[item_path];
    app->show(item_path);
    app->show("/second");
    until([&] { return tray.items().size() == 2; });
    const auto first = app->name() + item_path;
    const auto second = app->name() + "/second";
    EXPECT_EQ(registered(other), first + " " + second + " ");
    app.reset();
    until([&] { return tray.items().empty() && registered(other).empty(); });
    std::string seen;
    for (const auto &signal : other.signals) {
        if (!signal.member().starts_with("StatusNotifierItem")) {
            continue;
        }
        std::string item;
        signal.read().read(item);
        seen += std::string(signal.member().substr(18)) + (item == first    ? " 1 "
                                                           : item == second ? " 2 "
                                                                            : " ");
    }
    EXPECT_EQ(seen, "Registered 1 Registered 2 Unregistered 1 Unregistered 2 ");

    bool host = false;
    other.call(other.method(watcher, watcher_path, "org.freedesktop.DBus.Properties", "Get")
                   .add("ss", watcher, "IsStatusNotifierHostRegistered"),
               [&](const Message &reply) {
                   auto reader = reply.read();
                   reader.inside([&](Reader &) { reader.read(host); });
               });
    until([&] { return host; });
}

TEST_F(TrayTest, LeavesNothingBehindWhenUnused) {
    settle();
    const auto app = show("one");
    hold.reset();
    Reactor::stop_unused_services();
    settle();
    EXPECT_TRUE(tray.items().empty());
    app->registered.clear();
    app->show(app->name());
    until([&] { return app->registered == "no "; });
    const auto calls = app->calls.size();
    app->announce("NewIcon");
    settle();
    EXPECT_EQ(app->calls.size(), calls);
    // And everything works again afterwards.
    hold.emplace(tray);
    settle();
    app->show(app->name());
    until([&] { return find("one") != nullptr; });
}

TEST_F(TrayTest, SharesTheTrayWithAnotherWatcher) {
    hold.reset();
    Reactor::stop_unused_services();
    settle();
    auto app = start_app("one");
    auto late = start_app("late");
    auto foreign =
        std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{watcher});
    foreign->objects[watcher_path][watcher] = {
        {"RegisteredStatusNotifierItems", value("as", 1, app->name().c_str())}};
    hold.emplace(tray);
    until([&] { return find("one") != nullptr; });
    EXPECT_EQ(foreign->count("org.kde.StatusNotifierWatcher.RegisterStatusNotifierHost"), 1U);
    foreign->send(foreign->signal(watcher_path, watcher, "StatusNotifierItemRegistered")
                      .add("s", (late->name() + item_path).c_str()));
    until([&] { return find("late") != nullptr; });
    foreign->send(foreign->signal(watcher_path, watcher, "StatusNotifierItemUnregistered")
                      .add("s", (late->name() + item_path).c_str()));
    until([&] { return find("late") == nullptr; });

    // When it dies, we take over and keep what is there.
    auto *item = find("one");
    foreign.reset();
    until([&] { return registered(*app) == app->name() + item_path + " "; });
    settle();
    EXPECT_EQ(find("one"), item);
    late->show(late->name());
    until([&] { return find("late") != nullptr; });
}

TEST_F(TrayTest, KeepsIconsOfProgramsThatRestartQuickly) {
    settle();
    const std::string name = "org.kde.StatusNotifierItem-1-1";
    const auto app = start_app("one", {}, {name});
    app->show(name);
    until([&] { return find("one") != nullptr; });
    // All of this arrives at once.
    const auto daemon_method = [&](const char *member) {
        return app->method("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                           member);
    };
    app->registered.clear();
    app->send(daemon_method("ReleaseName").add("s", name.c_str()));
    app->send(daemon_method("RequestName").add("su", name.c_str(), 0U));
    app->show(name);
    until([&] { return app->registered == "yes "; });
    wakeups(200ms);
    EXPECT_TRUE(find("one"));
    EXPECT_EQ(registered(*app), name + item_path + " ");

    // The same with a watcher that is not ours.
    hold.reset();
    Reactor::stop_unused_services();
    settle();
    Peer foreign(*loop, daemon.address(), {watcher});
    foreign.objects[watcher_path][watcher] = {
        {"RegisteredStatusNotifierItems", value("as", 1, name.c_str())}};
    hold.emplace(tray);
    until([&] { return find("one") != nullptr; });
    for (const char *signal : {"StatusNotifierItemUnregistered", "StatusNotifierItemRegistered"}) {
        foreign.send(foreign.signal(watcher_path, watcher, signal).add("s", name.c_str()));
    }
    wakeups(200ms);
    EXPECT_TRUE(find("one"));
}

TEST_F(TrayTest, ShowsWhatProgramsSay) {
    settle();
    const auto app = show("one", {{"ToolTip", tooltip("Title", "<b>3</b> new &amp; <br/>unread")},
                                  {"XAyatanaLabel", value("s", "12%")}});
    auto *item = find("one");
    EXPECT_EQ(item->name(), "one title");
    EXPECT_EQ(item->tooltip(), "Title\n3 new & \nunread");
    EXPECT_EQ(item->title(), "one title");
    EXPECT_EQ(item->tooltip_title(), "Title");
    EXPECT_EQ(item->tooltip_text(), "3 new & \nunread");
    EXPECT_EQ(item->label(), "12%");
    EXPECT_EQ(item->status(), api::TrayStatus::active);
    EXPECT_EQ(item->icon(), "one-icon");
    EXPECT_EQ(item->overlay(), "");
    EXPECT_TRUE(item->has_menu());

    auto &properties = app->objects[item_path][item_interface];
    int runs = 0;
    effects.add<Watch>(runs, [&] {
        item->read(api::TrayItem::name_field);
        item->read(api::TrayItem::status_field);
    });
    const auto question = "GetAll " + item_path;
    const auto before = app->count(question);
    properties["Title"] = value("s", "");
    properties["Status"] = value("s", "My VPN server");
    properties["Menu"] = value("o", "/NO_DBUSMENU");
    // Programs announce every part.
    for (const char *signal : {"NewTitle", "NewStatus", "NewIcon", "NewToolTip", "NewMenu"}) {
        app->announce(signal);
    }
    until([&] { return item->name() == "Title"; });
    settle();
    EXPECT_EQ(item->status(), api::TrayStatus::active);
    EXPECT_FALSE(item->has_menu());
    EXPECT_LE(app->count(question) - before, 2U);
    EXPECT_EQ(runs, 2);
    properties.erase("ToolTip");
    app->announce("NewToolTip");
    until([&] { return !item->tooltip(); });
    EXPECT_EQ(item->name(), "one");
    EXPECT_EQ(item->title(), "");
    EXPECT_EQ(item->tooltip_title() + item->tooltip_text(), "");
    properties["Status"] = value("s", "Passive");
    app->announce("NewStatus");
    until([&] { return item->status() == api::TrayStatus::passive; });
}

TEST_F(TrayTest, KeepsAStableOrder) {
    settle();
    const auto b = show("b", {{"Category", value("s", "Hardware")}});
    const auto c = show("c");
    const auto a = show("a", {{"Category", value("s", "Communications")}});
    const auto d = show("d", {{"Category", value("s", "Nonsense")}});
    EXPECT_EQ(ids(), "c d a b ");
}

TEST_F(TrayTest, PicksTheRightIcon) {
    settle();
    const auto app = show("one", {{"IconThemePath", value("s", "/opt/one/icons")}});
    auto *item = find("one");
    // A folder of its own needs more than a name.
    const auto picture = Picture::find(item->icon());
    ASSERT_TRUE(picture);
    EXPECT_EQ(picture->content().icon, "one-icon");
    EXPECT_EQ(picture->content().folder, "/opt/one/icons");
    auto &properties = app->objects[item_path][item_interface];
    const auto change = [&](const std::string &name, const Value &value) {
        const auto before = item->icon() + item->overlay();
        properties[name] = value;
        app->announce("NewIcon");
        until([&] { return item->icon() + item->overlay() != before; });
    };
    change("IconThemePath", value("s", ""));
    EXPECT_EQ(item->icon(), "one-icon");
    change("IconName", value("s", "/tmp/one.png"));
    EXPECT_EQ(item->icon(), "/tmp/one.png");
    change("IconName", value("s", "../secret"));
    EXPECT_EQ(item->icon(), "");
    change("IconPixmap", pixmaps({solid(16, {255, 1, 2, 3})}));
    EXPECT_EQ(Picture::find(item->icon())->content().pixels->width, 16);
    change("OverlayIconName", value("s", "badge"));
    EXPECT_EQ(item->overlay(), "badge");

    // The attention icon only counts while it wants attention, and only if there is one.
    const auto usual = item->icon();
    properties["Status"] = value("s", "NeedsAttention");
    app->announce("NewStatus");
    until([&] { return item->status() == api::TrayStatus::attention; });
    EXPECT_EQ(item->icon(), usual);
    change("AttentionIconName", value("s", "one-alert"));
    EXPECT_EQ(item->icon(), "one-alert");
    change("Status", value("s", "Active"));
    // The same pixels again are not a new picture.
    const auto name = item->icon();
    app->announce("NewIcon");
    const auto calls = app->calls.size();
    until([&] { return app->calls.size() > calls; });
    settle();
    EXPECT_EQ(item->icon(), name);
}

TEST_F(TrayTest, ChecksAndShrinksPixels) {
    settle();
    const auto app = show("one", {{"IconName", value("s", "")}});
    auto *item = find("one");
    EXPECT_EQ(item->icon(), "");
    const auto pixels = [&](std::vector<Map> maps) -> std::shared_ptr<const Pixels> {
        const auto before = app->calls.size();
        app->objects[item_path][item_interface]["IconPixmap"] = pixmaps(std::move(maps));
        app->announce("NewIcon");
        until([&] { return app->calls.size() > before; });
        settle();
        const auto picture = Picture::find(item->icon());
        return picture ? picture->content().pixels : nullptr;
    };
    auto wrong = solid(64, {255, 1, 1, 1});
    wrong.bytes.pop_back();
    EXPECT_FALSE(pixels({wrong}));
    EXPECT_FALSE(
        pixels({{0, 0, {}}, {-4, -4, std::vector<std::uint8_t>(64)}, {1 << 30, 1 << 30, {}}}));
    EXPECT_FALSE(pixels({}));
    // Premultiplied, with alpha first.
    const auto half = pixels({solid(8, {128, 255, 0, 128})});
    ASSERT_TRUE(half);
    EXPECT_EQ(half->data.size(), 64U);
    EXPECT_EQ(half->data[0], 0x80800040U);
    EXPECT_EQ(
        pixels({solid(16, {255, 0, 0, 0}), wrong, solid(48, {255, 0, 0, 0}),
                solid(256, {255, 0, 0, 0}), solid(96, {255, 0, 0, 0}), solid(24, {255, 0, 0, 0})})
            ->width,
        96);
    EXPECT_EQ(pixels({solid(16, {255, 0, 0, 0}), solid(48, {255, 0, 0, 0})})->width, 48);
    const auto shrunk = pixels({solid(1000, {255, 10, 20, 30})});
    EXPECT_EQ(shrunk->width, 125);
    EXPECT_EQ(shrunk->height, 125);
    EXPECT_EQ(shrunk->data.back(), 0xff0a141eU);
    // Long and thin.
    const auto thin = pixels({{300, 2, std::vector<std::uint8_t>(2400, 255)}});
    EXPECT_EQ(thin->width, 100);
    EXPECT_EQ(thin->height, 1);
}

TEST_F(TrayTest, PassesClicksOn) {
    settle();
    const auto app = show("one");
    auto *item = find("one");
    int menus = 0;
    const auto listener = tray.on_menu.listen([&](api::TrayItem *owner) {
        EXPECT_EQ(owner, item);
        ++menus;
    });
    const auto expect = [&](const std::string &wanted) {
        until([&] { return app->log.size() >= wanted.size(); });
        settle();
        EXPECT_EQ(app->log, wanted);
        app->log.clear();
    };
    item->click(api::MouseButton::left, 5, 6);
    expect("Activate(5,6) ");
    tray.activation_token = [] { return "token"; };
    item->click(api::MouseButton::middle, 7, 8);
    expect("ProvideXdgActivationToken(token) SecondaryActivate(7,8) ");
    tray.activation_token = nullptr;
    item->scroll(1, false);
    item->scroll(-0.5, true);
    item->scroll(0, true);
    expect("Scroll(-120,vertical) Scroll(60,horizontal) ");
    EXPECT_EQ(menus, 0);
    item->click(api::MouseButton::right, 0, 0);
    EXPECT_EQ(menus, 1);
    // Ayatana programs only have a menu.
    app->unsupported = {"Activate"};
    item->click(api::MouseButton::left, 0, 0);
    until([&] { return menus == 2; });
    app->objects[item_path][item_interface]["ItemIsMenu"] = value("b", 1);
    app->announce("NewMenu");
    const auto calls = app->calls.size();
    until([&] { return app->calls.size() > calls; });
    settle();
    item->click(api::MouseButton::left, 0, 0);
    EXPECT_EQ(menus, 3);
    // Without a menu for us, the program shows its own.
    app->objects[item_path][item_interface].erase("Menu");
    app->announce("NewMenu");
    until([&] { return !item->has_menu(); });
    app->log.clear();
    item->click(api::MouseButton::right, 9, 10);
    expect("ContextMenu(9,10) ");
    EXPECT_EQ(menus, 3);
}

TEST_F(TrayTest, LoadsAMenuWhileItIsShown) {
    settle();
    const auto app = show("one");
    auto *item = find("one");
    settle();
    EXPECT_EQ(app->layouts, 0);
    auto &popup = effects.add<Scope>();
    std::string seen;
    int runs = 0;
    popup.add<Watch>(runs, [&] { seen = labels(item->menu()); });
    until([&] { return seen == "Open --- Mute More "; });
    EXPECT_EQ(app->log, "opened(0) prepare(0) ");
    const auto entries = item->menu();
    EXPECT_EQ(entries[0]->toggle(), api::MenuToggle::none);
    EXPECT_EQ(entries[2]->toggle(), api::MenuToggle::check);
    EXPECT_TRUE(entries[2]->checked());
    EXPECT_FALSE(entries[2]->has_menu());
    EXPECT_TRUE(entries[3]->has_menu());

    std::string inner;
    int inner_runs = 0;
    popup.add<Watch>(inner_runs, [&] { inner = labels(entries[3]->menu()); });
    until([&] { return inner == "Inner "; });
    app->log.clear();
    entries[3]->menu()[0]->click();
    until([&] { return app->log == "clicked(5) "; });

    effects.remove(popup);
    Reactor::stop_unused_services();
    until([&] { return app->log == "clicked(5) closed(4) closed(0) "; });
    EXPECT_EQ(app->layouts, 2);
}

TEST_F(TrayTest, KeepsASubmenuThatIsShownAlone) {
    settle();
    const auto app = show("one");
    auto *item = find("one");
    std::string outer;
    std::string inner;
    int runs = 0;
    auto &popup = effects.add<Scope>();
    popup.add<Watch>(runs, [&] { outer = labels(item->menu()); });
    until([&] { return outer == "Open --- Mute More "; });
    const Object::Handle more(item->menu()[3]);
    const auto opened = [&] { return static_cast<api::MenuEntry *>(more.get()); };
    auto &submenu = effects.add<Scope>();
    submenu.add<Watch>(runs, [&] { inner = opened() ? labels(opened()->menu()) : "gone"; });
    until([&] { return inner == "Inner "; });

    // The popup now shows the submenu instead.
    effects.remove(popup);
    Reactor::stop_unused_services();
    settle();
    ASSERT_TRUE(opened());
    app->menu[4] = {{6, {{"label", value("s", "Other")}}}};
    app->send(app->signal("/menu", menu_interface, "LayoutUpdated").add("ui", 2U, 4));
    until([&] { return inner == "Other "; });

    app->log.clear();
    effects.remove(submenu);
    Reactor::stop_unused_services();
    settle();
    EXPECT_EQ(app->log, "closed(4) closed(0) ");
    EXPECT_FALSE(opened());
}

TEST_F(TrayTest, ChangesMenusInPlace) {
    settle();
    const auto app = show("one");
    auto *item = find("one");
    std::string seen;
    int runs = 0;
    effects.add<Watch>(runs, [&] { seen = labels(item->menu()); });
    until([&] { return !seen.empty(); });
    auto *mute = item->menu()[2];

    // Only what changed is in the signal. The rest stays.
    auto update = app->signal("/menu", menu_interface, "ItemsPropertiesUpdated");
    update.open('a', "(ia{sv})").open('r', "ia{sv}").add("i", 3);
    Peer::append(update, Properties{{"enabled", value("b", 0)}});
    app->send(update.close().close().add("a(ias)", 1, 3, 1, "toggle-state"));
    until([&] { return !mute->enabled(); });
    EXPECT_EQ(mute->label(), "Mute");
    EXPECT_EQ(mute->toggle(), api::MenuToggle::check);
    EXPECT_FALSE(mute->checked());
    app->log.clear();
    mute->click();
    settle();
    EXPECT_EQ(app->log, "");

    // Other order, one hidden, one new. The others stay the same objects.
    app->menu[0] = {{2, {{"type", value("s", "separator")}}},
                    {3, {{"label", value("s", "Mute__all")}}},
                    {7, {{"type", value("s", "separator")}}},
                    {1, {{"label", value("s", "Open")}, {"visible", value("b", 0)}}},
                    {8, {{"type", value("s", "separator")}}},
                    {9, {{"label", value("s", "New")}, {"icon-data", bytes({1, 2, 3})}}},
                    {10, {{"type", value("s", "separator")}}}};
    const int before = app->layouts;
    for (int i = 0; i < 50; ++i) {
        app->send(app->signal("/menu", menu_interface, "LayoutUpdated").add("ui", 2U, 0));
    }
    until([&] { return seen == "Mute_all --- New "; });
    settle();
    EXPECT_LE(app->layouts - before, 3);
    EXPECT_EQ(item->menu()[0], mute);
    // Reset, because a layout has everything.
    EXPECT_TRUE(mute->enabled());
    EXPECT_EQ(mute->toggle(), api::MenuToggle::none);
    const auto picture = Picture::find(item->menu()[2]->icon());
    ASSERT_TRUE(picture);
    EXPECT_EQ(picture->content().file, (std::vector<std::uint8_t>{1, 2, 3}));
}

TEST_F(TrayTest, ShowsTheMenuOfTheProgramThatHasTheNameNow) {
    settle();
    const std::string name = "org.example.Shared";
    const auto first = start_app("one");
    ASSERT_GT(sd_bus_request_name(first->bus(), name.c_str(), SD_BUS_NAME_ALLOW_REPLACEMENT), 0);
    first->show(name);
    until([&] { return find("one") != nullptr; });
    const auto second = start_app("two");
    second->menu[0] = {{1, {{"label", value("s", "Second")}}}};
    ASSERT_GT(sd_bus_request_name(second->bus(), name.c_str(), SD_BUS_NAME_REPLACE_EXISTING), 0);
    until([&] { return find("two") != nullptr; });
    std::string seen;
    int runs = 0;
    effects.add<Watch>(runs, [&] { seen = labels(find("two")->menu()); });
    until([&] { return !seen.empty(); });
    EXPECT_EQ(seen, "Second ");
    EXPECT_EQ(first->log, "");
}

TEST_F(TrayTest, ShowsAMenuThatIsNotPrepared) {
    settle();
    const auto app = show("one");
    app->prepares = false;
    std::string seen;
    int runs = 0;
    effects.add<Watch>(runs, [&] { seen = labels(find("one")->menu()); });
    const auto start = Loop::Clock::now();
    until([&] { return !seen.empty(); });
    EXPECT_GE(Loop::Clock::now() - start, 450ms);
}

TEST_F(TrayTest, FallsBackIfThereIsNoMenuAfterAll) {
    settle();
    const auto app = show("one");
    app->has_menu = false;
    auto *item = find("one");
    int runs = 0;
    const auto listener = tray.on_menu.listen(
        [&](api::TrayItem *owner) { effects.add<Watch>(runs, [&, owner] { owner->menu(); }); });
    item->click(api::MouseButton::right, 3, 4);
    until([&] { return app->log == "ContextMenu(3,4) "; });
    EXPECT_FALSE(item->has_menu());
    item->click(api::MouseButton::right, 5, 6);
    until([&] { return app->log == "ContextMenu(3,4) ContextMenu(5,6) "; });
}

TEST_F(TrayTest, SurvivesProgramsThatVanish) {
    settle();
    auto app = show("one");
    std::string seen;
    int runs = 0;
    effects.add<Watch>(runs, [&] {
        tray.read(api::Tray::items_field);
        auto *item = find("one");
        seen = item ? labels(item->menu()) : "gone";
    });
    until([&] { return seen.starts_with("Open"); });
    const Object::Handle handle(find("one"));
    app.reset();
    until([&] { return seen == "gone"; });
    EXPECT_EQ(handle.get(), nullptr);

    // It is not shown before it answers, and not after it removed the object.
    app = start_app("one");
    app->on_call = [](const Message &) { return true; };
    app->show(app->name());
    until([&] { return app->registered == "yes "; });
    settle();
    EXPECT_TRUE(tray.items().empty());
    const auto two = show("two");
    two->objects.clear();
    two->announce("NewIcon");
    until([&] { return tray.items().empty(); });
}

TEST_F(TrayTest, OneProgramCannotTakeAllPlaces) {
    settle();
    Peer watching(*loop, daemon.address());
    std::optional<Peer> greedy(std::in_place, *loop, daemon.address());
    // These names never vanish, so nothing says that the icons are not there.
    for (std::size_t i = 0; i < Tray::max_items; ++i) {
        greedy->send(greedy->method(watcher, watcher_path, watcher, "RegisterStatusNotifierItem")
                         .add("s", ("org.freedesktop.DBus/icon" + std::to_string(i)).c_str()));
    }
    settle();
    const auto app = show("one");
    // This one is real, so it stays when the program that registered it leaves.
    const auto other = start_app("two");
    greedy->send(greedy->method(watcher, watcher_path, watcher, "RegisterStatusNotifierItem")
                     .add("s", other->name().c_str()));
    until([&] { return find("two") != nullptr; });
    greedy.reset();
    until([&] {
        return registered(watching) ==
               app->name() + item_path + " " + other->name() + item_path + " ";
    });
    EXPECT_TRUE(find("one"));
    EXPECT_TRUE(find("two"));
}

TEST_F(TrayTest, MakesRoomForNewIcons) {
    settle();
    // This program has a new path for each icon and does not say when one is gone.
    const auto app = start_app("one");
    for (std::size_t i = 0; i < Tray::max_items + 5; ++i) {
        const auto path = "/icon/" + std::to_string(i);
        app->objects[path] = app->objects[item_path];
        app->show(path);
        until([&] { return find("one") && find("one")->id() == app->name() + path; });
        app->objects.erase(path);
        app->send(app->signal(path, item_interface, "NewStatus").add("s", "Passive"));
        until([&] { return tray.items().empty(); });
    }
}

TEST_F(TrayTest, MakesRoomInTheListOfAnotherWatcher) {
    hold.reset();
    Reactor::stop_unused_services();
    settle();
    Peer foreign(*loop, daemon.address(), {watcher});
    foreign.objects[watcher_path][watcher] = {
        {"RegisteredStatusNotifierItems", [](sd_bus_message *message) {
             sd_bus_message_open_container(message, 'v', "as");
             sd_bus_message_open_container(message, 'a', "s");
             for (std::size_t i = 0; i < Tray::max_items; ++i) {
                 const auto text = "org.freedesktop.DBus/icon" + std::to_string(i);
                 sd_bus_message_append(message, "s", text.c_str());
             }
             sd_bus_message_close_container(message);
             sd_bus_message_close_container(message);
         }}};
    hold.emplace(tray);
    until([&] { return foreign.count("Get " + std::string(watcher_path)) == 1; });
    settle();
    const auto app = start_app("one");
    foreign.send(foreign.signal(watcher_path, watcher, "StatusNotifierItemRegistered")
                     .add("s", app->name().c_str()));
    until([&] { return find("one") != nullptr; });
}

TEST_F(TrayTest, HasLimits) {
    settle();
    const auto app = start_app("one", {{"Id", value("s", std::string(5000, 'i'))},
                                       {"Title", value("i", 5)},
                                       {"IconPixmap", value("s", "none")},
                                       {"ToolTip", value("(ss)", "a", "b")},
                                       {"Menu", value("s", "menu")}});
    const auto add = [](App &owner, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            const auto path = "/icon/" + std::to_string(i);
            owner.objects[path] = owner.objects[item_path];
            owner.show(path);
        }
    };
    // The newest ones of a program stay.
    const std::size_t last = Tray::max_items_of_one + 5;
    add(*app, last);
    const auto has = [&](std::size_t i) {
        return std::ranges::contains(tray.items(), app->name() + "/icon/" + std::to_string(i),
                                     [](auto *item) { return item->id(); });
    };
    until([&] { return tray.items().size() == Tray::max_items_of_one && has(last - 1); });
    settle();
    EXPECT_EQ(tray.items().size(), Tray::max_items_of_one);
    EXPECT_TRUE(has(5));
    EXPECT_FALSE(has(4));
    EXPECT_EQ(tray.items()[0]->app_id().size(), limits::app_id);
    EXPECT_EQ(tray.items()[0]->name().size(), limits::name);
    EXPECT_FALSE(tray.items()[0]->has_menu());

    // All programs together.
    std::vector<std::unique_ptr<App>> others;
    for (std::size_t all = Tray::max_items_of_one; all < Tray::max_items;) {
        add(*others.emplace_back(start_app("other")), Tray::max_items_of_one);
        all += Tray::max_items_of_one;
        until([&] { return tray.items().size() == all; });
    }
    others.front()->registered.clear();
    const auto late = start_app("late");
    late->show(late->name());
    until([&] { return late->registered == "no "; });
    EXPECT_EQ(find("late"), nullptr);
}

} // namespace
} // namespace minnow
