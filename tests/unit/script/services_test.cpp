#include "../service/fake_bus.hpp"
#include "api/battery.hpp"
#include "api/bluetooth.hpp"
#include "api/media.hpp"
#include "api/network.hpp"
#include "fixture.hpp"
#include "service/battery.hpp"
#include "service/bluetooth.hpp"
#include "service/bluetooth_agent.hpp"
#include "service/media.hpp"
#include "service/network.hpp"
#include "service/wifi.hpp"

#include <gtest/gtest.h>
#include <utility>

// The modules that show services of the system, used from Lua. What the services
// do is tested without Lua, so this is about the way in between.
namespace minnow::script {
namespace {

using test::Peer;
using test::Properties;
using test::value;

class ServicesTest : public ScriptTest {
  protected:
    void SetUp() override {
        setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address().c_str(), 1);
        setenv("DBUS_SYSTEM_BUS_ADDRESS", daemon.address().c_str(), 1);
        ScriptTest::SetUp();
    }
    std::unique_ptr<Peer> offer(const std::string &name) {
        return std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{name});
    }
    // Turns are short, because effects print right before the loop sleeps.
    template <typename Condition> void wait_for(Condition condition) {
        const auto limit = Loop::Clock::now() + std::chrono::seconds(20);
        while (!condition() && Loop::Clock::now() < limit) {
            loop->turn(std::chrono::milliseconds(20));
        }
        EXPECT_TRUE(condition());
    }
    void start(const std::string &text) {
        ASSERT_TRUE(run("local minnow = require('minnow')\n" + text)) << all_problems();
    }
    // Waits until this has been printed.
    void expect(const std::string &text) {
        wait_for([&] { return printed.contains(text) || !problems.empty(); });
        EXPECT_TRUE(printed.contains(text)) << printed << all_problems();
        printed.clear();
    }
    void go(const char *command = "go") {
        EXPECT_TRUE(engine->run_command(command, {})) << all_problems();
    }
    test::Daemon daemon;
};

TEST_F(ServicesTest, Battery) {
    constexpr const char *device = "org.freedesktop.UPower.Device";
    const std::string path = "/org/freedesktop/UPower";
    const auto peer = offer("org.freedesktop.UPower");
    peer->objects[path]["org.freedesktop.UPower"] = {{"OnBattery", value("b", 1)}};
    peer->objects[path + "/devices/DisplayDevice"][device] = {
        {"Type", value("u", 2U)},          {"IsPresent", value("b", 1)},
        {"Percentage", value("d", 57.4)},  {"State", value("u", 2U)},
        {"TimeToEmpty", value("x", 600L)}, {"EnergyRate", value("d", 6.17)},
        {"WarningLevel", value("u", 3U)},  {"PowerSupply", value("b", 1)}};
    peer->objects[path + "/devices/mouse"][device] = {{"Type", value("u", 5U)},
                                                      {"IsPresent", value("b", 1)},
                                                      {"Model", value("s", "Mouse")},
                                                      {"Percentage", value("d", 20.0)}};
    peer->on_call = [&](const Message &call) {
        if (call.member() != "EnumerateDevices") {
            return false;
        }
        peer->send(Bus::answer(call).add("ao", 1, (path + "/devices/mouse").c_str()));
        return true;
    };
    start("local battery = require('minnow.battery')\n"
          "minnow.watch(function()\n"
          "  print(battery.available, battery.percent, battery.state, battery.time_left,\n"
          "    battery.power, battery.warning, battery.plugged_in)\n"
          "end)\n"
          "minnow.command('devices', function()\n"
          "  minnow.watch(function()\n"
          "    for _, d in ipairs(battery.devices) do\n"
          "      print(d.kind, d.name, d.percent, d.state, d.health, d.internal)\n"
          "    end\n"
          "  end)\n"
          "end)\n");
    EXPECT_TRUE(printed.starts_with("false\tnil\tunknown\tnil\tnil\tnone\ttrue")) << printed;
    expect("true\t57\tdischarging\t600\t6.2\tlow\tfalse");
    // Nobody asked for the devices until now.
    EXPECT_EQ(peer->count("org.freedesktop.UPower.EnumerateDevices"), 0U);
    go("devices");
    expect("mouse\tMouse\t20\tunknown\tnil\tfalse");
    peer->change(path + "/devices/mouse", device, {{"Percentage", value("d", 19.0)}});
    expect("mouse\tMouse\t19");
}

