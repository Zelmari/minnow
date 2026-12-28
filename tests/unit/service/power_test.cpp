#include "service/power.hpp"

#include "fake_bus.hpp"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <optional>

namespace minnow {
namespace {

using namespace test;

constexpr const char *login = "org.freedesktop.login1";
constexpr const char *login_path = "/org/freedesktop/login1";
constexpr const char *manager = "org.freedesktop.login1.Manager";
constexpr const char *profiles_name = "org.freedesktop.UPower.PowerProfiles";
constexpr const char *profiles_path = "/org/freedesktop/UPower/PowerProfiles";

class PowerTest : public BusTest {
  protected:
    void start_login() {
        peer = std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{login});
        peer->objects[login_path][manager] = {{"LidClosed", value("b", 0)}};
        peer->on_call = [this](const Message &call) {
            const std::string member(call.member());
            if (member.starts_with("Can")) {
                peer->send(Bus::answer(call).add("s", answers[member].c_str()));
            } else if (member == "Inhibit") {
                int ends[2];
                EXPECT_EQ(pipe2(ends, O_CLOEXEC | O_NONBLOCK), 0);
                delays.emplace_back(ends[0]);
                peer->send(Bus::answer(call).add("h", ends[1]));
                close(ends[1]);
            } else if (member == "Suspend" && refuse) {
                peer->refuse(call, "org.freedesktop.DBus.Error.InteractiveAuthorizationRequired",
                             "Interactive authentication required.");
            } else if (member == "Suspend" || member == "TerminateSession") {
                EXPECT_GT(sd_bus_message_get_allow_interactive_authorization(call.get()), 0);
                peer->answer(call);
            } else {
                return false;
            }
            return true;
        };
    }
    void prepare_for_sleep(bool begins) {
        peer->send(peer->signal(login_path, manager, "PrepareForSleep").add("b", begins ? 1 : 0));
    }
    // Whether somebody still holds the other end.
    static bool held(const Fd &fd) {
        char byte = 0;
        return read(fd.get(), &byte, 1) < 0 && errno == EAGAIN;
    }

