#include "service/brightness.hpp"

#include "fake_bus.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sys/socket.h>

namespace minnow {
namespace {

using namespace test;
namespace fs = std::filesystem;

// What udev writes for the kinds of devices, from a separate implementation.
constexpr std::uint32_t backlight_hash = 0xc370b302;
constexpr std::uint32_t leds_hash = 0x2903c6c3;
constexpr std::uint32_t other_hash = 0x12345678;

class BrightnessTest : public BusTest {
  protected:
    BrightnessTest() {
        std::string name = fs::temp_directory_path() / "minnow-sys-XXXXXX";
        sys = mkdtemp(name.data());
        std::array<int, 2> ends{};
        EXPECT_EQ(socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, ends.data()),
                  0);
        udev.reset(ends[0]);
        brightness = std::make_unique<Brightness>(*loop, bus, sys, Fd(ends[1]));
        brightness->on_problem = [this](const Error &error) { problems.push_back(error.message); };
    }
    ~BrightnessTest() override {
        brightness.reset();
        fs::remove_all(sys);
    }

    void put(const std::string &file, const std::string &text) const {
        fs::create_directories(fs::path(sys + "/class/" + file).parent_path());
        std::ofstream(sys + "/class/" + file) << text << '\n';
    }
    std::string get(const std::string &file) const {
        std::string text;
        std::ifstream(sys + "/class/" + file) >> text;
        return text;
    }
    void add(const std::string &device, int value, int most, const std::string &type = "") const {
        put(device + "/brightness", std::to_string(value));
        put(device + "/max_brightness", std::to_string(most));
        if (!type.empty()) {
            put(device + "/type", type);
        }
    }
    // Says that a device changed, as udev does.
    void announce(std::uint32_t kind, std::uint32_t magic = 0xfeedcafe) const {
        std::array<char, 64> message{"libudev"};
        const auto number = [&](std::size_t at, std::uint32_t value) {
            value = htobe32(value);
            std::memcpy(message.data() + at, &value, sizeof(value));
        };
        number(8, magic);
        number(24, kind);
        EXPECT_EQ(send(udev.get(), message.data(), message.size(), 0),
                  static_cast<ssize_t>(message.size()));
    }
    // logind writes to the fake folder.
    void start_login() {
        peer = std::make_unique<Peer>(*loop, daemon.address(),
                                      std::vector<std::string>{"org.freedesktop.login1"});
        peer->on_call = [this](const Message &call) {
            if (call.member() != "SetBrightness" ||
                call.path() != "/org/freedesktop/login1/session/auto") {
                return false;
            }
            auto reader = call.read();
            std::string kind, name;
            std::uint32_t value = 0;
            EXPECT_TRUE(reader.read(kind) && reader.read(name) && reader.read(value));
            if (refuse) {
                peer->refuse(call, SD_BUS_ERROR_ACCESS_DENIED, "Not your session");
                return true;
            }
            asked.push_back(value);
            put(kind + "/" + name + "/brightness", std::to_string(value));
            if (hold_answers) {
                held.push_back(call);
            } else {
                peer->answer(call);
            }
            return true;
        };
    }

