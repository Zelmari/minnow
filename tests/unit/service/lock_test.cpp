#include "service/lock_module.hpp"

#include "base/files.hpp"
#include "base/session.hpp"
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
constexpr const char *session_path = "/org/freedesktop/login1/session/_37";

// logind and minnow-lock are both stand-ins. Nothing is locked here.
class LockTest : public BusTest {
  protected:
    LockTest() {
        folder = daemon.folder() + "/lock";
        std::filesystem::create_directory(folder);
        setenv("MINNOW_FAKE_LOCK", folder.c_str(), 1);
        setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
        setenv("WAYLAND_DISPLAY", "wayland-test", 1);
        setenv("DBUS_SESSION_BUS_ADDRESS", daemon.address().c_str(), 1);
        setenv("DBUS_SYSTEM_BUS_ADDRESS", daemon.address().c_str(), 1);
        unsetenv("XDG_SESSION_ID");
        options = {.program = MINNOW_FAKE_LOCK_PROGRAM,
                   .supported = [this] { return supported; },
                   .problem = [this](std::string_view text) { problems.emplace_back(text); }};
    }
    void SetUp() override { create(); }
    void TearDown() override {
        write("end", "");
        until([] { return !find_lock(); });
        lock.reset();
        BusTest::TearDown();
        unsetenv("DBUS_SYSTEM_BUS_ADDRESS");
        unsetenv("DBUS_SESSION_BUS_ADDRESS");
        unsetenv("WAYLAND_DISPLAY");
        EXPECT_EQ(problems, expected);
    }
    void create() { lock = make_lock_module(*loop, options); }

    void write(const std::string &name, const std::string &text) const {
        std::ofstream(folder + "/" + name) << text;
    }
    std::string file(const std::string &name) const {
        return read_file(folder + "/" + name).value_or("");
    }
    int starts() const { return static_cast<int>(std::ranges::count(file("starts"), '\n')); }

    // A program is there at once, long before it writes to the file.
    static std::string programs() {
        const auto own = std::to_string(getpid());
        return read_file("/proc/" + own + "/task/" + own + "/children").value_or("");
    }

    // Locks, and adds "locked" or the problem to the answers.
    void press() {
        lock->lock([this](std::optional<api::LockProblem> problem,
                          std::optional<std::string_view> message) {
            EXPECT_EQ(problem.has_value(), message.has_value());
            answers.push_back(problem);
            texts.emplace_back(message.value_or(""));
        });
    }
    void answered(std::size_t count) {
        until([&] { return answers.size() >= count; });
        ASSERT_EQ(answers.size(), count);
    }

    void start_login() {
        peer = std::make_unique<Peer>(*loop, daemon.address(), std::vector<std::string>{login});
        peer->on_call = [this](const Message &call) {
            if (call.member() == "Inhibit" && refuses_delays) {
                peer->refuse(call, "org.freedesktop.DBus.Error.AccessDenied", "Not for you");
                return true;
            }
            if (call.member() == "Inhibit") {
                std::string what, who, why, mode;
                auto reader = call.read();
                reader.read(what);
                reader.read(who);
                reader.read(why);
                reader.read(mode);
                EXPECT_EQ(what + " " + mode, "sleep delay");
                int ends[2];
                EXPECT_EQ(pipe2(ends, O_CLOEXEC | O_NONBLOCK), 0);
                delays.emplace_back(ends[0]);
                peer->send(Bus::answer(call).add("h", ends[1]));
                close(ends[1]);
                return true;
            }
            if (call.member() == "GetSession") {
                std::string name;
                call.read().read(name);
                sessions.push_back(name);
                if (name == "auto" || name == "7") {
                    peer->send(Bus::answer(call).add("o", session_path));
                } else {
                    peer->refuse(call, "org.freedesktop.login1.NoSuchSession", "No session");
                }
                return true;
            }
            return false;
        };
    }
    void sleep(bool begins) const {
        peer->send(peer->signal(login_path, manager, "PrepareForSleep").add("b", begins ? 1 : 0));
    }
    void ask(const char *what, const char *path = session_path) const {
        peer->send(peer->signal(path, "org.freedesktop.login1.Session", what));
    }
    static bool held(const Fd &fd) {
        char byte = 0;
        return read(fd.get(), &byte, 1) < 0 && errno == EAGAIN;
    }