    std::map<std::string, std::string> answers = {{"CanSuspend", "yes"},
                                                  {"CanHibernate", "na"},
                                                  {"CanReboot", "challenge"},
                                                  {"CanPowerOff", "inhibitor-blocked"}};
    bool refuse = false;
    std::vector<Fd> delays;
    std::unique_ptr<Peer> peer;
    Power power{bus};
};

TEST_F(PowerTest, KnowsWhatIsAllowed) {
    start_login();
    const Source::Hold hold(power);
    EXPECT_EQ(power.allowed(PowerAction::suspend), Permission::no);
    until([&] { return power.allowed(PowerAction::reboot) == Permission::password; });
    EXPECT_EQ(power.allowed(PowerAction::suspend), Permission::yes);
    EXPECT_EQ(power.allowed(PowerAction::hibernate), Permission::no);
    settle();
    EXPECT_EQ(power.allowed(PowerAction::shut_down), Permission::no);

    // It asks again after sleeping.
    answers["CanHibernate"] = "yes";
    prepare_for_sleep(true);
    prepare_for_sleep(false);
    until([&] { return power.allowed(PowerAction::hibernate) == Permission::yes; });

    peer->change(login_path, manager, {{"LidClosed", value("b", 1)}});
    until([&] { return power.lid_closed(); });
    peer.reset();
    until([&] { return !power.lid_closed(); });
    EXPECT_EQ(power.allowed(PowerAction::suspend), Permission::no);
}

TEST_F(PowerTest, ActsAndReportsTheResult) {
    std::vector<std::string> results;
    const auto note = [&](std::expected<void, BusError> result) {
        results.push_back(result ? "done" : result.error().name);
    };
    power.run(PowerAction::suspend, note);
    until([&] { return results.size() == 1; });
    EXPECT_NE(results[0], "done");
    start_login();
    power.run(PowerAction::suspend, note);
    until([&] { return results.size() == 2; });
    EXPECT_EQ(results[1], "done");
    refuse = true;
    power.run(PowerAction::suspend, note);
    power.log_out(note);
    until([&] { return results.size() == 4; });
    EXPECT_EQ(results[2], "org.freedesktop.DBus.Error.InteractiveAuthorizationRequired");
    EXPECT_EQ(results[3], "done");
    // Nobody has to listen.
    power.run(PowerAction::suspend, nullptr);
    until([&] { return peer->calls.size() >= 4; });
    settle();
    EXPECT_EQ(peer->calls.size(), 4U);
}

TEST_F(PowerTest, HoldsSleepBackUntilReady) {
    start_login();
    SleepWatch::Delay kept;
    std::string log;
    auto watch = std::make_unique<SleepWatch>(
        bus,
        [&](SleepWatch::Delay delay) {
            log += delay ? "before " : "unheld ";
            kept = std::move(delay);
        },
        [&] { log += "after "; });
    until([&] { return delays.size() == 1; });
    settle();
    EXPECT_TRUE(held(delays[0]));
    prepare_for_sleep(true);
    until([&] { return kept != nullptr; });
    settle();
    EXPECT_TRUE(held(delays[0]));
    kept.reset();
    EXPECT_FALSE(held(delays[0]));
    // A new one for the next time.
    prepare_for_sleep(false);
    until([&] { return delays.size() == 2; });
    settle();
    EXPECT_TRUE(held(delays[1]));
    EXPECT_EQ(log, "before after ");

    // logind restarts.
    peer.reset();
    until([&] { return !held(delays[1]); });
    start_login();
    until([&] { return delays.size() == 3; });
    settle();
    EXPECT_TRUE(held(delays[2]));
    watch.reset();
    EXPECT_FALSE(held(delays[2]));
}

class ProfilesTest : public BusTest {
  protected:
    void start_service() {
        peer = std::make_unique<Peer>(*loop, daemon.address(),
                                      std::vector<std::string>{profiles_name});
        const Value list = [](sd_bus_message *message) {
            sd_bus_message_append(message, "v", "aa{sv}", 4, 2, "Driver", "s", "x", "Profile", "s",
                                  "power-saver", 1, "Profile", "s", "balanced", 1, "Profile", "u",
                                  5U, 1, "Profile", "s", "turbo");
        };
        peer->objects[profiles_path][profiles_name] = {{"ActiveProfile", value("s", "balanced")},
                                                       {"PerformanceDegraded", value("s", "")},
                                                       {"Profiles", list}};
    }
    std::unique_ptr<Peer> peer;
    PowerProfiles profiles{bus};
};

TEST_F(ProfilesTest, ShowsAndChangesTheProfile) {
    const Source::Hold hold(profiles);
    settle();
    EXPECT_FALSE(profiles.available());
    start_service();
    until([&] { return profiles.available(); });
    EXPECT_EQ(profiles.active(), "balanced");
    // One strange entry does not spoil the others.
    EXPECT_EQ(profiles.profiles(), (std::vector<std::string>{"power-saver", "balanced", "turbo"}));
    std::optional<bool> worked;
    const auto done = [&](const std::expected<void, BusError> &result) {
        worked = result.has_value();
    };
    profiles.choose("turbo", done);
    EXPECT_EQ(profiles.active(), "balanced");
    until([&] { return profiles.active() == "turbo" && worked; });
    EXPECT_EQ(worked, true);

    // A refused change never shows.
    peer->writable = false;
    worked.reset();
    profiles.choose("balanced", done);
    until([&] { return worked.has_value(); });
    EXPECT_EQ(worked, false);
    EXPECT_EQ(profiles.active(), "turbo");

    peer->change(profiles_path, profiles_name,
                 {{"PerformanceDegraded", value("s", "lap-detected")}});
    until([&] { return profiles.slowed() == "lap-detected"; });
    peer.reset();
    until([&] { return !profiles.available(); });
    EXPECT_TRUE(profiles.profiles().empty());
}

TEST_F(ProfilesTest, StartsTheServiceOnlyToChangeTheProfile) {
    if (Daemon::wants_broker()) {
        GTEST_SKIP() << "dbus-broker needs systemd to start programs";
    }
    const auto proof = add_lazy_service(profiles_name);
    const Source::Hold hold(profiles);
    settle();
    wakeups(200ms);
    EXPECT_FALSE(profiles.available());
    EXPECT_FALSE(std::filesystem::exists(proof));
    profiles.choose("balanced", nullptr);
    until([&] { return std::filesystem::exists(proof); });
}

} // namespace
} // namespace minnow
