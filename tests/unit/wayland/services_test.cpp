#include "ext-data-control-v1-server.h"
#include "ext-idle-notify-v1-server.h"
#include "ext-session-lock-v1-server.h"
#include "fixture.hpp"
#include "wayland/activation.hpp"
#include "wayland/clipboard.hpp"
#include "wayland/idle.hpp"
#include "wayland/keep_awake.hpp"
#include "wayland/monitor_power.hpp"
#include "wayland/session_lock.hpp"
#include "wlr-data-control-unstable-v1-server.h"
#include "wlr-output-power-management-unstable-v1-server.h"

#include "base/limits.hpp"

#include <algorithm>
#include <array>
#include <fcntl.h>
#include <ranges>
#include <unistd.h>

namespace minnow::wayland {
namespace {

// The lock screen

class SessionLockTest : public WaylandTest {
  protected:
    std::unique_ptr<SessionLock> request() {
        auto lock = SessionLock::request(*connection,
                                         {.locked = [this] { log.emplace_back("locked"); },
                                          .finished = [this] { log.emplace_back("finished"); }});
        EXPECT_TRUE(lock) << lock.error().message;
        return std::move(*lock);
    }
    void confirm() {
        settle();
        compositor->lock.locked = true;
        ext_session_lock_v1_send_locked(compositor->lock.resource);
        settle();
    }
    std::vector<std::string> log;
};

TEST_F(SessionLockTest, CoversEachMonitorAndUnlocks) {
    auto &second = compositor->add_output(
        {.compositor = *compositor, .name = "TEST-2", .mode = {800, 600}, .scale = 240});
    settle();
    auto lock = request();
    Owner first_owner, second_owner;
    LockWindow first(*lock, "TEST-1", first_owner);
    auto other = std::make_unique<LockWindow>(*lock, "TEST-2", second_owner);
    first_owner.window = &first;
    second_owner.window = other.get();
    EXPECT_TRUE(first.show());
    EXPECT_TRUE(other->show());
    settle();
    ASSERT_EQ(compositor->window_count(), 2U);
    EXPECT_EQ(compositor->window(0)->size(), (Size{1920, 1080}));
    EXPECT_EQ(compositor->window(1)->size(), (Size{400, 300}));
    EXPECT_EQ(compositor->window(1)->pixels, (Size{800, 600}));
    EXPECT_FALSE(lock->locked());
    confirm();
    EXPECT_TRUE(lock->locked());
    EXPECT_EQ(log, (std::vector<std::string>{"locked"}));
    // A monitor goes and comes back while it is locked.
    compositor->remove_output(second);
    settle();
    EXPECT_EQ(second_owner.closes, 1);
    EXPECT_FALSE(other->show());
    compositor->add_output({.compositor = *compositor, .name = "TEST-2", .mode = {640, 480}});
    settle();
    EXPECT_TRUE(other->show());
    settle();
    EXPECT_EQ(compositor->window(1)->size(), (Size{640, 480}));
    // A different size while it is on the screen.
    compositor->window(1)->configure({320, 240});
    settle();
    expect_picture(*compositor->window(1), second_owner);

    bool done = false;
    lock->unlock([&] { done = true; });
    EXPECT_FALSE(done) << "the compositor cannot have heard of it yet";
    until([&] { return done; });
    EXPECT_TRUE(compositor->lock.unlocked);
    EXPECT_FALSE(first.visible());
    settle();
    EXPECT_EQ(compositor->surfaces.size(), 0U);
    EXPECT_FALSE(first.show());
}

// The compositor would end the connection, and the session would stay locked.
TEST_F(SessionLockTest, LockWindowsRefusePopups) {
    auto lock = request();
    Owner owner, menu_owner;
    LockWindow window(*lock, "TEST-1", owner);
    owner.window = &window;
    EXPECT_TRUE(window.show());
    settle();
    Popup menu(window, menu_owner, {.size = {100, 80}, .anchor = {0, 0, 10, 10}});
    menu_owner.window = &menu;
    const auto shown = menu.show();
    ASSERT_FALSE(shown);
    EXPECT_EQ(shown.error().message, "A window of the lock screen cannot have popups");
    settle();
    EXPECT_FALSE(lost);
    EXPECT_TRUE(window.visible());
}

TEST_F(SessionLockTest, IsRefused) {
    compositor->allow_lock = false;
    auto lock = request();
    Owner owner;
    LockWindow window(*lock, "TEST-1", owner);
    owner.window = &window;
    EXPECT_TRUE(window.show());
    settle();
    EXPECT_EQ(log, (std::vector<std::string>{"finished"}));
    EXPECT_FALSE(window.visible());
    EXPECT_FALSE(lock->locked());
    EXPECT_FALSE(window.show());
    settle();
    EXPECT_EQ(compositor->surfaces.size(), 0U);
}

TEST_F(SessionLockTest, UnlocksEvenIfTheLockIsNotConfirmedYet) {
    // The compositor confirms at the same moment.
    auto lock = request();
    settle();
    bool done = false;
    lock->unlock([&] { done = true; });
    settle();
    EXPECT_FALSE(done);
    confirm();
    until([&] { return done; });
    EXPECT_TRUE(compositor->lock.unlocked);
    // Or it refuses.
    compositor->allow_lock = false;
    done = false;
    lock = request();
    lock->unlock([&] { done = true; });
    until([&] { return done; });
    EXPECT_TRUE(compositor->lock.taken_back);
    EXPECT_EQ(log, std::vector<std::string>());
    // Or nobody waits for the answer.
    compositor->allow_lock = true;
    lock = request();
    lock.reset();
    settle();
    EXPECT_EQ(compositor->lock.resource, nullptr);
    EXPECT_FALSE(lost);
}

TEST_F(SessionLockTest, StaysLockedWithoutUnlock) {
    auto lock = request();
    confirm();
    lock.reset();
    settle();
    EXPECT_TRUE(compositor->lock.locked);
    EXPECT_NE(compositor->lock.resource, nullptr);
    EXPECT_FALSE(lost);
}

TEST_F(SessionLockTest, IsFinishedByTheCompositorLater) {
    auto lock = request();
    confirm();
    ext_session_lock_v1_send_finished(compositor->lock.resource);
    settle();
    EXPECT_EQ(log, (std::vector<std::string>{"locked", "finished"}));
    EXPECT_TRUE(compositor->lock.unlocked);
}

TEST_F(SessionLockTest, NeedsTheProtocol) {
    start({.without = {"ext_session_lock_manager_v1"}});
    const auto lock = SessionLock::request(*connection, {});
    ASSERT_FALSE(lock);
    EXPECT_NE(lock.error().message.find("ext_session_lock_manager_v1"), std::string::npos);
}

// Idle

class IdleTest : public WaylandTest {};

TEST_F(IdleTest, TellsWhenNobodyIsThere) {
    std::vector<bool> changes;
    auto watch = IdleWatch::create(*connection, {.after = 5min},
                                   [&](bool idle) { changes.push_back(idle); });
    ASSERT_TRUE(watch);
    auto second =
        IdleWatch::create(*connection, {.after = 90s, .ignore_inhibitors = true}, [](bool) {});
    settle();
    ASSERT_EQ(compositor->idles.size(), 2U);
    EXPECT_EQ(compositor->idles[0]->timeout, 300000U);
    EXPECT_FALSE(compositor->idles[0]->input_only);
    EXPECT_TRUE(compositor->idles[1]->input_only);
    ext_idle_notification_v1_send_idled(compositor->idles[0]->resource);
    settle();
    EXPECT_TRUE((*watch)->idle());
    ext_idle_notification_v1_send_resumed(compositor->idles[0]->resource);
    settle();
    EXPECT_EQ(changes, (std::vector<bool>{true, false}));
    second->reset();
    settle();
    EXPECT_EQ(compositor->idles.size(), 1U);
}

TEST_F(IdleTest, MayBeDestroyedInItsCallback) {
    std::unique_ptr<IdleWatch> watch;
    watch =
        std::move(*IdleWatch::create(*connection, {.after = 1min}, [&](bool) { watch.reset(); }));
    settle();
    ext_idle_notification_v1_send_idled(compositor->idles.at(0)->resource);
    settle();
    EXPECT_EQ(watch, nullptr);
    EXPECT_TRUE(compositor->idles.empty());
}

TEST_F(IdleTest, NeedsTheProtocolAndASeat) {
    start({.without = {"ext_idle_notifier_v1"}});
    EXPECT_FALSE(IdleWatch::create(*connection, {.after = 1min}, [](bool) {}));
    start({.seat = false});
    EXPECT_FALSE(IdleWatch::create(*connection, {.after = 1min}, [](bool) {}));
}

class KeepAwakeTest : public WaylandTest {};

TEST_F(KeepAwakeTest, CountsOnlyWhileItExists) {
    auto awake = KeepAwake::create(*connection);
    ASSERT_TRUE(awake) << awake.error().message;
    until([&] { return compositor->window_count() == 1 && compositor->window()->mapped; });
    settle();
    auto &window = *compositor->window();
    EXPECT_EQ(compositor->inhibitors, std::vector{&window});
    // Nobody can see or touch it.
    EXPECT_EQ(window.size(), (Size{1, 1}));
    EXPECT_EQ(window.pixel(0, 0), 0U);
    EXPECT_EQ(window.input, std::vector<Area>());
    EXPECT_EQ(window.layer.zone, -1);
    awake->reset();
    settle();
    EXPECT_TRUE(compositor->inhibitors.empty());
    EXPECT_EQ(compositor->window_count(), 0U);
}

TEST_F(KeepAwakeTest, MovesToAnotherMonitor) {
    const auto awake = KeepAwake::create(*connection);
    until([&] { return compositor->window_count() == 1 && compositor->window()->mapped; });
    compositor->remove_output(*compositor->outputs.front());
    until([&] { return compositor->inhibitors.empty(); });
    settle();
    compositor->add_output({.compositor = *compositor, .name = "TEST-2"});
    until([&] { return compositor->inhibitors.size() == 1; });
    until([&] { return compositor->window()->mapped; });
    // The compositor closes it for another reason.
    compositor->window()->close();
    until([&] { return compositor->inhibitors.empty(); });
    until([&] { return compositor->inhibitors.size() == 1; });
    settle();
    EXPECT_EQ(compositor->window_count(), 1U);
}

TEST_F(KeepAwakeTest, WorksWithoutBuffersOfOneColor) {
    start({.without = {"wp_single_pixel_buffer_manager_v1"}});
    const auto awake = KeepAwake::create(*connection);
    ASSERT_TRUE(awake);
    until([&] { return compositor->window_count() == 1 && compositor->window()->mapped; });
    EXPECT_EQ(compositor->window()->pixel(0, 0), 0U);
}

TEST_F(KeepAwakeTest, NeedsProtocols) {
    for (const char *name : {"zwp_idle_inhibit_manager_v1", "zwlr_layer_shell_v1"}) {
        start({.without = {name}});
        const auto awake = KeepAwake::create(*connection);
        ASSERT_FALSE(awake);
        EXPECT_TRUE(awake.error().message.contains(name)) << awake.error().message;
    }
}

class MonitorPowerTest : public WaylandTest {
  protected:
    void SetUp() override {
        WaylandTest::SetUp();
        compositor->add_output({.compositor = *compositor, .name = "TEST-2", .x = 1920});
        until([&] { return connection->monitors().size() == 2; });
        power.emplace(*connection,
                      [this](const Error &error) { complaints.push_back(error.message); });
    }
    void TearDown() override {
        power.reset();
        WaylandTest::TearDown();
    }
    using Asleep = std::map<std::string, bool>;
    void plug_in(const char *name) {
        compositor->add_output({.compositor = *compositor, .name = name, .x = 4000});
        until([&] { return connection->monitor(name) != nullptr; });
        settle();
    }
    void unplug(std::string_view name) {
        for (const auto &output : compositor->outputs) {
            if (output->name == name) {
                compositor->remove_output(*output);
                break;
            }
        }
        until([&] { return connection->monitor(name) == nullptr; });
        compositor->asleep.erase(std::string(name));
    }
    std::optional<MonitorPower> power;
    std::vector<std::string> complaints;
};

TEST_F(MonitorPowerTest, TurnsAllOffAndOn) {
    settle();
    EXPECT_EQ(compositor->power_requests, 0);
    ASSERT_TRUE(power->set_asleep(true));
    ASSERT_TRUE(power->set_asleep(true));
    settle();
    EXPECT_EQ(compositor->asleep, (Asleep{{"TEST-1", true}, {"TEST-2", true}}));
    EXPECT_EQ(compositor->power_requests, 2);
    ASSERT_TRUE(power->set_asleep(false));
    settle();
    EXPECT_EQ(compositor->asleep, (Asleep{{"TEST-1", false}, {"TEST-2", false}}));
    EXPECT_TRUE(compositor->powers.empty());
    // Somebody else may have turned them off.
    ASSERT_TRUE(power->set_asleep(false));
    settle();
    EXPECT_EQ(compositor->power_requests, 6);
}

TEST_F(MonitorPowerTest, LeavesNoneOffWhenItGoes) {
    ASSERT_TRUE(power->set_asleep(true));
    settle();
    power.reset();
    settle();
    EXPECT_EQ(compositor->asleep, (Asleep{{"TEST-1", false}, {"TEST-2", false}}));
}

TEST_F(MonitorPowerTest, NewOnesGoOffButNotForever) {
    ASSERT_TRUE(power->set_asleep(true));
    plug_in("TEST-3");
    EXPECT_EQ(compositor->asleep["TEST-3"], true);
    unplug("TEST-2");
    plug_in("TEST-2");
    EXPECT_EQ(compositor->asleep["TEST-2"], true);
    // One that unplugs itself each time.
    unplug("TEST-2");
    plug_in("TEST-2");
    EXPECT_FALSE(compositor->asleep.contains("TEST-2"));
    ASSERT_TRUE(power->set_asleep(false));
    settle();
    EXPECT_EQ(compositor->asleep,
              (Asleep{{"TEST-1", false}, {"TEST-2", false}, {"TEST-3", false}}));
    plug_in("TEST-4");
    EXPECT_FALSE(compositor->asleep.contains("TEST-4"));
}

TEST_F(MonitorPowerTest, SaysWhichOneDoesNotFollow) {
    ASSERT_TRUE(power->set_asleep(true));
    settle();
    zwlr_output_power_v1_send_failed(compositor->powers.back()->resource);
    settle();
    ASSERT_EQ(complaints.size(), 1U);
    EXPECT_TRUE(complaints[0].contains("TEST-2")) << complaints[0];
    EXPECT_EQ(compositor->powers.size(), 1U);
}

TEST_F(MonitorPowerTest, NeedsTheProtocol) {
    power.reset();
    start({.without = {"zwlr_output_power_manager_v1"}});
    power.emplace(*connection, [](const Error &) {});
    const auto result = power->set_asleep(true);
    ASSERT_FALSE(result);
    EXPECT_TRUE(result.error().message.contains("zwlr_output_power_manager_v1"));
    EXPECT_FALSE(power->asleep());
    EXPECT_TRUE(power->set_asleep(false)); // they are on
}

// Focus tokens

class ActivationTest : public WaylandTest {};

TEST_F(ActivationTest, AsksForATokenAndUsesIt) {
    Owner owner;
    const auto window = show(owner, bar());
    std::string token;
    const auto seat =
        std::ranges::find(connection->globals(), "wl_seat", &Connection::Global::interface);
    ActivationToken request(*connection, window.get(), {.seat = seat->name, .serial = 77},
                            "firefox", [&](std::string text) { token = std::move(text); });
    EXPECT_EQ(token, "");
    until([&] { return !token.empty(); });
    EXPECT_EQ(token, compositor->token);
    EXPECT_EQ(compositor->token_requests,
              (std::vector<std::string>{"serial 77 app firefox surface "}));
    activate(*window, "from-another-program");
    settle();
    EXPECT_EQ(compositor->activations, (std::vector<std::string>{"from-another-program"}));
}

TEST_F(ActivationTest, AnswersWithoutTheProtocol) {
    start({.without = {"xdg_activation_v1"}});
    int calls = 0;
    std::unique_ptr<ActivationToken> request;
    request = std::make_unique<ActivationToken>(*connection, nullptr, UserAction{}, "",
                                                [&](const std::string &token) {
                                                    ++calls;
                                                    EXPECT_EQ(token, "");
                                                    request.reset();
                                                });
    EXPECT_EQ(calls, 0);
    until([&] { return calls > 0; });
    EXPECT_EQ(request, nullptr);
    Owner owner;
    const auto window = show(owner, bar());
    activate(*window, "token");
    settle();
    EXPECT_FALSE(lost);
}

TEST_F(ActivationTest, MayBeForgotten) {
    {
        const ActivationToken request(*connection, nullptr, {}, "", [](const std::string &) {
            FAIL() << "nobody listens anymore";
        });
    }
    settle();
}

// Clipboard

class ClipboardTest : public WaylandTest {
  protected:
    void open() {
        auto created = Clipboard::create(*connection, [this] { ++changes; });
        ASSERT_TRUE(created) << created.error().message;
        clipboard = std::move(*created);
        settle();
    }
    void TearDown() override {
        clipboard.reset();
        WaylandTest::TearDown();
    }
    Result<std::string> read(const std::string &type) {
        std::optional<Result<std::string>> answer;
        clipboard->read(type, [&](Result<std::string> data) { answer = std::move(data); });
        until([&] { return answer.has_value(); });
        return std::move(*answer);
    }
    std::unique_ptr<Clipboard> clipboard;
    int changes = 0;
    // All that another program can still read.
    std::string rest(const Fd &pipe) {
        std::string data;
        fcntl(pipe.get(), F_SETFL, O_NONBLOCK);
        until([&] {
            std::array<char, 65536> buffer;
            const auto length = ::read(pipe.get(), buffer.data(), buffer.size());
            data.append(buffer.data(), static_cast<std::size_t>(std::max<ssize_t>(length, 0)));
            return length == 0;
        });
        return data;
    }
};

TEST_F(ClipboardTest, ReadsWhatOthersCopy) {
    open();
    EXPECT_EQ(changes, 1);
    EXPECT_TRUE(clipboard->types().empty());
    EXPECT_FALSE(clipboard->has_text());
    compositor->offer({{"text/plain;charset=utf-8", "Hello"}, {"image/png", "not really"}});
    settle();
    EXPECT_EQ(changes, 2);
    EXPECT_EQ(clipboard->types().size(), 2U);
    EXPECT_TRUE(clipboard->has_text());
    std::optional<Result<std::string>> text;
    clipboard->read_text([&](Result<std::string> data) { text = std::move(data); });
    EXPECT_FALSE(text) << "answers come from the loop";
    until([&] { return text.has_value(); });
    EXPECT_EQ(**text, "Hello");
    EXPECT_EQ(*read("image/png"), "not really");
    EXPECT_FALSE(read("image/gif"));
    compositor->offer({});
    settle();
    EXPECT_TRUE(clipboard->types().empty());
    EXPECT_FALSE(read("text/plain;charset=utf-8"));
}

TEST_F(ClipboardTest, OffersText) {
    open();
    clipboard->write_text("from Minnow");
    settle();
    ASSERT_NE(compositor->data_source, nullptr);
    const auto pipe = compositor->paste("text/plain;charset=utf-8");
    std::string pasted;
    until([&] {
        std::array<char, 64> buffer;
        const auto length = ::read(pipe.get(), buffer.data(), buffer.size());
        if (length > 0) {
            pasted.append(buffer.data(), static_cast<std::size_t>(length));
        }
        return length == 0;
    });
    EXPECT_EQ(pasted, "from Minnow");
    // Someone else copies something.
    compositor->offer({{"text/plain", "other"}});
    settle();
    EXPECT_EQ(compositor->data_source, nullptr);
    clipboard->clear();
    settle();
    EXPECT_TRUE(compositor->clipboard.empty());
}

TEST_F(ClipboardTest, LargeTextIsSentAsFastAsItIsRead) {
    open();
    const std::string text(300000, 'x');
    clipboard->write_text(text);
    settle();
    auto slow = compositor->paste("text/plain;charset=utf-8");
    auto gone = compositor->paste("text/plain;charset=utf-8");
    settle();
    // One reader leaves in the middle. That must not end the program.
    gone.reset();
    // The text changes while the other one still reads the old one.
    clipboard->write_text("new");
    settle();
    std::string pasted;
    until([&] {
        std::array<char, 20000> buffer;
        const auto length = ::read(slow.get(), buffer.data(), buffer.size());
        if (length > 0) {
            pasted.append(buffer.data(), static_cast<std::size_t>(length));
        }
        return length == 0;
    });
    EXPECT_TRUE(pasted == text) << pasted.size();
}

TEST_F(ClipboardTest, ReadersMayTakeTheirTime) {
    open();
    clipboard->write_text(std::string(1000000, 'x'));
    settle();
    std::vector<Fd> pipes;
    for (int i = 0; i < 40; ++i) {
        pipes.push_back(compositor->paste("text/plain;charset=utf-8"));
    }
    settle();
    // Another program copies something, and nobody needs the clipboard any more.
    compositor->offer({{"text/plain", "new"}});
    settle();
    clipboard.reset();
    const auto end = Loop::Clock::now() + 5500ms;
    int turns = 0;
    for (auto left = end - Loop::Clock::now(); left > 0ms; left = end - Loop::Clock::now()) {
        loop->turn(left);
        ++turns;
    }
    EXPECT_LE(turns, 2) << "it does not wait quietly";
    for (const auto &pipe : pipes) {
        EXPECT_EQ(rest(pipe).size(), 1000000U);
    }
}

TEST_F(ClipboardTest, WhatIsKeptForSlowReadersIsLimited) {
    open();
    constexpr std::size_t size = std::size_t{10} << 20;
    std::vector<Fd> pipes;
    for (int i = 0; i < 10; ++i) {
        clipboard->write_text(std::string(size, static_cast<char>('0' + i)));
        settle();
        pipes.push_back(compositor->paste("text/plain;charset=utf-8"));
        settle();
    }
    // The oldest have to go, the others get all of it.
    EXPECT_LT(rest(pipes[0]).size(), size);
    EXPECT_LT(rest(pipes[3]).size(), size);
    EXPECT_EQ(rest(pipes[4]), std::string(size, '4'));
    EXPECT_EQ(rest(pipes[9]), std::string(size, '9'));
}

TEST_F(ClipboardTest, PastesThatNobodyReadsAreLimited) {
    open();
    clipboard->write_text(std::string(300000, 'x'));
    settle();
    const auto open_files = [] {
        return std::ranges::count_if(std::views::iota(0, 1024),
                                     [](int fd) { return fcntl(fd, F_GETFD) >= 0; });
    };
    const auto before = open_files();
    constexpr int count = 300;
    std::vector<Fd> pipes;
    for (int i = 0; i < count; ++i) {
        pipes.push_back(compositor->paste("text/plain;charset=utf-8"));
        settle();
    }
    // The ends of the readers are in this process as well.
    EXPECT_LE(open_files() - before, count + 256);
    // The new ones still get everything.
    EXPECT_EQ(rest(pipes.back()).size(), 300000U);
    // Once they are gone, pasting works again.
    pipes.clear();
    settle();
    const auto pipe = compositor->paste("text/plain;charset=utf-8");
    std::array<char, 16> buffer;
    until([&] { return ::read(pipe.get(), buffer.data(), buffer.size()) > 0; });
    EXPECT_EQ(buffer[0], 'x');
}

TEST_F(ClipboardTest, DoesNotWaitForeverForOthers) {
    open();
    compositor->stall_clipboard = true;
    compositor->offer({{"text/plain", "never sent"}});
    settle();
    const auto before = Loop::Clock::now();
    const auto answer = read("text/plain");
    EXPECT_FALSE(answer);
    EXPECT_GE(Loop::Clock::now() - before, 1s);
    // A new read replaces one that is stuck, and the object may go at any time.
    clipboard->read("text/plain", [](const Result<std::string> &) { FAIL(); });
    clipboard->read("text/plain", [](const Result<std::string> &) { FAIL(); });
    settle();
    clipboard->cancel_read();
    compositor->stalled.clear();
    settle();
    clipboard->read("text/plain", [](const Result<std::string> &) { FAIL(); });
    settle();
    clipboard.reset();
    settle();
}

TEST_F(ClipboardTest, TakesWhatFitsAndRefusesMore) {
    open();
    compositor->stall_clipboard = true;
    compositor->offer({{"text/plain", ""}});
    settle();
    for (const std::size_t size : {limits::clipboard, limits::clipboard + 1}) {
        std::optional<Result<std::string>> answer;
        clipboard->read("text/plain", [&](Result<std::string> data) { answer = std::move(data); });
        settle();
        ASSERT_EQ(compositor->stalled.size(), 1U);
        const auto fd = std::exchange(compositor->stalled, {}).at(0).release();
        fcntl(fd, F_SETFL, O_NONBLOCK);
        std::string data(size, 'x');
        data[size / 2] = '\0'; // any byte may be in there
        std::size_t sent = 0;
        until([&] {
            const auto length = write(fd, data.data() + sent, data.size() - sent);
            sent += length > 0 ? static_cast<std::size_t>(length) : 0;
            return sent == data.size() || answer;
        });
        close(fd);
        until([&] { return answer.has_value(); });
        if (size == limits::clipboard) {
            ASSERT_TRUE(*answer) << answer->error().message;
            EXPECT_TRUE(**answer == data);
        } else {
            EXPECT_FALSE(*answer);
        }
    }
}

TEST_F(ClipboardTest, OffersAnyData) {
    open();
    const auto bytes = std::make_shared<const std::string>("\x89PNG\0data", 9);
    clipboard->write({{"image/png", "application/x-test"}, *bytes, bytes});
    EXPECT_TRUE(clipboard->owns());
    settle();
    // The compositor tells us what we have copied, too.
    EXPECT_EQ(clipboard->types(), (std::vector<std::string>{"image/png", "application/x-test"}));
    EXPECT_FALSE(clipboard->has_text());
    EXPECT_EQ(*read("application/x-test"), *bytes);
    compositor->offer({{"text/plain", "other"}});
    settle();
    EXPECT_FALSE(clipboard->owns());
}

TEST_F(ClipboardTest, ReadsWithItsOwnLimit) {
    open();
    compositor->offer({{"text/plain", "12345"}});
    settle();
    for (const std::size_t limit : {4, 5}) {
        std::optional<bool> worked;
        clipboard->read(
            "text/plain", [&](const Result<std::string> &data) { worked = data.has_value(); },
            limit);
        until([&] { return worked.has_value(); });
        EXPECT_EQ(*worked, limit == 5);
    }
}

TEST_F(ClipboardTest, WorksWithTheFormerProtocol) {
    start({.without = {"ext_data_control_manager_v1"}});
    EXPECT_FALSE(connection->supports(Protocol::clipboard));
    compositor->announce("zwlr_data_control_manager_v1");
    settle();
    EXPECT_TRUE(connection->supports(Protocol::clipboard));
    open();
    compositor->offer({{"text/plain", "Hello"}});
    settle();
    EXPECT_EQ(*read("text/plain"), "Hello");
    clipboard->write_text("from Minnow");
    settle();
    EXPECT_EQ(*read("text/plain"), "from Minnow");
    compositor->withdraw("zwlr_data_control_manager_v1");
    settle();
    EXPECT_FALSE(connection->supports(Protocol::clipboard));
}

TEST_F(ClipboardTest, PrefersTheStandardProtocol) {
    start({.without = {"ext_data_control_manager_v1"}});
    compositor->announce("zwlr_data_control_manager_v1");
    compositor->announce("ext_data_control_manager_v1");
    settle();
    compositor->withdraw("zwlr_data_control_manager_v1");
    settle();
    EXPECT_TRUE(connection->supports(Protocol::clipboard));
    open();
    compositor->offer({{"text/plain", "Hello"}});
    settle();
    EXPECT_EQ(*read("text/plain"), "Hello");
}

// The same code speaks both, so every message must be the same.
TEST(FormerClipboardProtocol, HasTheSameMessages) {
    const std::pair<const wl_interface *, const wl_interface *> pairs[] = {
        {&ext_data_control_manager_v1_interface, &zwlr_data_control_manager_v1_interface},
        {&ext_data_control_device_v1_interface, &zwlr_data_control_device_v1_interface},
        {&ext_data_control_source_v1_interface, &zwlr_data_control_source_v1_interface},
        {&ext_data_control_offer_v1_interface, &zwlr_data_control_offer_v1_interface},
    };
    // Messages that were added later start with a version.
    const auto arguments = [](const wl_message &message) {
        const std::string_view all = message.signature;
        return all.substr(std::min(all.find_first_not_of("0123456789"), all.size()));
    };
    for (const auto &[standard, former] : pairs) {
        ASSERT_EQ(standard->method_count, former->method_count);
        ASSERT_EQ(standard->event_count, former->event_count);
        for (int i = 0; i < standard->method_count; ++i) {
            EXPECT_STREQ(standard->methods[i].name, former->methods[i].name);
            EXPECT_EQ(arguments(standard->methods[i]), arguments(former->methods[i]));
        }
        for (int i = 0; i < standard->event_count; ++i) {
            EXPECT_STREQ(standard->events[i].name, former->events[i].name);
            EXPECT_EQ(arguments(standard->events[i]), arguments(former->events[i]));
        }
    }
}

TEST_F(ClipboardTest, NeedsTheProtocol) {
    start({.without = {"ext_data_control_manager_v1"}});
    EXPECT_FALSE(Clipboard::create(*connection, [] {}));
}

} // namespace
} // namespace minnow::wayland