    std::string folder;
    bool supported = true;
    bool refuses_delays = false;
    ScreenLock::Options options;
    std::vector<std::string> problems, expected, texts, sessions;
    std::vector<std::optional<api::LockProblem>> answers;
    std::vector<Fd> delays;
    std::unique_ptr<Peer> peer;
    std::unique_ptr<api::Lock> lock;
};

using enum api::LockProblem;

TEST_F(LockTest, LocksOnceHoweverOftenItIsPressed) {
    int runs = 0;
    std::vector<bool> seen;
    effects.add<Watch>(runs, [&] { seen.push_back(lock->locked()); });
    press();
    press();
    EXPECT_TRUE(answers.empty()) << "not during the call";
    answered(2);
    EXPECT_FALSE(answers[0] || answers[1]);
    EXPECT_TRUE(find_lock());
    press();
    EXPECT_EQ(answers.size(), 2U);
    answered(3);
    EXPECT_FALSE(answers[2]);
    EXPECT_EQ(file("starts"), "--ready-fd 1\n");
    until([&] { return seen.size() == 2; });
    write("end", "");
    until([&] { return seen.size() == 3; });
    EXPECT_EQ(seen, (std::vector{false, true, false}));
    // Again.
    std::filesystem::remove(folder + "/end");
    press();
    answered(4);
    EXPECT_EQ(starts(), 2);
}

// The desktop can be seen while the old one still cleans up.
TEST_F(LockTest, LocksAgainRightAfterTheEnd) {
    press();
    answered(1);
    write("linger", "");
    write("end", "");
    until([] { return !find_lock(); });
    press();
    settle();
    EXPECT_EQ(answers.size(), 1U) << "it is not locked";
    std::filesystem::remove(folder + "/end");
    std::filesystem::remove(folder + "/linger");
    answered(2);
    EXPECT_FALSE(answers[1]);
    EXPECT_TRUE(find_lock());
    EXPECT_EQ(starts(), 2);
}

// The compositor can end a lock, and then minnow-lock locks again.
TEST_F(LockTest, HearsOfALockThatCameBack) {
    options.patience = 200ms;
    create();
    press();
    answered(1);
    write("linger", "");
    write("end", "");
    until([] { return !find_lock(); });
    press();
    const auto back = announce_lock();
    answered(2);
    EXPECT_FALSE(answers[1]) << texts[1];
    std::filesystem::remove(folder + "/linger");
}

TEST_F(LockTest, SeesALockOfSomebodyElse) {
    int runs = 0;
    bool locked = false;
    effects.add<Watch>(runs, [&] { locked = lock->locked(); });
    EXPECT_FALSE(locked);
    auto other = announce_lock();
    until([&] { return locked; });
    press();
    answered(1);
    EXPECT_FALSE(answers[0]);
    EXPECT_EQ(starts(), 0);
    other.reset();
    until([&] { return !locked; });
    // Without anybody who reads it, it looks when it has to.
    effects.clear();
    other = announce_lock();
    press();
    answered(2);
    EXPECT_EQ(starts(), 0);
}

