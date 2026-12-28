#include "service/network.hpp"

#include "fake_bus.hpp"
#include "service/wifi.hpp"

#include <gtest/gtest.h>

namespace minnow {
namespace {

using namespace test;
namespace nm = network_manager;

const std::string root = nm::path;
const std::string wifi_card = root + "/Devices/1";
const std::string cable = root + "/Devices/2";
const std::string home = root + "/ActiveConnection/1";
const std::string wired = root + "/ActiveConnection/2";
const std::string point = root + "/AccessPoint/";

Value paths(const std::vector<std::string> &list) {
    return [list](sd_bus_message *message) {
        sd_bus_message_open_container(message, 'v', "ao");
        sd_bus_message_open_container(message, 'a', "o");
        for (const auto &path : list) {
            sd_bus_message_append(message, "o", path.c_str());
        }
        sd_bus_message_close_container(message);
        sd_bus_message_close_container(message);
    };
}

Value ssid(std::string_view name) {
    return bytes({name.begin(), name.end()});
}

Value addresses(const std::vector<std::string> &list) {
    return [list](sd_bus_message *message) {
        sd_bus_message_open_container(message, 'v', "aa{sv}");
        sd_bus_message_open_container(message, 'a', "a{sv}");
        for (const auto &address : list) {
            sd_bus_message_append(message, "a{sv}", 2, "address", "s", address.c_str(), "prefix",
                                  "u", 24U);
        }
        sd_bus_message_close_container(message);
        sd_bus_message_close_container(message);
    };
}

Properties access_point(std::string_view name, int strength, std::uint32_t flags = 0x100) {
    return {{"Ssid", ssid(name)},
            {"Strength", value("y", strength)},
            {"Flags", value("u", flags != 0 ? 1U : 0U)},
            {"WpaFlags", value("u", 0U)},
            {"RsnFlags", value("u", flags)},
            {"LastSeen", value("i", 1)}};
}

class NetworkTest : public BusTest {
  protected:
    void start_manager() {
        peer = std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{nm::name});
        peer->root = "/org/freedesktop";
        auto &objects = peer->objects;
        objects[root][nm::manager] = {{"Connectivity", value("u", 4U)},
                                      {"PrimaryConnection", value("o", home)},
                                      {"ActivatingConnection", value("o", "/")},
                                      {"ActiveConnections", paths({home})},
                                      {"WirelessEnabled", value("b", 1)}};
        objects[home][nm::active] = active("Home profile", "802-11-wireless", 2, wifi_card);
        objects[wifi_card][nm::device] = {{"DeviceType", value("u", 2U)},
                                          {"State", value("u", 100U)}};
        objects[wifi_card][nm::wireless] = {{"ActiveAccessPoint", value("o", point + "1")},
                                            {"AccessPoints", paths({point + "1"})}};
        objects[point + "1"][nm::access_point] = access_point("Home", 72);
        objects[root + "/IP4Config/1"][nm::ip4] = {{"AddressData", addresses({"192.168.1.20"})}};
        objects[root + "/IP6Config/1"][nm::ip6] = {
            {"AddressData", addresses({"fe80::1", "2001:db8::20"})}};
    }
    static Properties active(const char *id, const char *type, std::uint32_t state,
                             const std::string &device) {
        return {{"Id", value("s", id)},
                {"Type", value("s", type)},
                {"State", value("u", state)},
                {"Devices", paths({device})},
                {"Ip4Config", value("o", root + "/IP4Config/1")},
                {"Ip6Config", value("o", root + "/IP6Config/1")},
                {"Vpn", value("b", 0)}};
    }
    std::unique_ptr<Peer> peer;
    Network network{bus};
};

TEST_F(NetworkTest, ShowsTheConnectionInUse) {
    start_manager();
    int runs = 0;
    std::string seen;
    effects.add<Watch>(
        runs, [&] { seen += std::string(to_string(network.kind())) + "/" + network.name() + " "; });
    until([&] { return network.available(); });
    EXPECT_EQ(network.kind(), NetworkKind::wifi);
    EXPECT_EQ(network.state(), NetworkState::connected);
    EXPECT_EQ(network.name(), "Home");
    EXPECT_EQ(network.signal(), 72);
    EXPECT_EQ(network.internet(), Internet::full);
    EXPECT_TRUE(network.wifi_enabled());
    EXPECT_EQ(network.addresses(), (std::vector<std::string>{"192.168.1.20", "2001:db8::20"}));
    EXPECT_TRUE(network.vpns().empty());
    until([&] { return runs == 2; });
    // Nothing half finished was ever shown.
    EXPECT_EQ(seen, "none/ wifi/Home ");
    // The manager, connection, device, access point and two address lists.
    EXPECT_EQ(peer->calls.size(), 6U);
}

TEST_F(NetworkTest, LeavesOutSmallSignalChanges) {
    start_manager();
    const Source::Hold hold(network);
    until([&] { return network.signal() == 72; });
    int runs = 0;
    effects.add<Watch>(runs, [&] { network.signal(); });
    for (const int strength : {70, 74, 68, 76}) {
        peer->change(point + "1", nm::access_point, {{"Strength", value("y", strength)}});
        settle();
    }
    EXPECT_EQ(runs, 1);
    peer->change(point + "1", nm::access_point, {{"Strength", value("y", 40)}});
    until([&] { return network.signal() == 40; });
    // Other access points are never looked at.
    peer->objects[point + "2"][nm::access_point] = access_point("Neighbour", 20);
    const auto calls = peer->calls.size();
    peer->change(point + "2", nm::access_point, {{"Strength", value("y", 90)}});
    settle();
    EXPECT_EQ(peer->calls.size(), calls);
    EXPECT_EQ(network.signal(), 40);
}

TEST_F(NetworkTest, FollowsRoamingAndSwitching) {
    start_manager();
    const Source::Hold hold(network);
    until([&] { return network.signal() == 72; });
    // To another access point of the same network.
    peer->objects[point + "3"][nm::access_point] = access_point("Home", 95);
    peer->change(wifi_card, nm::wireless, {{"ActiveAccessPoint", value("o", point + "3")}});
    until([&] { return network.signal() == 95; });

    // The cable is plugged in.
    peer->objects[wired][nm::active] = active("Office", "802-3-ethernet", 1, cable);
    peer->change(root, nm::manager, {{"ActiveConnections", paths({home, wired})}});
    settle();
    EXPECT_EQ(network.kind(), NetworkKind::wifi);
    peer->change(wired, nm::active, {{"State", value("u", 2U)}});
    peer->change(root, nm::manager, {{"PrimaryConnection", value("o", wired)}});
    until([&] { return network.kind() == NetworkKind::ethernet; });
    EXPECT_EQ(network.name(), "Office");
    EXPECT_EQ(network.signal(), std::nullopt);

    // Everything is gone, then Wi-Fi connects again.
    peer->change(root, nm::manager,
                 {{"PrimaryConnection", value("o", "/")},
                  {"ActiveConnections", paths({})},
                  {"Connectivity", value("u", 1U)}});
    until([&] { return network.kind() == NetworkKind::none; });
    EXPECT_EQ(network.state(), NetworkState::disconnected);
    EXPECT_EQ(network.internet(), Internet::none);
    EXPECT_TRUE(network.addresses().empty());
    peer->objects[home][nm::active]["State"] = value("u", 1U);
    peer->change(
        root, nm::manager,
        {{"ActivatingConnection", value("o", home)}, {"ActiveConnections", paths({home})}});
    until([&] { return network.state() == NetworkState::connecting; });
    EXPECT_EQ(network.name(), "Home");
}

TEST_F(NetworkTest, SeesThroughAVpn) {
    start_manager();
    const auto tunnel = root + "/ActiveConnection/9";
    peer->objects[tunnel][nm::active] = active("Work", "wireguard", 2, root + "/Devices/9");
    // The tunnel carries everything, so it is the primary connection.
    peer->objects[root][nm::manager]["PrimaryConnection"] = value("o", tunnel);
    peer->objects[root][nm::manager]["ActiveConnections"] = paths({tunnel, home});
    const Source::Hold hold(network);
    until([&] { return network.available(); });
    EXPECT_EQ(network.kind(), NetworkKind::wifi);
    EXPECT_EQ(network.name(), "Home");
    EXPECT_EQ(network.vpns(), std::vector<std::string>{"Work"});
    peer->change(tunnel, nm::active, {{"State", value("u", 3U)}});
    until([&] { return network.vpns().empty(); });
    EXPECT_EQ(network.kind(), NetworkKind::wifi);
}

TEST_F(NetworkTest, SurvivesNetworkManagerComingAndGoing) {
    const Source::Hold hold(network);
    settle();
    EXPECT_FALSE(network.available());
    for (int i = 0; i < 2; ++i) {
        start_manager();
        until([&] { return network.signal() == 72; });
        peer.reset();
        until([&] { return !network.available(); });
        EXPECT_EQ(network.kind(), NetworkKind::none);
        EXPECT_TRUE(network.addresses().empty());
    }
}

TEST_F(NetworkTest, SaysWhyItCannotDisconnect) {
    const Source::Hold hold(network);
    settle();
    std::string log;
    const auto note = [&](const std::expected<void, BusError> &result) {
        log += result ? "ok " : std::string(to_string(wifi_problem(result.error()))) + " ";
    };
    network.disconnect(note);
    until([&] { return !log.empty(); });
    EXPECT_EQ(log, "unavailable ");
    // It is there, but not connected.
    start_manager();
    peer->objects[root][nm::manager]["PrimaryConnection"] = value("o", "/");
    peer->objects[root][nm::manager]["ActiveConnections"] = paths({});
    until([&] { return network.available(); });
    network.disconnect(note);
    until([&] { return log != "unavailable "; });
    EXPECT_EQ(log, "unavailable failed ");
}

TEST_F(NetworkTest, ChangesTheRadioAndDisconnects) {
    start_manager();
    const Source::Hold hold(network);
    until([&] { return network.available(); });
    std::string log;
    const auto note = [&](const std::expected<void, BusError> &result) {
        log += result ? "ok " : result.error().name + " ";
    };
    network.enable_wifi(false, note);
    until([&] { return !network.wifi_enabled() && !log.empty(); });
    peer->on_call = [&](const Message &call) {
        if (call.member() != "Disconnect") {
            return false;
        }
        EXPECT_EQ(call.path(), wifi_card);
        peer->answer(call);
        return true;
    };
    network.disconnect(note);
    until([&] { return log == "ok ok "; });
}

class WifiTest : public NetworkTest {
  protected:
    void start_everything() {
        start_manager();
        auto &objects = peer->objects;
        objects[wifi_card][nm::wireless]["AccessPoints"] =
            paths({point + "1", point + "2", point + "3", point + "4", point + "5"});
        objects[point + "2"][nm::access_point] = access_point("Home", 31);
        objects[point + "3"][nm::access_point] = access_point("Cafe", 90, 0);
        objects[point + "4"][nm::access_point] = access_point("Neighbour", 58, 0x400);
        objects[point + "5"][nm::access_point] = access_point("", 99);
        add_profile("1", "Home", "wpa-psk");
        add_profile("2", "Holiday", "sae");
        add_profile("3", "My hotspot", "wpa-psk", "ap");
        peer->on_call = [this](const Message &call) { return answer(call); };
    }
    void add_profile(const std::string &number, const std::string &name, const std::string &keys,
                     const std::string &mode = "infrastructure") {
        const auto path = root + "/Settings/" + number;
        peer->objects[path][nm::profile] = {{"Unsaved", value("b", 0)}};
        profiles[path] = {
            {"connection",
             {{"id", value("s", name)},
              {"type", value("s", "802-11-wireless")},
              {"timestamp", value("t", 5UL)}}},
            {"802-11-wireless", {{"ssid", ssid(name)}, {"mode", value("s", mode)}}},
            {"802-11-wireless-security",
             {{"key-mgmt", value("s", keys)}, {"leap-username", value("s", "kept")}}},
            {"ipv4", {{"dns", value("au", 2, 1U, 2U)}, {"method", value("s", "manual")}}}};
    }
    bool answer(const Message &call) {
        const auto member = std::string(call.member());
        const auto path = std::string(call.path());
        if (member == "GetSettings") {
            auto reply = Bus::answer(call);
            Peer::append(reply, profiles[path]);
            peer->send(reply);
        } else if (member == "GetSecrets") {
            if (old_password.empty()) {
                peer->refuse(call, "org.freedesktop.NetworkManager.AgentManager.NoSecrets");
                return true;
            }
            auto reply = Bus::answer(call);
            Peer::append(reply,
                         {{"802-11-wireless-security", {{"psk", value("s", old_password)}}}});
            peer->send(reply);
        } else if (member == "RequestScan") {
            ++scans;
            peer->answer(call);
        } else if (member == "AddAndActivateConnection2") {
            auto reader = call.read();
            std::string persist;
            reader.dictionary([&](std::string_view section, Reader &) {
                reader.dictionary([&](std::string_view key, Reader &) {
                    if (section == "802-11-wireless-security" && key == "psk") {
                        reader.read(password);
                    }
                });
            });
            std::string device;
            reader.read(device);
            reader.read(chosen);
            reader.dictionary([&](std::string_view, Reader &) { reader.read(persist); });
            EXPECT_EQ(persist, "memory");
            EXPECT_EQ(device, wifi_card);
            const auto reply =
                Bus::answer(call).add("oo", (root + "/Settings/7").c_str(), attempt.c_str());
            peer->send(Message(reply).add("a{sv}", 0));
        } else if (member == "ActivateConnection") {
            auto reader = call.read();
            reader.read(activated);
            reader.skip();
            reader.read(chosen);
            peer->send(Bus::answer(call).add("o", attempt.c_str()));
        } else if (member == "Update2" || member == "Delete" || member == "DeactivateConnection") {
            updates.push_back(call);
            peer->send(member == "Update2" ? Bus::answer(call).add("a{sv}", 0) : Bus::answer(call));
        } else {
            return false;
        }
        return true;
    }
    void outcome(std::uint32_t state, std::uint32_t reason, std::uint32_t device_reason = 0) {
        if (device_reason != 0) {
            peer->send(peer->signal(wifi_card, nm::device, "StateChanged")
                           .add("uuu", 120U, 50U, device_reason));
        }
        peer->send(peer->signal(attempt, nm::active, "StateChanged").add("uu", state, reason));
    }
    const WifiNetwork *find(const std::string &name) {
        const auto &list = wifi.networks();
        const auto found = std::ranges::find(list, name, &WifiNetwork::name);
        return found == list.end() ? nullptr : &*found;
    }
    // A setting about security in a call of Update2.
    static std::string setting(const Message &update, std::string_view name) {
        std::string text;
        auto reader = update.read();
        reader.dictionary([&](std::string_view section, Reader &) {
            reader.dictionary([&](std::string_view key, Reader &) {
                if (section == "802-11-wireless-security" && key == name) {
                    reader.read(text);
                }
            });
        });
        return text;
    }
    // Connects and gives the result as text.
    void connect(const std::string &name, const std::string &secret) {
        result.clear();
        chosen.clear();
        ASSERT_TRUE(find(name));
        wifi.connect(find(name)->id, secret, [&](const std::expected<void, WifiError> &answer) {
            result += answer ? "connected" : std::string(to_string(answer.error().problem));
        });
        EXPECT_EQ(result, "");
    }