TEST_F(ServicesTest, NetworkAndWifi) {
    namespace nm = network_manager;
    const std::string root = nm::path;
    const auto peer = offer(nm::name);
    peer->root = "/org/freedesktop";
    const auto list = [](const std::string &path) {
        return [path](sd_bus_message *message) {
            sd_bus_message_append(message, "v", "ao", 1, path.c_str());
        };
    };
    peer->objects[root][nm::manager] = {{"Connectivity", value("u", 4U)},
                                        {"PrimaryConnection", value("o", root + "/active")},
                                        {"ActiveConnections", list(root + "/active")},
                                        {"WirelessEnabled", value("b", 1)}};
    peer->objects[root + "/active"][nm::active] = {{"Id", value("s", "Home profile")},
                                                   {"Type", value("s", "802-11-wireless")},
                                                   {"State", value("u", 2U)},
                                                   {"Devices", list(root + "/card")}};
    peer->objects[root + "/card"][nm::device] = {{"DeviceType", value("u", 2U)},
                                                 {"State", value("u", 100U)}};
    peer->objects[root + "/card"][nm::wireless] = {
        {"ActiveAccessPoint", value("o", root + "/point")},
        {"AccessPoints", list(root + "/point")}};
    peer->objects[root + "/point"][nm::access_point] = {{"Ssid", test::bytes({'H', 'i'})},
                                                        {"Strength", value("y", 72)},
                                                        {"Flags", value("u", 1U)},
                                                        {"RsnFlags", value("u", 0x100U)}};
    start("local network = require('minnow.network')\n"
          "minnow.watch(function()\n"
          "  print(network.available, network.kind, network.state, network.name, network.signal,\n"
          "    network.internet, #network.addresses, #network.vpns, network.wifi_enabled)\n"
          "end)\n"
          "minnow.command('list', function()\n"
          "  minnow.watch(function()\n"
          "    for _, w in ipairs(network.wifi_networks) do\n"
          "      print(w.name, w.signal, w.security, w.saved, w.in_range, w.active, w.connecting)\n"
          "    end\n"
          "  end)\n"
          "end)\n"
          "minnow.command('connect', function()\n"
          "  network.wifi_networks[1]:connect {\n"
          "    on_done = function(problem, message) print(problem, message) end }\n"
          "end)\n"
          "minnow.command('off', function() network.wifi_enabled = false end)\n");
    expect("true\twifi\tconnected\tHi\t72\tfull\t0\t0\ttrue");
    // The list costs power, so it must not run for an indicator.
    EXPECT_EQ(peer->count("org.freedesktop.DBus.ObjectManager.GetManagedObjects"), 0U);
    go("list");
    expect("Hi\t70\tpersonal\tfalse\ttrue\ttrue\tfalse");
    go("connect");
    expect("password_required\tA password is needed");
    go("off");
    expect("true\twifi\tconnected\tHi\t72\tfull\t0\t0\tfalse");
}