TEST_F(LockTest, SeesALockThatManyHaveAskedFor) {
    auto other = announce_lock();
    for (int i = 0; find_lock().end; ++i) {
        ASSERT_LT(i, 100'000);
    }
    int runs = 0;
    bool locked = false;
    effects.add<Watch>(runs, [&] { locked = lock->locked(); });
    EXPECT_TRUE(locked);
    press();
    answered(1);
    EXPECT_FALSE(answers[0]);
    EXPECT_EQ(starts(), 0);
    other.reset();
    until([&] { return !locked; });
}

// The next Minnow, after a crash or an update.
TEST_F(LockTest, StaysWhenMinnowEnds) {
    press();
    answered(1);
    lock.reset();
    for (int i = 0; i < 10; ++i) {
        loop->turn(20ms);
    }
    EXPECT_TRUE(find_lock());
    create();
    int runs = 0;
    bool locked = false;
    effects.add<Watch>(runs, [&] { locked = lock->locked(); });
    EXPECT_TRUE(locked);
    press();
    answered(2);
    EXPECT_FALSE(answers[1]);
    EXPECT_EQ(starts(), 1);
    write("end", "");
    until([&] { return !locked; });
}

TEST_F(LockTest, SaysWhyItDidNotWork) {
    write("mode", "refuse");
    press();
    answered(1);
    EXPECT_EQ(answers[0], refused);
    EXPECT_EQ(texts[0], "Somebody else has locked it");
    write("mode", "crash");
    press();
    answered(2);
    EXPECT_EQ(answers[1], failed);
    supported = false;
    EXPECT_FALSE(lock->available());
    press();
    answered(3);
    EXPECT_EQ(answers[2], unsupported);
    EXPECT_TRUE(texts[2].contains("ext_session_lock_manager_v1")) << texts[2];
    supported = true;
    EXPECT_TRUE(lock->available());
    options.program = "/nowhere/minnow-lock";
    create();
    EXPECT_FALSE(lock->available());
    press();
    answered(4);
    EXPECT_EQ(answers[3], missing);
    EXPECT_EQ(starts(), 2);
    // Nobody listens, so it goes to the log.
    lock->lock({});
    until([&] { return !problems.empty(); });
    expected = {texts[3]};
}

TEST_F(LockTest, DoesNotWaitForever) {
    write("mode", "hang");
    options.patience = 200ms;
    create();
    press();
    answered(1);
    EXPECT_EQ(answers[0], timed_out);
    // It may still get there, so there is no second one.
    press();
    answered(2);
    EXPECT_EQ(answers[1], timed_out);
    EXPECT_EQ(starts(), 1);
}

TEST_F(LockTest, TellsWhichConfigToUse) {
    options.config = "/some where/lock.lua";
    create();
    press();
    answered(1);
    EXPECT_EQ(file("starts"), "--ready-fd 1 --config /some where/lock.lua\n");
}

TEST_F(LockTest, HoldsBackSleepUntilTheDesktopIsHidden) {
    start_login();
    ASSERT_TRUE(lock->set_before_sleep(true));
    until([&] { return delays.size() == 1; });
    settle();
    EXPECT_TRUE(held(delays[0]));
    sleep(true);
    until([&] { return !held(delays[0]); });
    EXPECT_TRUE(find_lock()) << "it was let go too early";
    sleep(false);
    until([&] { return delays.size() == 2; });
    EXPECT_TRUE(held(delays[1]));
    // Asleep again while it is still locked.
    sleep(true);
    until([&] { return !held(delays[1]); });
    EXPECT_EQ(starts(), 1);
    sleep(false);
    until([&] { return delays.size() == 3; });
    ASSERT_TRUE(lock->set_before_sleep(false));
    until([&] { return !held(delays[2]); });
    const auto before = programs();
    sleep(true);
    settle();
    EXPECT_EQ(programs(), before);
}

TEST_F(LockTest, SleepsEvenIfItCannotLock) {
    write("mode", "refuse");
    start_login();
    ASSERT_TRUE(lock->set_before_sleep(true));
    until([&] { return delays.size() == 1; });
    settle();
    sleep(true);
    until([&] { return !held(delays[0]); });
    until([&] { return !problems.empty(); });
    expected = {"Minnow could not lock the screen before sleep: Somebody else has locked it"};
}

// The user relies on it.
TEST_F(LockTest, SaysThatSleepWillNotWait) {
    ASSERT_TRUE(lock->set_before_sleep(true));
    ASSERT_TRUE(lock->set_lock_on_request(true));
    until([&] { return problems.size() == 2; });
    std::ranges::sort(problems);
    start_login();
    refuses_delays = true;
    until([&] { return problems.size() == 3; });
    expected = {"Nobody can ask to lock the screen: logind is not running",
                "The computer may sleep before the screen is locked: logind is not running",
                "The computer may sleep before the screen is locked: Not for you"};
}

TEST_F(LockTest, LetsGoWhenTheComputerIsAwakeAgain) {
    write("mode", "hang");
    start_login();
    ASSERT_TRUE(lock->set_before_sleep(true));
    until([&] { return delays.size() == 1; });
    settle();
    sleep(true);
    until([&] { return starts() == 1; });
    settle();
    EXPECT_TRUE(held(delays[0]));
    sleep(false); // logind has not waited any longer
    until([&] { return delays.size() == 2; });
    settle();
    EXPECT_FALSE(held(delays[0]));
    EXPECT_TRUE(held(delays[1]));
}

TEST_F(LockTest, FollowsRequestsOnlyIfItShould) {
    start_login();
    settle();
    EXPECT_TRUE(sessions.empty());
    ASSERT_TRUE(lock->set_lock_on_request(true));
    until([&] { return sessions.size() == 1; });
    settle();
    const auto before = programs();
    ask("Lock", "/org/freedesktop/login1/session/_38"); // somebody else
    settle();
    EXPECT_EQ(programs(), before);
    ask("Lock");
    until([] { return static_cast<bool>(find_lock()); });
    EXPECT_EQ(file("starts"), "--ready-fd 1\n");
    ask("Unlock");
    settle();
    // Switching it on now does not open a screen that was locked without it.
    ASSERT_TRUE(lock->set_unlock_on_request(true));
    ask("Unlock");
    settle();
    loop->turn(50ms);
    EXPECT_TRUE(find_lock());
    EXPECT_FALSE(std::filesystem::exists(folder + "/unlocked"));
    ASSERT_TRUE(lock->set_lock_on_request(false));
    ASSERT_TRUE(lock->set_unlock_on_request(false));
}

TEST_F(LockTest, UnlocksOnRequestIfTheConfigWantsThat) {
    start_login();
    ASSERT_TRUE(lock->set_unlock_on_request(true));
    until([&] { return sessions.size() == 1; });
    settle();
    const auto before = programs();
    ask("Lock");
    settle();
    EXPECT_EQ(programs(), before);
    press();
    answered(1);
    EXPECT_EQ(file("starts"), "--ready-fd 1 --unlock-fd 0\n");
    ask("Unlock");
    until([] { return !find_lock(); });
    until([&] { return std::filesystem::exists(folder + "/unlocked"); });
    // Switched off while it is locked.
    press();
    answered(2);
    ASSERT_TRUE(lock->set_lock_on_request(true)); // it still listens
    ASSERT_TRUE(lock->set_unlock_on_request(false));
    ask("Unlock");
    settle();
    loop->turn(50ms);
    EXPECT_TRUE(find_lock());
}

TEST_F(LockTest, FindsItsSession) {
    start_login();
    setenv("XDG_SESSION_ID", "7", 1);
    ASSERT_TRUE(lock->set_lock_on_request(true));
    until([&] { return sessions.size() == 1; });
    peer.reset();
    // Another logind, and the variable is outdated.
    setenv("XDG_SESSION_ID", "12", 1);
    settle();
    start_login();
    until([&] { return sessions.size() == 3; });
    settle();
    EXPECT_EQ(sessions, (std::vector<std::string>{"7", "12", "auto"}));
    ask("Lock");
    until([&] { return starts() == 1; });
    unsetenv("XDG_SESSION_ID");
}

} // namespace
} // namespace minnow