    std::map<std::string, std::map<std::string, Properties>> profiles;
    const std::string attempt = root + "/ActiveConnection/7";
    std::string password, old_password, chosen, activated, result;
    std::vector<Message> updates;
    int scans = 0;
    WifiNetworks wifi{bus, 15s};
};

TEST_F(WifiTest, ListsNetworksOnce) {
    start_everything();
    const Source::Hold hold(wifi);
    until([&] { return find("Holiday") != nullptr; });
    std::vector<std::string> names;
    for (const auto &network : wifi.networks()) {
        names.push_back(network.name);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"Home", "Cafe", "Neighbour", "Holiday"}));
    const auto *home_network = find("Home");
    EXPECT_EQ(home_network->signal, 70);
    EXPECT_TRUE(home_network->active && home_network->saved && home_network->in_range);
    EXPECT_EQ(home_network->security, WifiSecurity::personal);
    EXPECT_EQ(find("Cafe")->security, WifiSecurity::open);
    EXPECT_FALSE(find("Cafe")->saved);
    EXPECT_FALSE(find("Holiday")->in_range);
    until([&] { return scans == 1; });

    // The same name with other security is another network.
    peer->add(point + "6", {{nm::access_point, access_point("Home", 80, 0)}});
    until([&] { return wifi.networks().size() == 5; });
    peer->remove(point + "6", {nm::access_point});
    peer->change(point + "1", nm::access_point, {{"Strength", value("y", 20)}});
    until([&] { return wifi.networks().size() == 4 && find("Home")->signal == 30; });
}