TEST_F(ServicesTest, Bluetooth) {
    const auto peer = offer("org.bluez");
    const std::string radio = "/org/bluez/hci0";
    peer->objects[radio]["org.bluez.Adapter1"] = {{"Powered", value("b", 1)}};
    peer->objects[radio + "/dev"]["org.bluez.Device1"] = {
        {"Adapter", value("o", radio)}, {"Address", value("s", "00:01")},
        {"Alias", value("s", "Ears")},  {"Icon", value("s", "audio-headset")},
        {"Paired", value("b", 1)},      {"Connected", value("b", 0)}};
    peer->objects[radio + "/dev"]["org.bluez.Battery1"] = {{"Percentage", value("y", 70)}};
    peer->on_call = [&](const Message &call) {
        if (call.member() == "Connect") {
            peer->refuse(call, "org.bluez.Error.Failed", "br-connection-page-timeout");
            return true;
        }
        return false;
    };
    start("local bluetooth = require('minnow.bluetooth')\n"
          "minnow.watch(function()\n"
          "  print(bluetooth.available, bluetooth.enabled)\n"
          "  for _, d in ipairs(bluetooth.devices) do\n"
          "    print(d.id, d.name, d.icon, d.state, d.percent)\n"
          "  end\n"
          "end)\n"
          "minnow.command('go', function()\n"
          "  bluetooth.devices[1]:connect(function(...) print('problem:', ...) end)\n"
          "end)\n"
          "minnow.command('off', function() bluetooth.enabled = false end)\n");
    expect("00:01\tEars\taudio-headset\tdisconnected\t70");
    go();
    expect("problem:\tno_answer\tThe device did not answer. Is it on and close?");
    go("off");
    expect("true\tfalse");
}

TEST_F(ServicesTest, BluetoothPairing) {
    const auto peer = offer("org.bluez");
    const std::string radio = "/org/bluez/hci0";
    const std::string phone = radio + "/dev";
    peer->objects[radio]["org.bluez.Adapter1"] = {{"Powered", value("b", 1)}};
    peer->objects[phone]["org.bluez.Device1"] = {
        {"Adapter", value("o", radio)}, {"Address", value("s", "00:01")},
        {"Alias", value("s", "Phone")}, {"Icon", value("s", "phone")},
        {"Paired", value("b", 0)},      {"Connected", value("b", 0)},
        {"Trusted", value("b", 0)},     {"RSSI", value("n", -70)}};
    std::string agent;
    std::vector<Message> pairing;
    peer->on_call = [&](const Message &call) {
        if (call.interface() == "org.bluez.AgentManager1") {
            agent = std::string(call.sender());
        } else if (call.member() == "Pair") {
            pairing.push_back(call);
            return true;
        } else if (call.member() != "StartDiscovery" && call.member() != "StopDiscovery") {
            return false;
        }
        peer->answer(call);
        return true;
    };
    start("local bluetooth = require('minnow.bluetooth')\n"
          "bluetooth.discovery_limit = 30\n"
          "bluetooth.answer_limit = 10\n"
          "print(bluetooth.discovery_limit, bluetooth.answer_limit, bluetooth.default_agent)\n"
          "minnow.watch(function()\n"
          "  for _, d in ipairs(bluetooth.nearby) do\n"
          "    print('near', d.id, d.name, d.icon, d.signal, d.paired, d.trusted, d.state)\n"
          "  end\n"
          "end)\n"
          "minnow.watch(function()\n"
          "  local p = bluetooth.prompt\n"
          "  if p then print('prompt', p.question, p.device_id, p.name, p.icon, p.code, p.entered) "
          "end\n"
          "end)\n"
          "local device\n"
          "minnow.command('search', function()\n"
          "  bluetooth.start_discovery(function(...) print('search', ...) end)\n"
          "end)\n"
          "minnow.command('pair', function()\n"
          "  device = bluetooth.nearby[1]\n"
          "  device:pair(function(...) print('paired', device.paired, ...) end)\n"
          "end)\n"
          "minnow.command('answer', function()\n"
          "  local p = bluetooth.prompt\n"
          "  print('answer', p:answer('12x'), pcall(p.accept, p))\n"
          "  print('answer', p:answer('4217'))\n"
          "end)\n");
    expect("30\t10\tfalse");
    expect("near\t00:01\tPhone\tphone\t50\tfalse\tfalse\tdisconnected");
    go("search");
    expect("search\tnil\tnil");
    EXPECT_EQ(peer->count("org.bluez.Adapter1.StartDiscovery"), 1U);
    wait_for([&] { return !agent.empty(); });
    go("pair");
    expect("pairing");
    wait_for([&] { return pairing.size() == 1; });

    std::string answer;
    peer->call(
        peer->method(agent, "/org/minnow/BluetoothAgent", "org.bluez.Agent1", "RequestPasskey")
            .add("o", phone.c_str()),
        [&](const Message &reply) {
            std::uint32_t passkey = 0;
            answer = reply.read().read(passkey) ? std::to_string(passkey) : "error";
        });
    expect("prompt\tenter_passkey\t00:01\tPhone\tphone\t\t0");
    go("answer");
    expect("answer\tfalse\tfalse\tThis prompt asks for a code. Give it to answer()\n"
           "answer\ttrue");
    wait_for([&] { return answer == "4217"; });
    peer->change(phone, "org.bluez.Device1", {{"Paired", value("b", 1)}});
    peer->answer(pairing[0]);
    expect("paired\ttrue\tnil\tnil");
}

