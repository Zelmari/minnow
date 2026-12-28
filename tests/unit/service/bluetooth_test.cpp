#include "service/bluetooth.hpp"

#include "fake_bus.hpp"

#include <gtest/gtest.h>

namespace minnow {
namespace {

using namespace test;

constexpr const char *adapter = "org.bluez.Adapter1";
constexpr const char *device = "org.bluez.Device1";
constexpr const char *battery = "org.bluez.Battery1";
const std::string radio = "/org/bluez/hci0";
const std::string headset = radio + "/dev_1";
const std::string mouse = radio + "/dev_2";

class BluetoothTest : public BusTest {
  protected:
    static Properties paired(const char *address, const char *name, const std::string &on = radio) {
        return {{"Adapter", value("o", on)}, {"Address", value("s", address)},
                {"Alias", value("s", name)}, {"Icon", value("s", "audio-headset")},
                {"Paired", value("b", 1)},   {"Connected", value("b", 0)}};
    }
    void start_bluez(bool powered = true) {
        peer =
            std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{"org.bluez"});
        peer->objects[radio][adapter] = {{"Powered", value("b", powered ? 1 : 0)}};
        peer->objects[headset][device] = paired("00:01", "Headset");
        peer->objects[mouse][device] = paired("00:02", "Mouse");
        peer->objects[mouse][device]["Connected"] = value("b", 1);
        peer->objects[mouse][battery] = {{"Percentage", value("y", 80)}};
        peer->objects[radio + "/dev_3"][device] = paired("00:03", "Neighbour");
        peer->objects[radio + "/dev_3"][device]["Paired"] = value("b", 0);
        peer->on_call = [this](const Message &call) {
            if (call.interface() != device && call.member() != "RemoveDevice") {
                return false;
            }
            asked.push_back(call);
            return true;
        };
    }
    std::string list() {
        std::string text;
        for (const auto &item : bluetooth.devices()) {
            text += item.name + ":" + std::string(to_string(item.state)) +
                    (item.battery ? ":" + std::to_string(*item.battery) : "") + " ";
        }
        return text;
    }
    Bluetooth::Done note() {
        return [this](const std::expected<void, BluetoothError> &answer) {
            result += (answer ? "ok" : answer.error().message) + ". ";
            problem = answer ? std::nullopt : std::optional(answer.error().problem);
        };
    }
    std::unique_ptr<Peer> peer;
    std::vector<Message> asked;
    std::string result;
    std::optional<BluetoothProblem> problem; // of the last answer
    Bluetooth bluetooth{bus};
};

TEST_F(BluetoothTest, ShowsTheRadioAndPairedDevices) {
    start_bluez();
    int runs = 0;
    effects.add<Watch>(runs, [&] {
        bluetooth.available();
        bluetooth.powered();
        bluetooth.devices();
    });
    until([&] { return bluetooth.available(); });
    EXPECT_TRUE(bluetooth.powered());
    EXPECT_EQ(list(), "Mouse:connected:80 Headset:disconnected ");
    EXPECT_EQ(bluetooth.devices()[0].id, "00:02");
    EXPECT_EQ(bluetooth.devices()[0].icon, "audio-headset");
    EXPECT_EQ(peer->calls.size(), 1U);
    settle();
    // The neighbour moves around. Nobody cares.
    const int before = runs;
    for (int i = 0; i < 20; ++i) {
        peer->change(radio + "/dev_3", device, {{"RSSI", value("n", -40 - i)}});
    }
    settle();
    EXPECT_EQ(runs, before);

    peer->change(mouse, battery, {{"Percentage", value("y", 79)}});
    until([&] { return list().starts_with("Mouse:connected:79"); });
    peer->remove(mouse, {battery});
    until([&] { return list().starts_with("Mouse:connected "); });
    peer->change(headset, device, {{"Connected", value("b", 1)}});
    peer->add(headset, {{battery, {}}});
    until([&] { return list() == "Headset:connected Mouse:connected "; });
    peer->remove(headset, {device, battery});
    until([&] { return list() == "Mouse:connected "; });
}

TEST_F(BluetoothTest, ConnectsAndDisconnects) {
    start_bluez();
    const Source::Hold hold(bluetooth);
    until([&] { return bluetooth.available(); });
    bluetooth.connect("00:01", note());
    EXPECT_EQ(list(), "Mouse:connected:80 Headset:connecting ");
    until([&] { return asked.size() == 1; });
    EXPECT_EQ(asked[0].member(), "Connect");
    EXPECT_EQ(asked[0].path(), headset);
    peer->change(headset, device, {{"Connected", value("b", 1)}});
    peer->answer(asked[0]);
    until([&] { return result == "ok. "; });
    until([&] { return list() == "Headset:connected Mouse:connected:80 "; });

    // The second request counts, whatever comes of the first.
    result.clear();
    bluetooth.disconnect("00:01", note());
    bluetooth.connect("00:01", note());
    until([&] { return asked.size() == 3; });
    peer->answer(asked[1]);
    until([&] { return result == "ok. "; });
    EXPECT_EQ(list(), "Mouse:connected:80 Headset:connecting ");
    peer->change(headset, device, {{"Connected", value("b", 0)}});
    peer->refuse(asked[2], "org.bluez.Error.Failed", "br-connection-page-timeout");
    until([&] { return result == "ok. The device did not answer. Is it on and close?. "; });
    EXPECT_EQ(list(), "Mouse:connected:80 Headset:disconnected ");

    result.clear();
    bluetooth.connect("00:09", note());
    EXPECT_EQ(result, "");
    until([&] { return result == "This device is not paired. "; });
    result.clear();
    bluetooth.forget("00:01", note());
    until([&] { return asked.size() == 4; });
    EXPECT_EQ(asked[3].path(), radio);
    std::string path;
    EXPECT_TRUE(asked[3].read().read(path));
    EXPECT_EQ(path, headset);
    peer->answer(asked[3]);
    until([&] { return result == "ok. "; });
}

TEST_F(BluetoothTest, TurnsTheRadioOnAndOff) {
    start_bluez(false);
    const Source::Hold hold(bluetooth);
    bluetooth.power(true, note());
    until([&] { return result == "There is no Bluetooth. "; });
    until([&] { return bluetooth.available(); });
    EXPECT_FALSE(bluetooth.powered());
    result.clear();
    bluetooth.power(true, note());
    until([&] { return bluetooth.powered() && result == "ok. "; });
    peer->on_call = [&](const Message &call) {
        peer->refuse(call, "org.bluez.Error.Blocked", "Blocked through rfkill");
        return true;
    };
    result.clear();
    bluetooth.power(false, note());
    until([&] { return result == "Bluetooth is blocked by airplane mode or a switch. "; });
    EXPECT_TRUE(bluetooth.powered());
}

TEST_F(BluetoothTest, HasAWordForEachProblem) {
    using enum BluetoothProblem;
    start_bluez(false);
    const Source::Hold hold(bluetooth);
    const auto expect = [&](BluetoothProblem expected, const std::function<void()> &action) {
        result.clear();
        action();
        until([&] { return !result.empty(); });
        EXPECT_EQ(problem, expected) << result;
    };
    const auto connect = [&] { bluetooth.connect("00:01", note()); };
    expect(unavailable, [&] { bluetooth.power(true, note()); });
    until([&] { return bluetooth.available(); });
    expect(not_paired, [&] { bluetooth.connect("00:09", note()); });
    expect(not_paired, [&] { bluetooth.forget("00:09", note()); });

    std::string name, text;
    peer->on_call = [&](const Message &call) {
        peer->refuse(call, name.c_str(), text.c_str());
        return true;
    };
    struct Case {
        const char *name, *text;
        BluetoothProblem problem;
    };
    for (const auto &[error, words, expected] :
         {Case{"org.bluez.Error.Failed", "br-connection-page-timeout", no_answer},
          Case{"org.freedesktop.DBus.Error.NoReply", "", no_answer},
          Case{"org.bluez.Error.NotReady", "Resource Not Ready", off},
          Case{"org.bluez.Error.Failed", "Blocked through rfkill", blocked},
          Case{"org.bluez.Error.InProgress", "Operation already in progress", busy},
          Case{"org.bluez.Error.DoesNotExist", "Does Not Exist", not_paired},
          Case{"org.freedesktop.DBus.Error.AccessDenied", "no", denied},
          Case{"org.bluez.Error.Failed", "something new", failed}}) {
        name = error;
        text = words;
        expect(expected, connect);
        expect(expected, [&] { bluetooth.forget("00:01", note()); });
    }
}

TEST_F(BluetoothTest, UsesTheRadioThatIsOn) {
    start_bluez(false);
    peer->objects["/org/bluez/hci1"][adapter] = {{"Powered", value("b", 1)}};
    peer->objects["/org/bluez/hci1/dev_1"][device] = paired("00:01", "Speaker", "/org/bluez/hci1");
    const Source::Hold hold(bluetooth);
    until([&] { return bluetooth.available(); });
    EXPECT_TRUE(bluetooth.powered());
    EXPECT_EQ(list(), "Speaker:disconnected ");
    peer->remove("/org/bluez/hci1", {adapter});
    until([&] { return !bluetooth.powered(); });
    EXPECT_TRUE(bluetooth.available());
    EXPECT_EQ(list(), "Mouse:connected:80 Headset:disconnected ");
}

TEST_F(BluetoothTest, SurvivesBluezComingAndGoing) {
    const Source::Hold hold(bluetooth);
    settle();
    EXPECT_FALSE(bluetooth.available());
    for (int i = 0; i < 2; ++i) {
        start_bluez();
        until([&] { return bluetooth.available(); });
        result.clear();
        bluetooth.connect("00:01", note());
        peer.reset();
        asked.clear();
        until([&] { return !bluetooth.available() && !result.empty(); });
        EXPECT_TRUE(bluetooth.devices().empty());
        EXPECT_FALSE(bluetooth.powered());
    }
}

TEST_F(BluetoothTest, TellsTheResultEvenAfterItIsGone) {
    start_bluez();
    auto own = std::make_unique<Bluetooth>(bus);
    std::optional<Source::Hold> hold(std::in_place, *own);
    until([&] { return own->available(); });
    own->connect("00:01", note());
    until([&] { return asked.size() == 1; });
    hold.reset();
    own.reset();
    peer->answer(asked[0]);
    until([&] { return result == "ok. "; });
}

TEST_F(BluetoothTest, IgnoresNonsense) {
    start_bluez();
    peer->objects[mouse][battery]["Percentage"] = value("y", 200);
    peer->objects[headset][device]["Alias"] = value("i", 5);
    peer->objects[headset][device]["Connected"] = value("s", "yes");
    peer->objects["/strange"][battery] = {{"Percentage", value("s", "full")}};
    const Source::Hold hold(bluetooth);
    until([&] { return bluetooth.available(); });
    EXPECT_EQ(list(), "Mouse:connected 00:01:disconnected ");
    // Many devices at once, as in a crowded place.
    for (int i = 0; i < 700; ++i) {
        peer->add(radio + "/dev_x" + std::to_string(i), {{device, paired("00:04", "Many")}});
    }
    until([&] { return bluetooth.devices().size() >= limits::list - 3; });
    settle();
    EXPECT_LE(bluetooth.devices().size(), limits::list);
}

// Devices that are not paired yet, and the search for them.
class NearbyTest : public BluetoothTest {
  protected:
    void SetUp() override {
        start_bluez();
        add_nearby(radio + "/dev_4", "00:04", "Speaker", -40);
        add_nearby(radio + "/dev_5", "00:05", "Watch", -100);
        // Answers what is not about a device, and keeps the rest.
        peer->on_call = [this](const Message &call) {
            if (call.interface() == adapter && call.member() != "RemoveDevice") {
                searches.push_back(std::string(call.member()));
                if (search_error.empty()) {
                    peer->answer(call);
                } else {
                    peer->refuse(call, search_error.c_str(), "No");
                }
                return true;
            }
            if (call.interface() != device && call.member() != "RemoveDevice") {
                return false;
            }
            asked.push_back(call);
            return true;
        };
    }
    void add_nearby(const std::string &path, const char *address, const char *name, int rssi) {
        auto properties = paired(address, name);
        properties["Paired"] = value("b", 0);
        properties["RSSI"] = value("n", rssi);
        peer->objects[path][device] = properties;
    }
    std::string near() {
        std::string text;
        for (const auto &item : bluetooth.nearby()) {
            text += item.name + ":" + (item.signal ? std::to_string(*item.signal) : "-") + ":" +
                    std::string(to_string(item.state)) + " ";
        }
        return text;
    }
    // Shows the list, as a panel would.
    void show() {
        effects.add<Watch>(runs, [this] { bluetooth.nearby(); });
        until([&] { return !bluetooth.nearby().empty(); });
    }
    std::vector<std::string> searches;
    std::string search_error;
    int runs = 0;
};

TEST_F(NearbyTest, ListsDevicesInTheOrderTheyAppeared) {
    show();
    EXPECT_EQ(near(), "Neighbour:-:disconnected Speaker:100:disconnected Watch:0:disconnected ");
    EXPECT_EQ(list(), "Mouse:connected:80 Headset:disconnected ");
    peer->add(radio + "/dev_6", {{device, paired("00:06", "Aardvark")}});
    peer->change(radio + "/dev_6", device, {{"Paired", value("b", 0)}, {"RSSI", value("n", -70)}});
    until([&] { return near().ends_with("Aardvark:50:disconnected "); });
    // Signals change all the time, but the list is made once for all of them.
    settle();
    const int before = runs;
    for (int i = 0; i < 50; ++i) {
        peer->change(radio + "/dev_4", device, {{"RSSI", value("n", -41 - i % 3)}});
    }
    until([&] { return near().contains("Speaker:95"); });
    settle();
    EXPECT_LE(runs - before, 3);
    peer->remove(radio + "/dev_4", {device});
    until([&] { return !near().contains("Speaker"); });
    // Nothing is searched for by reading.
    EXPECT_TRUE(searches.empty());
}

TEST_F(NearbyTest, NamesThatMislead) {
    peer->objects[radio + "/dev_4"][device]["Alias"] = value("s", "00-04");
    peer->objects[radio + "/dev_5"][device]["Alias"] = value("s", "   ");
    peer->objects[radio + "/dev_3"][device]["Alias"] =
        value("s", "My\u202eenohp\u2066 " + std::string(1000, 'x'));
    peer->objects[radio + "/dev_3"][device]["Icon"] = value("s", "phone\nx\u2067");
    show();
    ASSERT_EQ(bluetooth.nearby().size(), 3U);
    const auto &found = bluetooth.nearby();
    EXPECT_TRUE(found[0].name.starts_with("My\ufffdenohp\ufffd xxx")) << found[0].name;
    EXPECT_LE(found[0].name.size(), limits::name);
    EXPECT_EQ(found[0].icon, "phone x\ufffd");
    EXPECT_EQ(found[1].name, "00:04");
    EXPECT_EQ(found[2].name, "00:05");
}

TEST_F(NearbyTest, SearchesUntilTheLimit) {
    show();
    bluetooth.set_discovery_limit(300ms);
    const auto begin = Loop::Clock::now();
    bluetooth.start_discovery(note());
    until([&] { return result == "ok. "; });
    EXPECT_TRUE(bluetooth.discovering());
    EXPECT_EQ(searches, std::vector<std::string>{"StartDiscovery"});
    until([&] { return !bluetooth.discovering(); });
    EXPECT_GE(Loop::Clock::now() - begin, 300ms);
    until([&] { return searches.size() == 2; });
    EXPECT_EQ(searches, (std::vector<std::string>{"StartDiscovery", "StopDiscovery"}));

    // Starting again while it searches only begins the time anew.
    bluetooth.set_discovery_limit(1h);
    result.clear();
    bluetooth.start_discovery(note());
    bluetooth.start_discovery(note());
    until([&] { return result == "ok. ok. "; });
    bluetooth.start_discovery(note());
    until([&] { return result == "ok. ok. ok. "; });
    EXPECT_EQ(searches.size(), 3U);
    bluetooth.stop_discovery();
    EXPECT_FALSE(bluetooth.discovering());
    until([&] { return searches.size() == 4; });
    ASSERT_EQ(searches.size(), 4U);
    EXPECT_EQ(searches[3], "StopDiscovery");
    // Stopping twice says nothing more.
    bluetooth.stop_discovery();
    settle();
    EXPECT_EQ(searches.size(), 4U);
}

TEST_F(NearbyTest, StopsSearchingWhenNobodyShowsTheList) {
    const Source::Hold hold(bluetooth);
    until([&] { return bluetooth.available(); });
    const auto begin = Loop::Clock::now();
    bluetooth.start_discovery(note());
    until([&] { return result == "ok. "; });
    EXPECT_TRUE(bluetooth.discovering());
    until([&] { return searches.size() == 2; });
    EXPECT_GE(Loop::Clock::now() - begin, 5s);
    EXPECT_FALSE(bluetooth.discovering());
    EXPECT_EQ(searches, (std::vector<std::string>{"StartDiscovery", "StopDiscovery"}));
}

TEST_F(NearbyTest, SaysWhySearchingFails) {
    show();
    search_error = "org.bluez.Error.NotReady";
    bluetooth.start_discovery(note());
    until([&] { return !result.empty(); });
    EXPECT_EQ(problem, BluetoothProblem::off);
    EXPECT_FALSE(bluetooth.discovering());
    search_error = "org.bluez.Error.InProgress";
    result.clear();
    bluetooth.start_discovery(note());
    until([&] { return !result.empty(); });
    EXPECT_EQ(problem, BluetoothProblem::busy);

    // A search that is stopped before it began.
    search_error.clear();
    result.clear();
    bluetooth.start_discovery(note());
    bluetooth.stop_discovery();
    until([&] { return !result.empty(); });
    EXPECT_EQ(problem, BluetoothProblem::cancelled);
    settle();
    EXPECT_FALSE(bluetooth.discovering());

    // The radio goes off, or BlueZ goes away.
    result.clear();
    bluetooth.start_discovery(note());
    until([&] { return bluetooth.discovering(); });
    peer->change(radio, adapter, {{"Powered", value("b", 0)}});
    until([&] { return !bluetooth.discovering(); });
    peer->change(radio, adapter, {{"Powered", value("b", 1)}});
    until([&] { return bluetooth.powered(); });
    result.clear();
    bluetooth.start_discovery(note());
    until([&] { return bluetooth.discovering(); });
    peer.reset();
    until([&] { return !bluetooth.discovering() && !bluetooth.available(); });
    EXPECT_TRUE(bluetooth.nearby().empty());
    result.clear();
    bluetooth.start_discovery(note());
    until([&] { return !result.empty(); });
    EXPECT_EQ(problem, BluetoothProblem::unavailable);
}

TEST_F(NearbyTest, Pairs) {
    show();
    bluetooth.pair("00:04", note());
    EXPECT_EQ(near(), "Neighbour:-:disconnected Speaker:100:pairing Watch:0:disconnected ");
    until([&] { return asked.size() == 1; });
    EXPECT_EQ(asked[0].member(), "Pair");
    EXPECT_EQ(asked[0].path(), radio + "/dev_4");
    // It connects first, and stays in its place.
    peer->change(radio + "/dev_4", device, {{"Connected", value("b", 1)}});
    settle();
    EXPECT_EQ(near(), "Neighbour:-:disconnected Speaker:100:pairing Watch:0:disconnected ");
    // Only one attempt at a time.
    bluetooth.pair("00:04", note());
    until([&] { return problem == BluetoothProblem::busy; });
    result.clear();
    peer->change(radio + "/dev_4", device, {{"Paired", value("b", 1)}});
    peer->answer(asked[0]);
    until([&] { return result == "ok. "; });
    EXPECT_EQ(near(), "Neighbour:-:disconnected Watch:0:disconnected ");
    EXPECT_EQ(list(), "Mouse:connected:80 Speaker:connected Headset:disconnected ");
    EXPECT_FALSE(bluetooth.devices()[1].trusted);

    result.clear();
    bluetooth.trust("00:04", true, note());
    until([&] { return result == "ok. " && bluetooth.devices()[1].trusted; });
    EXPECT_EQ(peer->count("Set " + radio + "/dev_4"), 1U);
}

TEST_F(NearbyTest, SaysHowPairingEnded) {
    show();
    const auto expect = [&](const char *error, std::optional<BluetoothProblem> expected) {
        result.clear();
        problem.reset();
        bluetooth.pair("00:05", note());
        until([&] { return !asked.empty(); });
        if (error) {
            peer->refuse(asked.back(), error, "No");
        } else {
            peer->answer(asked.back());
        }
        asked.clear();
        until([&] { return !result.empty(); });
        EXPECT_EQ(problem, expected) << error;
    };
    using enum BluetoothProblem;
    expect("org.bluez.Error.AuthenticationCanceled", cancelled);
    expect("org.bluez.Error.AuthenticationFailed", rejected);
    expect("org.bluez.Error.AuthenticationRejected", rejected);
    expect("org.bluez.Error.AuthenticationTimeout", no_answer);
    expect("org.bluez.Error.ConnectionAttemptFailed", no_answer);
    expect("org.bluez.Error.InProgress", busy);
    // Paired already.
    expect("org.bluez.Error.AlreadyExists", std::nullopt);
    expect(nullptr, std::nullopt);
    result.clear();
    bluetooth.pair("00:09", note());
    until([&] { return problem == no_answer; });

    // The user cancels.
    bluetooth.pair("00:05", note());
    until([&] { return asked.size() == 1; });
    bluetooth.cancel_pairing("00:05");
    until([&] { return asked.size() == 2; });
    EXPECT_EQ(asked[1].member(), "CancelPairing");
    EXPECT_EQ(asked[1].path(), radio + "/dev_5");
    peer->refuse(asked[0], "org.bluez.Error.AuthenticationCanceled", "Authentication Canceled");
    until([&] { return problem == cancelled; });
    EXPECT_EQ(near(), "Neighbour:-:disconnected Speaker:100:disconnected Watch:0:disconnected ");
    // A device nearby can be forgotten as well.
    result.clear();
    bluetooth.forget("00:05", note());
    until([&] { return asked.size() == 3; });
    std::string path;
    EXPECT_TRUE(asked[2].read().read(path));
    EXPECT_EQ(path, radio + "/dev_5");
}

TEST_F(BluetoothTest, NeverStartsBluez) {
    const auto proof = add_lazy_service("org.bluez");
    int runs = 0;
    effects.add<Watch>(runs, [&] {
        bluetooth.available();
        bluetooth.powered();
        bluetooth.devices();
        bluetooth.nearby();
        bluetooth.discovering();
    });
    bluetooth.start_discovery(note());
    bluetooth.pair("00:01", note());
    bluetooth.connect("00:01", note());
    until([&] { return result.size() > 20; });
    settle();
    EXPECT_FALSE(std::filesystem::exists(proof));
    EXPECT_FALSE(bluetooth.available());
}

} // namespace
} // namespace minnow