TEST_F(WifiTest, ScansAsOftenAsItIsTold) {
    start_everything();
    const Source::Hold hold(wifi);
    until([&] { return find("Holiday") != nullptr && scans == 1; });
    wifi.set_scan_interval(20ms);
    until([&] { return scans >= 4; });
    wifi.set_scan_interval(1h);
    // Calls arrive in order, so the scans from before are over after this one.
    bool done = false;
    wifi.forget(find("Holiday")->id, [&](const auto &) { done = true; });
    until([&] { return done; });
    const int now = scans;
    wakeups(200ms);
    EXPECT_EQ(scans, now);
}

TEST_F(WifiTest, FollowsNothingWhileTheListIsClosed) {
    start_everything();
    {
        const Source::Hold hold(wifi);
        until([&] { return !wifi.networks().empty() && scans == 1; });
    }
    Reactor::stop_unused_services();
    settle();
    const auto calls = peer->calls.size();
    peer->change(point + "1", nm::access_point, {{"Strength", value("y", 20)}});
    EXPECT_EQ(wakeups(200ms), 0);
    EXPECT_EQ(peer->calls.size(), calls);
}

TEST_F(WifiTest, MergesAScanIntoOneChange) {
    start_everything();
    int runs = 0;
    effects.add<Watch>(runs, [&] { wifi.networks(); });
    until([&] { return find("Holiday") != nullptr && scans == 1; });
    settle();
    const int before = runs;
    for (int i = 0; i < 100; ++i) {
        const auto path = point + std::to_string(100 + i);
        peer->add(path, {{nm::access_point, access_point("Net " + std::to_string(i), 50)}});
    }
    until([&] { return wifi.networks().size() == 104; });
    EXPECT_LE(runs - before, 10);
}