TEST_F(ServicesTest, BluetoothLimitsMustMakeSense) {
    for (const char *wrong : {"0/0", "1/0", "-1/0", "4.9", "61", "3601"}) {
        for (const char *limit : {"answer_limit", "discovery_limit"}) {
            const auto text = std::string("require('minnow.bluetooth').") + limit + " = " + wrong;
            if (limit[0] == 'd' && std::string_view(wrong) == "61") {
                continue;
            }
            EXPECT_FALSE(message(text).empty()) << text;
        }
    }
    start("local bluetooth = require('minnow.bluetooth')\n"
          "print(bluetooth.answer_limit, bluetooth.discovery_limit)\n");
    expect("45\t60");
}

// A config that is loaded again while BlueZ asks never says yes for the user.
TEST_F(ServicesTest, BluetoothQuestionDuringReload) {
    const auto peer = offer("org.bluez");
    const std::string radio = "/org/bluez/hci0";
    const std::string phone = radio + "/dev";
    peer->objects[radio]["org.bluez.Adapter1"] = {{"Powered", value("b", 1)}};
    peer->objects[phone]["org.bluez.Device1"] = {{"Adapter", value("o", radio)},
                                                 {"Address", value("s", "00:01")},
                                                 {"Alias", value("s", "Phone")},
                                                 {"Paired", value("b", 0)},
                                                 {"Connected", value("b", 0)}};
    std::string agent;
    std::vector<Message> pairing;
    peer->on_call = [&](const Message &call) {
        if (call.interface() == "org.bluez.AgentManager1") {
            agent = std::string(call.sender());
            peer->answer(call);
            return true;
        }
        if (call.member() == "Pair") {
            pairing.push_back(call);
            return true;
        }
        return false;
    };
    const std::string config = "local bluetooth = require('minnow.bluetooth')\n"
                               "minnow.watch(function() print('near', #bluetooth.nearby) end)\n"
                               "minnow.watch(function()\n"
                               "  local p = bluetooth.prompt\n"
                               "  if p then print('prompt', p.question) end\n"
                               "end)\n";
    start(config + "minnow.command('pair', function() bluetooth.nearby[1]:pair() end)\n");
    wait_for([&] { return !agent.empty(); });
    expect("near\t1");
    go("pair");
    wait_for([&] { return pairing.size() == 1; });
    std::string answer;
    peer->call(
        peer->method(agent, "/org/minnow/BluetoothAgent", "org.bluez.Agent1", "RequestConfirmation")
            .add("ou", phone.c_str(), 5U),
        [&](const Message &reply) {
            const auto *error = sd_bus_message_get_error(reply.get());
            answer = error && error->name ? error->name : "ok";
        });
    expect("prompt\tconfirm");

    // The new config shows the prompt again, or BlueZ hears no.
    restart();
    start(config);
    Reactor::stop_unused_services();
    wait_for([&] { return !answer.empty() || printed.contains("prompt\tconfirm"); });
    EXPECT_NE(answer, "ok");

    // A config that fails while it shows the prompt says no as well.
    restart();
    ASSERT_FALSE(run("error('broken')"));
    Reactor::stop_unused_services();
    wait_for([&] { return !answer.empty(); });
    EXPECT_EQ(answer, "org.bluez.Error.Canceled");
}

