#include "service/battery.hpp"

#include "fake_bus.hpp"

#include <gtest/gtest.h>

namespace minnow {
namespace {

using namespace test;

constexpr const char *upower = "org.freedesktop.UPower";
constexpr const char *upower_path = "/org/freedesktop/UPower";
constexpr const char *device = "org.freedesktop.UPower.Device";
const std::string devices_path = "/org/freedesktop/UPower/devices/";
const std::string total = devices_path + "DisplayDevice";

Properties laptop_battery() {
    return {{"Type", value("u", 2U)},           {"IsPresent", value("b", 1)},
            {"Percentage", value("d", 57.4)},   {"State", value("u", 2U)},
            {"TimeToEmpty", value("x", 5459L)}, {"TimeToFull", value("x", 0L)},
            {"EnergyRate", value("d", 6.17)},   {"WarningLevel", value("u", 1U)},
            {"PowerSupply", value("b", 1)},     {"Capacity", value("d", 91.6)},
            {"UpdateTime", value("t", 1UL)},    {"Model", value("s", "BAT-1")}};
}

class BatteryTest : public BusTest {
  protected:
    void start_upower(bool with_battery = true) {
        peer = std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{upower});
        peer->objects[upower_path][upower] = {{"OnBattery", value("b", with_battery ? 1 : 0)}};
        peer->objects[total][device] =
            with_battery ? laptop_battery()
                         : Properties{{"Type", value("u", 0U)}, {"IsPresent", value("b", 0)}};
        peer->on_call = [this](const Message &call) {
            if (call.member() != "EnumerateDevices") {
                return false;
            }
            auto reply = Bus::answer(call);
            reply.open('a', "o");
            for (const auto &[path, interfaces] : peer->objects) {
                if (path != upower_path && path != total) {
                    reply.add("o", path.c_str());
                }
            }
            peer->send(reply.close());
            return true;
        };
    }
    std::unique_ptr<Peer> peer;
    const std::string supplies = daemon.folder() + "/power_supply";
    Battery battery{bus, supplies};
    BatteryDevices list{bus, supplies};
};

TEST_F(BatteryTest, ShowsTheChargeAndItsChanges) {
    start_upower();
    EXPECT_FALSE(bus.connected());
    int runs = 0;
    effects.add<Watch>(runs, [&] { battery.percent(); });
    EXPECT_FALSE(battery.available());
    // The two answers it needs may come at different times.
    std::optional<Message> late;
    const auto usual = std::exchange(peer->on_call, [&](const Message &call) {
        if (call.path() != upower_path) {
            return false;
        }
        late = call;
        return true;
    });
    until([&] { return late && peer->count("GetAll " + total) == 1; });
    settle();
    EXPECT_FALSE(battery.available());
    peer->on_call = usual;
    auto reply = Bus::answer(*late);
    Peer::append(reply, peer->objects[upower_path][upower]);
    peer->send(reply);
    until([&] { return battery.available(); });
    EXPECT_EQ(battery.percent(), 57);
    EXPECT_EQ(battery.state(), ChargeState::discharging);
    EXPECT_EQ(battery.time_left(), 5400);
    EXPECT_EQ(battery.power(), 6.2);
    EXPECT_EQ(battery.warning(), BatteryWarning::none);
    EXPECT_FALSE(battery.plugged_in());
    until([&] { return runs == 2; });

    // Changes too small to see wake nobody up.
    peer->change(total, device,
                 {{"Percentage", value("d", 57.1)}, {"UpdateTime", value("t", 2UL)}});
    settle();
    EXPECT_EQ(runs, 2);

    peer->change(total, device,
                 {{"Percentage", value("d", 14.6)},
                  {"State", value("u", 1U)},
                  {"TimeToFull", value("x", 30L)},
                  {"WarningLevel", value("u", 3U)}});
    peer->change(upower_path, upower, {{"OnBattery", value("b", 0)}});
    until([&] { return battery.plugged_in(); });
    EXPECT_EQ(battery.percent(), 15);
    EXPECT_EQ(battery.state(), ChargeState::charging);
    EXPECT_EQ(battery.time_left(), 60);
    EXPECT_EQ(battery.warning(), BatteryWarning::low);
    until([&] { return runs == 3; });
}

TEST_F(BatteryTest, KnowsWhenThereIsNoBattery) {
    start_upower(false);
    const Source::Hold hold(battery);
    until([&] {
        return peer->count("GetAll " + total) == 1 &&
               peer->count("GetAll " + std::string(upower_path)) == 1;
    });
    settle();
    EXPECT_EQ(peer->calls.size(), 2U);
    EXPECT_FALSE(battery.available());
    EXPECT_EQ(battery.percent(), std::nullopt);
    EXPECT_EQ(battery.time_left(), std::nullopt);
    EXPECT_TRUE(battery.plugged_in());
}

TEST_F(BatteryTest, SurvivesARestartAndALateStart) {
    const Source::Hold hold(battery);
    settle();
    EXPECT_FALSE(battery.available());
    start_upower();
    until([&] { return battery.available(); });
    peer.reset();
    until([&] { return !battery.available(); });
    EXPECT_EQ(battery.percent(), std::nullopt);
    EXPECT_TRUE(battery.plugged_in());
    start_upower();
    until([&] { return battery.available(); });
    EXPECT_EQ(battery.percent(), 57);
}

TEST_F(BatteryTest, IgnoresNonsense) {
    start_upower();
    const Source::Hold hold(battery);
    until([&] { return battery.available(); });
    const double nan = std::numeric_limits<double>::quiet_NaN();
    peer->change(total, device,
                 {{"Percentage", value("d", nan)},
                  {"State", value("u", 77U)},
                  {"TimeToEmpty", value("x", -5L)},
                  {"EnergyRate", value("d", 1e300)},
                  {"WarningLevel", value("s", "help")}});
    until([&] { return !battery.percent().has_value(); });
    EXPECT_EQ(battery.state(), ChargeState::unknown);
    EXPECT_EQ(battery.time_left(), std::nullopt);
    EXPECT_EQ(battery.power(), std::nullopt);
    EXPECT_EQ(battery.warning(), BatteryWarning::none);
    peer->change(total, device,
                 {{"Percentage", value("d", 104.0)}, {"EnergyRate", value("d", -3.0)}});
    until([&] { return battery.percent() == 100; });
    EXPECT_EQ(battery.power(), 3);
}

TEST_F(BatteryTest, ListsEveryDeviceWithABattery) {
    start_upower();
    peer->objects[devices_path + "battery_BAT1"][device] = laptop_battery();
    peer->objects[devices_path + "line_power_AC"][device] = {{"Type", value("u", 1U)},
                                                             {"IsPresent", value("b", 1)}};
    const Properties mouse = {{"Type", value("u", 5U)},
                              {"IsPresent", value("b", 1)},
                              {"Percentage", value("d", 80.0)},
                              {"Model", value("s", std::string(1000, 'M'))}};
    const Source::Hold hold(list);
    until([&] { return list.devices().size() == 1; });
    const auto battery = list.devices()[0];
    EXPECT_EQ(battery.id, "battery_BAT1");
    EXPECT_EQ(battery.name, "BAT-1");
    EXPECT_EQ(battery.kind, "battery");
    EXPECT_EQ(battery.percent, 57);
    EXPECT_EQ(battery.health, 92);
    EXPECT_TRUE(battery.internal);

    const auto path = devices_path + "a_mouse";
    peer->objects[path][device] = mouse;
    // A device that is announced twice is still one device.
    for (int i = 0; i < 2; ++i) {
        peer->send(peer->signal(upower_path, upower, "DeviceAdded").add("o", path.c_str()));
    }
    until([&] { return list.devices().size() == 2; });
    settle();
    ASSERT_EQ(list.devices().size(), 2U);
    EXPECT_EQ(list.devices()[0].kind, "mouse");
    EXPECT_EQ(list.devices()[0].name.size(), limits::name);
    EXPECT_FALSE(list.devices()[0].internal);
    EXPECT_EQ(list.devices()[0].health, std::nullopt);

    peer->change(path, device, {{"Percentage", value("d", 79.0)}});
    until([&] { return list.devices()[0].percent == 79; });
    peer->send(peer->signal(upower_path, upower, "DeviceRemoved").add("o", path.c_str()));
    until([&] { return list.devices().size() == 1; });
    // Its later signals go nowhere.
    peer->change(path, device, {{"Percentage", value("d", 1.0)}});
    peer.reset();
    until([&] { return list.devices().empty(); });
}

TEST_F(BatteryTest, StopsWhenNobodyLooks) {
    start_upower();
    {
        const Source::Hold hold(battery);
        until([&] { return battery.available(); });
    }
    Reactor::stop_unused_services();
    settle();
    const auto calls = peer->calls.size();
    int runs = 0;
    peer->change(total, device, {{"Percentage", value("d", 3.0)}});
    settle();
    EXPECT_EQ(peer->calls.size(), calls);
    // The next reader starts it again, with nothing left from before.
    effects.add<Watch>(runs, [&] {
        if (runs == 1) {
            EXPECT_FALSE(battery.available());
        }
        battery.percent();
    });
    until([&] { return battery.percent() == 3; });
}

TEST_F(BatteryTest, StartsUPowerOnlyIfThereIsABattery) {
    if (Daemon::wants_broker()) {
        GTEST_SKIP() << "dbus-broker needs systemd to start programs";
    }
    const auto proof = add_lazy_service(upower);
    const auto add_supply = [&](const std::string &name, const char *type) {
        std::filesystem::create_directories(supplies + "/" + name);
        std::ofstream(supplies + "/" + name + "/type") << type << "\n";
    };
    // Once without the folder, and once with a charger alone.
    for (int i = 0; i < 2; ++i) {
        {
            const Source::Hold one(battery);
            const Source::Hold two(list);
            settle();
            wakeups(200ms);
        }
        Reactor::stop_unused_services();
        EXPECT_FALSE(std::filesystem::exists(proof));
        add_supply("AC", "Mains");
    }
    add_supply("BAT0", "Battery");
    for (Source *source : {static_cast<Source *>(&battery), static_cast<Source *>(&list)}) {
        const Source::Hold hold(*source);
        until([&] { return std::filesystem::exists(proof); });
        settle();
        std::filesystem::remove(proof);
        // It did not come up, and is not asked again.
        wakeups(300ms);
        EXPECT_FALSE(std::filesystem::exists(proof));
    }
    EXPECT_FALSE(battery.available());
}

} // namespace
} // namespace minnow