TEST_F(WifiTest, ConnectsToANewNetworkAndSavesItAfterwards) {
    start_everything();
    const Source::Hold hold(wifi);
    until([&] { return find("Holiday") != nullptr; });
    connect("Neighbour", "");
    until([&] { return !result.empty(); });
    EXPECT_EQ(result, "password_required");

    connect("Neighbour", "wrong");
    EXPECT_EQ(wifi.connecting(), find("Neighbour")->id);
    until([&] { return !chosen.empty(); });
    EXPECT_EQ(password, "wrong");
    EXPECT_EQ(chosen, point + "4");
    // Another connection ends at the same time.
    peer->send(peer->signal(home, nm::active, "StateChanged").add("uu", 4U, 3U));
    settle();
    EXPECT_EQ(result, "");
    outcome(4, 3, 7);
    until([&] { return !result.empty(); });
    EXPECT_EQ(result, "password_rejected");
    EXPECT_EQ(wifi.connecting(), "");
    until([&] { return updates.size() == 1; });
    EXPECT_EQ(updates[0].member(), "Delete");
    EXPECT_EQ(updates[0].path(), root + "/Settings/7");

    connect("Neighbour", "right");
    until([&] { return password == "right"; });
    outcome(2, 1);
    until([&] { return !result.empty() && updates.size() == 2; });
    EXPECT_EQ(result, "connected");
    EXPECT_EQ(updates[1].member(), "Update2");
    auto reader = updates[1].read();
    std::uint32_t flags = 0;
    EXPECT_TRUE(reader.skip() && reader.read(flags));
    EXPECT_EQ(flags, 1U);
}