TEST_F(ServicesTest, Media) {
    constexpr const char *path = "/org/mpris/MediaPlayer2";
    constexpr const char *player = "org.mpris.MediaPlayer2.Player";
    auto peer = offer("org.mpris.MediaPlayer2.one");
    peer->objects[path]["org.mpris.MediaPlayer2"] = {{"Identity", value("s", "One")}};
    peer->objects[path][player] = {{"PlaybackStatus", value("s", "Playing")},
                                   {"Volume", value("d", 0.5)},
                                   {"LoopStatus", value("s", "Track")},
                                   {"CanPause", value("b", 1)},
                                   {"Position", value("x", 5000000L)},
                                   {"Metadata", [](sd_bus_message *message) {
                                        sd_bus_message_append(message, "v", "a{sv}", 2,
                                                              "xesam:title", "s", "Song",
                                                              "mpris:length", "x", 60000000L);
                                    }}};
    std::string asked;
    peer->on_call = [&](const Message &call) {
        if (call.interface() != player) {
            return false;
        }
        asked += std::string(call.member()) + " ";
        peer->answer(call);
        return true;
    };
    start("local media = require('minnow.media')\n"
          "local held\n"
          "minnow.watch(function()\n"
          "  local p = media.active\n"
          "  print(p and p.name, p and p.status, p and p.title, p and p.length, p and p.volume,\n"
          "    p and p.shuffle, p and p.repeat_mode, p and p.can_pause, p and p.art)\n"
          "end)\n"
          "minnow.watch(function() print('at', media.active and media.active.position) end)\n"
          "minnow.command('go', function() held = held or media.active; held:toggle() end)\n"
          "minnow.command('quiet', function() held.volume = 10 end)\n"
          "minnow.command('gone', function() print(held.exists) end)\n");
    expect("One\tplaying\tSong\t60\t50\tnil\ttrack\ttrue\tnil");
    expect("at\t7");
    go();
    wait_for([&] { return asked == "Pause "; });
    go("quiet");
    expect("One\tplaying\tSong\t60\t10");
    peer.reset();
    expect("nil\tnil\tnil");
    go("gone");
    expect("false");
}

TEST_F(ServicesTest, Power) {
    constexpr const char *path = "/org/freedesktop/login1";
    constexpr const char *manager = "org.freedesktop.login1.Manager";
    constexpr const char *profiles = "org.freedesktop.UPower.PowerProfiles";
    const auto peer = offer("org.freedesktop.login1");
    peer->objects[path][manager] = {{"LidClosed", value("b", 1)}};
    peer->on_call = [&](const Message &call) {
        if (call.member().starts_with("Can")) {
            peer->send(Bus::answer(call).add("s", call.member() == "CanHibernate" ? "na" : "yes"));
        } else if (call.member() == "Suspend") {
            peer->answer(call);
        } else if (call.member() == "Inhibit") {
            peer->send(Bus::answer(call).add("h", 0));
        } else {
            return false;
        }
        return true;
    };
    const auto daemon = offer(profiles);
    daemon->objects["/org/freedesktop/UPower/PowerProfiles"][profiles] = {
        {"ActiveProfile", value("s", "balanced")},
        {"PerformanceDegraded", value("s", "")},
        {"Profiles", [](sd_bus_message *message) {
             sd_bus_message_append(message, "v", "aa{sv}", 2, 1, "Profile", "s", "power-saver", 1,
                                   "Profile", "s", "balanced");
         }}};
    start("local power = require('minnow.power')\n"
          "minnow.watch(function()\n"
          "  print(power.can_suspend, power.can_hibernate, power.can_restart,\n"
          "    power.can_shut_down, power.lid_closed)\n"
          "end)\n"
          "minnow.watch(function() print(power.profile, #power.profiles, power.slowed) end)\n"
          "power.on_sleep(function() print('sleep') end)\n"
          "power.on_wake(function() print('wake') end)\n"
          "minnow.command('go', function()\n"
          "  power.profile = 'power-saver'\n"
          "  power.suspend(function(...) print('suspend', ...) end)\n"
          "end)\n"
          "minnow.command('restart', function()\n"
          "  power.restart(function(problem) print('restart', problem) end)\n"
          "end)\n");
    wait_for([&] { return printed.contains("true\tfalse\ttrue\ttrue\ttrue"); });
    expect("balanced\t2\tnil");
    go();
    wait_for([&] { return printed.contains("suspend\tnil"); });
    expect("power-saver\t2\tnil");
    std::string refusal;
    peer->on_call = [&](const Message &call) {
        peer->refuse(call, refusal.c_str(), "no");
        return true;
    };
    for (const auto &[error, problem] :
         {std::pair{"org.freedesktop.DBus.Error.InteractiveAuthorizationRequired", "denied"},
          std::pair{"org.freedesktop.login1.OperationInProgress", "busy"},
          std::pair{"org.freedesktop.login1.BlockedByInhibitorLock", "busy"},
          std::pair{"org.freedesktop.DBus.Error.NoReply", "timed_out"},
          std::pair{"org.freedesktop.DBus.Error.UnknownMethod", "unavailable"},
          std::pair{"org.freedesktop.login1.Strange", "failed"}}) {
        refusal = error;
        go("restart");
        expect(std::string("restart\t") + problem);
    }
    for (const int begins : {1, 0}) {
        peer->send(peer->signal(path, manager, "PrepareForSleep").add("b", begins));
        expect(begins != 0 ? "sleep" : "wake");
    }
}

