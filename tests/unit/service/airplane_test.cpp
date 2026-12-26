#include "service/airplane.hpp"

#include "fake_bus.hpp"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <linux/rfkill.h>
#include <sys/stat.h>

namespace minnow {
namespace {

using namespace test;

class AirplaneTest : public BusTest {
  protected:
    void SetUp() override {
        folder = testing::TempDir() + "/airplane-" + std::to_string(getpid());
        std::filesystem::create_directory(folder);
        ASSERT_EQ(mkfifo((folder + "/device").c_str(), 0600), 0);
        device.reset(open((folder + "/device").c_str(), O_RDWR | O_CLOEXEC));
        std::ofstream(folder + "/command")
            << "#!/bin/sh\necho \"$*\" >> " << folder
            << "/log\n[ $1 = block ] || { echo refused >&2; exit 1; }\n";
        std::filesystem::permissions(folder + "/command", std::filesystem::perms::owner_all);
    }
    ~AirplaneTest() override { std::filesystem::remove_all(folder); }
    void send(std::uint32_t id, std::uint8_t type, std::uint8_t operation, bool soft,
              bool hard = false) const {
        const rfkill_event event{id, type, operation, soft, hard};
        ASSERT_EQ(write(device.get(), &event, sizeof(event)), ssize_t{sizeof(event)});
    }
    std::string folder;
    Fd device;
    Commands commands{*loop};
};

TEST_F(AirplaneTest, FollowsTheRadios) {
    Airplane airplane(*loop, commands, {folder + "/device", folder + "/command"});
    send(0, RFKILL_TYPE_WLAN, RFKILL_OP_ADD, true);
    send(1, RFKILL_TYPE_BLUETOOTH, RFKILL_OP_ADD, false);
    send(2, RFKILL_TYPE_GPS, RFKILL_OP_ADD, false);
    const Source::Hold hold(airplane);
    // Known at once.
    EXPECT_TRUE(airplane.available());
    EXPECT_FALSE(airplane.enabled());
    send(1, RFKILL_TYPE_BLUETOOTH, RFKILL_OP_CHANGE, false, true);
    until([&] { return airplane.enabled(); });
    send(0, RFKILL_TYPE_WLAN, RFKILL_OP_CHANGE, false);
    until([&] { return !airplane.enabled(); });
    send(0, RFKILL_TYPE_WLAN, RFKILL_OP_DEL, false);
    until([&] { return airplane.enabled(); });
    send(1, RFKILL_TYPE_BLUETOOTH, RFKILL_OP_DEL, false);
    until([&] { return !airplane.available(); });
    EXPECT_FALSE(airplane.enabled());
}

TEST_F(AirplaneTest, TurnsRadiosOff) {
    Airplane airplane(*loop, commands, {folder + "/nothing", folder + "/command"});
    const Source::Hold hold(airplane);
    EXPECT_FALSE(airplane.available());
    std::vector<std::string> results;
    const auto note = [&](const Result<void> &result) {
        results.push_back(result ? "ok" : result.error().message);
    };
    airplane.enable(true, note);
    until([&] { return results.size() == 1; });
    airplane.enable(false, note);
    until([&] { return results.size() == 2; });
    EXPECT_EQ(results[0], "ok");
    EXPECT_TRUE(results[1].starts_with("Could not change airplane mode: refused")) << results[1];
    std::string log;
    std::getline(std::ifstream(folder + "/log"), log, '\0');
    EXPECT_EQ(log, "block all\nunblock all\n");
}

} // namespace
} // namespace minnow