TEST_F(WifiTest, UsesWhatIsSaved) {
    start_everything();
    const Source::Hold hold(wifi);
    until([&] { return find("Holiday") != nullptr; });
    connect("Home", "");
    until([&] { return !chosen.empty(); });
    EXPECT_EQ(activated, root + "/Settings/1");
    // The strongest of its access points.
    EXPECT_EQ(chosen, point + "1");
    outcome(4, 9);
    until([&] { return !result.empty(); });
    EXPECT_EQ(result, "password_required");
    EXPECT_TRUE(updates.empty());

    // A new password replaces only the password.
    connect("Home", "secret");
    until([&] { return !chosen.empty(); });
    ASSERT_EQ(updates.size(), 1U);
    std::map<std::string, std::string> settings;
    auto reader = updates[0].read();
    reader.dictionary([&](std::string_view section, Reader &) {
        reader.dictionary([&](std::string_view key, Reader &) {
            auto &entry = settings[std::string(section) + "." + std::string(key)];
            if (!reader.read(entry)) {
                entry = reader.type();
            }
        });
    });
    EXPECT_EQ(settings["802-11-wireless-security.psk"], "secret");
    EXPECT_EQ(settings["802-11-wireless-security.key-mgmt"], "wpa-psk");
    EXPECT_EQ(settings["802-11-wireless-security.leap-username"], "kept");
    EXPECT_EQ(settings["802-11-wireless.ssid"], "a");
    EXPECT_EQ(settings["ipv4.dns"], "a");
    EXPECT_EQ(settings["ipv4.method"], "manual");
    EXPECT_EQ(settings.size(), 10U);
    outcome(2, 1);
    until([&] { return result == "connected" && updates.size() == 2; });

    bool forgotten = false;
    wifi.forget(find("Home")->id, [&](const std::expected<void, BusError> &answer) {
        forgotten = answer.has_value();
    });
    until([&] { return forgotten; });
    EXPECT_EQ(updates[2].member(), "Delete");
    EXPECT_EQ(updates[2].path(), root + "/Settings/1");
}