TEST_F(ServicesTest, Tray) {
    constexpr const char *watcher = "org.kde.StatusNotifierWatcher";
    constexpr const char *item = "org.kde.StatusNotifierItem";
    static constexpr const char *menu = "com.canonical.dbusmenu";
    start("local tray = require('minnow.tray')\n"
          "minnow.watch(function()\n"
          "  for _, i in ipairs(tray.items) do print(i.name, i.icon, i.status, i.has_menu) end\n"
          "end)\n"
          "tray.on_menu(function(item)\n"
          "  minnow.watch(function()\n"
          "    for _, e in ipairs(item.menu) do print('entry', e.label, e.enabled, e.toggle) end\n"
          "    if item.menu[1] then item.menu[1]:click() end\n"
          "  end)\n"
          "end)\n"
          "minnow.command('go', function() tray.items[1]:click('right') end)\n");
    test::Peer peer(*loop, daemon.address());
    peer.objects["/StatusNotifierItem"][item] = {{"Title", value("s", "Mail")},
                                                 {"Status", value("s", "NeedsAttention")},
                                                 {"IconName", value("s", "mail")},
                                                 {"Menu", value("o", "/menu")}};
    std::string clicked;
    peer.on_call = [&](const Message &call) {
        if (call.interface() != menu) {
            return false;
        }
        if (call.member() == "GetLayout") {
            peer.send(Bus::answer(call).add("u(ia{sv}av)", 1U, 0, 0U, 1, "(ia{sv}av)", 4, 1,
                                            "label", "s", "Read", 0U));
        } else if (call.member() == "Event") {
            auto reader = call.read();
            int id = 0;
            std::string event;
            reader.read(id);
            reader.read(event);
            clicked += event + std::to_string(id) + " ";
        } else {
            peer.answer(call);
        }
        return true;
    };
    // The watcher appears a moment after the config started.
    const auto ask = [&](auto &&self) -> void {
        peer.call(
            peer.method(watcher, "/StatusNotifierWatcher", watcher, "RegisterStatusNotifierItem")
                .add("s", "/StatusNotifierItem"),
            [self](const Message &reply) {
                if (sd_bus_message_is_method_error(reply.get(), nullptr)) {
                    self(self);
                }
            });
    };
    ask(ask);
    expect("Mail\tmail\tattention\ttrue");
    go();
    expect("entry\tRead\ttrue\tnone");
    wait_for([&] { return clicked == "opened0 clicked4 "; });
}

// The adapters convert these by position.
#define SAME(ours, theirs, word)                                                                   \
    EXPECT_EQ(std::to_underlying(minnow::ours::word), std::to_underlying(api::theirs::word))