    std::string sys;
    Fd udev;
    std::unique_ptr<Peer> peer;
    std::vector<std::uint32_t> asked;
    std::vector<std::string> problems;
    std::vector<Message> held;
    bool hold_answers = false;
    bool refuse = false;
    std::unique_ptr<Brightness> brightness;
};

TEST_F(BrightnessTest, ShowsTheBestWayFirst) {
    add("backlight/acpi_video0", 5, 10, "firmware");
    add("backlight/amdgpu_bl1", 100, 400, "raw");
    fs::create_symlink("../../card1-eDP-1", sys + "/class/backlight/amdgpu_bl1/device");
    add("backlight/broken", 1, 0, "firmware");
    add("leds/input3::capslock", 1, 1);
    add("leds/tpacpi::kbd_backlight", 1, 2);
    EXPECT_EQ(brightness->monitor(), 50);
    EXPECT_EQ(brightness->keyboard(), 50);
    const std::vector<Light> expected = {
        {.name = "acpi_video0", .percent = 50},
        {.name = "amdgpu_bl1", .monitor = "eDP-1", .percent = 25},
        {.name = "tpacpi::kbd_backlight", .keyboard = true, .percent = 50},
    };
    EXPECT_EQ(brightness->lights(), expected);
}

TEST_F(BrightnessTest, FollowsChangesFromOutside) {
    add("backlight/intel_backlight", 480, 960, "raw");
    int runs = 0;
    std::optional<int> shown;
    effects.add<Watch>(runs, [&] { shown = brightness->monitor(); });
    until([&] { return shown == 50; });

    add("backlight/intel_backlight", 96, 960);
    announce(backlight_hash);
    until([&] { return shown == 10; });
    EXPECT_EQ(runs, 2);

    // Others do not even wake Minnow up, and nobody can pretend to be udev.
    announce(other_hash);
    announce(backlight_hash, 1);
    EXPECT_EQ(wakeups(50ms), 0);

    // A keyboard appears, and the monitor goes away.
    std::optional<int> keyboard;
    int keyboard_runs = 0;
    effects.add<Watch>(keyboard_runs, [&] { keyboard = brightness->keyboard(); });
    add("leds/asus::kbd_backlight", 3, 3);
    announce(leds_hash);
    until([&] { return keyboard == 100; });
    fs::remove_all(sys + "/class/backlight/intel_backlight");
    announce(backlight_hash);
    until([&] { return !shown.has_value(); });
}

TEST_F(BrightnessTest, AsksLogind) {
    start_login();
    add("backlight/intel_backlight", 480, 960, "raw");
    add("leds/tpacpi::kbd_backlight", 0, 2);
    const Source::Hold hold(*brightness);
    ASSERT_TRUE(brightness->set_monitor(25));
    // Shown at once.
    EXPECT_EQ(brightness->monitor(), 25);
    until([&] { return get("backlight/intel_backlight/brightness") == "240"; });

    // Never dark, but a keyboard can be off.
    ASSERT_TRUE(brightness->set_monitor(0));
    until([&] { return get("backlight/intel_backlight/brightness") == "1"; });
    EXPECT_EQ(brightness->monitor(), 0);
    ASSERT_TRUE(brightness->set_keyboard(100, "tpacpi::kbd_backlight"));
    until([&] { return get("leds/tpacpi::kbd_backlight/brightness") == "2"; });
    ASSERT_TRUE(brightness->set_keyboard(0));
    until([&] { return get("leds/tpacpi::kbd_backlight/brightness") == "0"; });

    // A small step still moves a keyboard with few steps.
    ASSERT_TRUE(brightness->change_keyboard(5));
    EXPECT_EQ(brightness->keyboard(), 50);
    ASSERT_TRUE(brightness->change_keyboard(-5));
    EXPECT_EQ(brightness->keyboard(), 0);
    ASSERT_TRUE(brightness->change_keyboard(-5));
    ASSERT_TRUE(brightness->change_monitor(-5));
    EXPECT_EQ(brightness->monitor(), 0);
    ASSERT_TRUE(brightness->change_monitor(500));
    EXPECT_EQ(brightness->monitor(), 100);
    settle();
    EXPECT_EQ(get("backlight/intel_backlight/brightness"), "960");
    EXPECT_TRUE(problems.empty());
}

TEST_F(BrightnessTest, SendsOnlyTheNewestValue) {
    start_login();
    hold_answers = true;
    add("backlight/intel_backlight", 100, 100, "raw");
    const Source::Hold hold(*brightness);
    for (int i = 99; i >= 20; --i) {
        ASSERT_TRUE(brightness->set_monitor(i));
    }
    until([&] { return !held.empty(); });
    // A report about the first value does not move the slider back.
    announce(backlight_hash);
    settle();
    EXPECT_EQ(brightness->monitor(), 20);
    hold_answers = false;
    peer->answer(held[0]);
    until([&] { return get("backlight/intel_backlight/brightness") == "20"; });
    settle();
    EXPECT_EQ(asked, (std::vector<std::uint32_t>{99, 20}));
    EXPECT_EQ(brightness->monitor(), 20);
}

TEST_F(BrightnessTest, WritesItselfWithoutLogind) {
    add("backlight/intel_backlight", 50, 100, "raw");
    // Nobody reads it.
    ASSERT_TRUE(brightness->set_monitor(70));
    until([&] { return get("backlight/intel_backlight/brightness") == "70"; });
    EXPECT_TRUE(problems.empty());
}

TEST_F(BrightnessTest, SaysWhatFails) {
    EXPECT_FALSE(brightness->set_monitor(50));
    EXPECT_FALSE(brightness->set_keyboard(50));
    start_login();
    refuse = true;
    add("backlight/intel_backlight", 50, 100, "raw");
    announce(backlight_hash);
    const Source::Hold hold(*brightness);
    until([&] { return brightness->monitor() == 50; });
    EXPECT_FALSE(brightness->set_monitor(50, "other"));
    EXPECT_FALSE(brightness->set_monitor(std::nan("")));
    EXPECT_FALSE(brightness->set_monitor(HUGE_VAL));

    fs::remove(sys + "/class/backlight/intel_backlight/brightness");
    fs::create_directory(sys + "/class/backlight/intel_backlight/brightness");
    ASSERT_TRUE(brightness->set_monitor(70));
    until([&] { return !problems.empty(); });
    EXPECT_EQ(problems[0], "Could not change the light of intel_backlight: Not your session");
}

TEST_F(BrightnessTest, SurvivesTheDeviceGoingAway) {
    start_login();
    hold_answers = true;
    add("backlight/intel_backlight", 50, 100, "raw");
    ASSERT_TRUE(brightness->set_monitor(70));
    until([&] { return !held.empty(); });
    fs::remove_all(sys + "/class/backlight");
    announce(backlight_hash);
    until([&] { return brightness->lights().empty(); });
    peer->answer(held[0]);
    settle();
    EXPECT_FALSE(brightness->set_monitor(50));

    // Nothing keeps it running: it looks again when someone reads it.
    settle();
    Reactor::stop_unused_services();
    add("backlight/intel_backlight", 50, 100, "raw");
    EXPECT_EQ(brightness->monitor(), 50);
}

TEST_F(BrightnessTest, NoticesAnotherLightWithTheSameName) {
    start_login();
    add("backlight/amdgpu_bl0", 128, 255, "raw");
    add("leds/kbd_backlight", 1, 2);
    const Source::Hold hold(*brightness);
    EXPECT_EQ(brightness->monitor(), 50);
    // Another driver takes over, before anybody hears of it.
    fs::remove_all(sys + "/class/backlight/amdgpu_bl0");
    add("backlight/amdgpu_bl0", 16384, 65535, "raw");
    announce(backlight_hash);
    until([&] { return brightness->monitor() == 25; });
    ASSERT_TRUE(brightness->set_monitor(100));
    until([&] { return get("backlight/amdgpu_bl0/brightness") == "65535"; });
    EXPECT_EQ(brightness->keyboard(), 50);
}

TEST_F(BrightnessTest, SurvivesNonsense) {
    put("backlight/a/brightness", "many");
    put("backlight/a/max_brightness", "100");
    put("backlight/b/brightness", "4294967295");
    put("backlight/b/max_brightness", "1");
    put("backlight/c/max_brightness", "-5");
    put("backlight/d/max_brightness", "99999999999999");
    const Source::Hold hold(*brightness);
    const std::vector<Light> expected = {{.name = "a", .percent = 0},
                                         {.name = "b", .percent = 100}};
    EXPECT_EQ(brightness->lights(), expected);
}

// The real socket of this computer, which only ever receives.
TEST_F(BrightnessTest, ListensToUdev) {
    int calls = 0;
    const auto events = DeviceEvents::listen(*loop, {"backlight"}, [&] { ++calls; });
    ASSERT_TRUE(events) << events.error().message;
    EXPECT_EQ(wakeups(20ms), 0);
    EXPECT_EQ(calls, 0);
}

} // namespace
} // namespace minnow