TEST_F(WifiTest, ReportsEveryKindOfFailure) {
    start_everything();
    const Source::Hold hold(wifi);
    until([&] { return find("Holiday") != nullptr; });
    const struct {
        std::uint32_t reason;
        std::uint32_t device_reason;
        const char *result;
    } cases[] = {{3, 53, "not_found"}, {3, 17, "no_address"}, {6, 0, "timed_out"},
                 {2, 0, "cancelled"},  {3, 9, "failed"},      {9999, 9999, "failed"}};
    for (const auto &item : cases) {
        connect("Cafe", "");
        until([&] { return !chosen.empty(); });
        outcome(4, item.reason, item.device_reason);
        until([&] { return !result.empty(); });
        EXPECT_EQ(result, item.result);
    }
    connect("Holiday", "");
    until([&] { return !result.empty(); });
    EXPECT_EQ(result, "not_found");

    connect("Cafe", "");
    until([&] { return !chosen.empty(); });
    settle();
    updates.clear();
    wifi.cancel();
    until([&] { return !result.empty(); });
    EXPECT_EQ(result, "cancelled");
    until([&] { return updates.size() == 2; });
    EXPECT_EQ(updates[0].member(), "DeactivateConnection");

    peer->on_call = [&](const Message &call) {
        if (call.member() == "AddAndActivateConnection2") {
            peer->refuse(call, "org.freedesktop.NetworkManager.PermissionDenied");
            return true;
        }
        return answer(call);
    };
    connect("Cafe", "");
    until([&] { return !result.empty(); });
    EXPECT_EQ(result, "denied");
}