TEST(ServiceWordsTest, MeanTheSameInLua) {
    SAME(ChargeState, BatteryState, unknown);
    SAME(ChargeState, BatteryState, charging);
    SAME(ChargeState, BatteryState, discharging);
    SAME(ChargeState, BatteryState, empty);
    SAME(ChargeState, BatteryState, full);
    SAME(ChargeState, BatteryState, pending);
    SAME(BatteryWarning, BatteryWarning, none);
    SAME(BatteryWarning, BatteryWarning, low);
    SAME(BatteryWarning, BatteryWarning, critical);
    SAME(BatteryWarning, BatteryWarning, action);
    SAME(NetworkKind, NetworkKind, none);
    SAME(NetworkKind, NetworkKind, wifi);
    SAME(NetworkKind, NetworkKind, ethernet);
    SAME(NetworkKind, NetworkKind, mobile);
    SAME(NetworkKind, NetworkKind, other);
    SAME(NetworkState, NetworkState, disconnected);
    SAME(NetworkState, NetworkState, connecting);
    SAME(NetworkState, NetworkState, connected);
    SAME(Internet, InternetAccess, unknown);
    SAME(Internet, InternetAccess, none);
    SAME(Internet, InternetAccess, portal);
    SAME(Internet, InternetAccess, limited);
    SAME(Internet, InternetAccess, full);
    SAME(WifiSecurity, WifiSecurity, open);
    SAME(WifiSecurity, WifiSecurity, wep);
    SAME(WifiSecurity, WifiSecurity, personal);
    SAME(WifiSecurity, WifiSecurity, enterprise);
    SAME(WifiProblem, WifiProblem, password_required);
    SAME(WifiProblem, WifiProblem, password_rejected);
    SAME(WifiProblem, WifiProblem, timed_out);
    SAME(WifiProblem, WifiProblem, not_found);
    SAME(WifiProblem, WifiProblem, no_address);
    SAME(WifiProblem, WifiProblem, denied);
    SAME(WifiProblem, WifiProblem, cancelled);
    SAME(WifiProblem, WifiProblem, failed);
    SAME(PlayStatus, MediaStatus, stopped);
    SAME(PlayStatus, MediaStatus, paused);
    SAME(PlayStatus, MediaStatus, playing);
    SAME(Repeat, MediaRepeat, none);
    SAME(Repeat, MediaRepeat, track);
    SAME(Repeat, MediaRepeat, all);
    SAME(BluetoothState, BluetoothState, disconnected);
    SAME(BluetoothState, BluetoothState, connecting);
    SAME(BluetoothState, BluetoothState, connected);
    SAME(BluetoothState, BluetoothState, disconnecting);
    SAME(BluetoothState, BluetoothState, pairing);
    SAME(BluetoothProblem, BluetoothProblem, no_answer);
    SAME(BluetoothProblem, BluetoothProblem, off);
    SAME(BluetoothProblem, BluetoothProblem, blocked);
    SAME(BluetoothProblem, BluetoothProblem, busy);
    SAME(BluetoothProblem, BluetoothProblem, not_paired);
    SAME(BluetoothProblem, BluetoothProblem, rejected);
    SAME(BluetoothProblem, BluetoothProblem, cancelled);
    SAME(BluetoothProblem, BluetoothProblem, denied);
    SAME(BluetoothProblem, BluetoothProblem, unavailable);
    SAME(BluetoothProblem, BluetoothProblem, failed);
    SAME(BluetoothQuestion, BluetoothQuestion, enter_pin);
    SAME(BluetoothQuestion, BluetoothQuestion, enter_passkey);
    SAME(BluetoothQuestion, BluetoothQuestion, show_pin);
    SAME(BluetoothQuestion, BluetoothQuestion, show_passkey);
    SAME(BluetoothQuestion, BluetoothQuestion, confirm);
    SAME(BluetoothQuestion, BluetoothQuestion, allow_pairing);
    SAME(BluetoothQuestion, BluetoothQuestion, allow_service);
}
#undef SAME

} // namespace
} // namespace minnow::script
