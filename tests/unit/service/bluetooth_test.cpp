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

} // namespace
} // namespace minnow