TEST_F(WifiTest, AnswersEveryAttemptEvenIfOneStartsTheNext) {
    start_everything();
    const Source::Hold hold(wifi);
    until([&] { return find("Holiday") != nullptr; });
    const auto cafe = find("Cafe")->id;
    std::string log;
    const auto note = [&log](const std::string &name) {
        return [&log, name](const std::expected<void, WifiError> &answer) {
            log += name + (answer ? " connected, "
                                  : " " + std::string(to_string(answer.error().problem)) + ", ");
        };
    };
    wifi.connect(cafe, "", [&](const std::expected<void, WifiError> &answer) {
        note("first")(answer);
        wifi.connect(cafe, "", note("again"));
    });
    until([&] { return !chosen.empty(); });
    const auto point_of_cafe = std::exchange(chosen, {});
    wifi.connect(find("Home")->id, "", note("other"));
    EXPECT_EQ(log, "");
    // NetworkManager can only say something about an attempt that it knows.
    until([&] { return log == "first cancelled, other cancelled, " && chosen == point_of_cafe; });
    outcome(2, 1);
    until([&] { return log == "first cancelled, other cancelled, again connected, "; });
}

TEST_F(WifiTest, PutsAnOldPasswordBackIfTheNewOneFails) {
    start_everything();
    const auto profile = root + "/Settings/1";
    old_password = "old one";
    const Source::Hold hold(wifi);
    until([&] { return find("Holiday") != nullptr; });
    connect("Home", "wrong");
    until([&] { return !chosen.empty(); });
    ASSERT_EQ(updates.size(), 1U);
    EXPECT_EQ(setting(updates[0], "psk"), "wrong");
    outcome(4, 9);
    until([&] { return result == "password_rejected" && updates.size() == 2; });
    EXPECT_EQ(updates[1].member(), "Update2");
    EXPECT_EQ(updates[1].path(), profile);
    EXPECT_EQ(setting(updates[1], "psk"), "old one");
    EXPECT_EQ(setting(updates[1], "leap-username"), "kept");

    // If there is none, there is nothing to put back.
    old_password.clear();
    updates.clear();
    connect("Home", "wrong");
    until([&] { return !chosen.empty(); });
    outcome(4, 9);
    until([&] { return result == "password_rejected"; });
    settle();
    EXPECT_EQ(updates.size(), 1U);
}

TEST_F(WifiTest, SurvivesNetworkManagerVanishingWhileConnecting) {
    start_everything();
    const Source::Hold hold(wifi);
    until([&] { return find("Holiday") != nullptr; });
    peer->on_call = [&](const Message &call) {
        if (call.member() == "AddAndActivateConnection2") {
            chosen = "asked";
            return true;
        }
        return answer(call);
    };
    connect("Cafe", "");
    until([&] { return !chosen.empty(); });
    peer.reset();
    until([&] { return wifi.networks().empty() && !result.empty(); });
    EXPECT_EQ(wifi.connecting(), "");
    // Whoever still has one of the networks hears why nothing works.
    result.clear();
    wifi.forget("personal-486f6d65", [&](const std::expected<void, BusError> &answer) {
        result = answer ? "ok" : std::string(to_string(wifi_problem(answer.error())));
    });
    until([&] { return !result.empty(); });
    EXPECT_EQ(result, "unavailable");
}

} // namespace
} // namespace minnow
