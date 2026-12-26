#include "fixture.hpp"

#include <sys/socket.h>
#include <unistd.h>

namespace minnow::wayland {
namespace {

class ConnectionTest : public WaylandTest {};

TEST_F(ConnectionTest, KnowsWhatTheCompositorOffers) {
    EXPECT_TRUE(connection->supports(Protocol::layer_shell));
    EXPECT_TRUE(connection->supports(Protocol::xdg_shell));
    EXPECT_TRUE(connection->can_blur());
    EXPECT_EQ(connection->version("wl_output"), 4U);
    EXPECT_EQ(connection->version("something_else"), 0U);
    EXPECT_FALSE(connection->globals().empty());

    int changes = 0;
    const auto listener = connection->on_support_changed.listen([&] { ++changes; });
    std::string gone;
    const auto removed = connection->on_global_removed.listen(
        [&](const Connection::Global &global) { gone += global.interface; });
    compositor->withdraw("zwlr_layer_shell_v1");
    settle();
    EXPECT_FALSE(connection->supports(Protocol::layer_shell));
    EXPECT_EQ(gone, "zwlr_layer_shell_v1");
    EXPECT_EQ(changes, 1);
    compositor->announce("zwlr_layer_shell_v1");
    settle();
    EXPECT_TRUE(connection->supports(Protocol::layer_shell));
    compositor->set_blur(false);
    settle();
    EXPECT_FALSE(connection->can_blur());
    EXPECT_EQ(changes, 3);
}

TEST_F(ConnectionTest, SaysClearlyWhatIsMissing) {
    start({.without = {"zwlr_layer_shell_v1", "xdg_wm_base", "ext_background_effect_manager_v1"}});
    EXPECT_FALSE(connection->can_blur());
    Owner owner;
    LayerWindow window(*connection, owner, bar());
    const auto shown = window.show();
    ASSERT_FALSE(shown);
    EXPECT_EQ(shown.error().message, "A bar or panel needs the Wayland protocol "
                                     "zwlr_layer_shell_v1, which this compositor lacks");
    EXPECT_FALSE(window.visible());
    Toplevel settings(*connection, owner, {.title = "Settings", .size = {100, 100}});
    EXPECT_FALSE(settings.show());
    settle();
    EXPECT_FALSE(lost);
}

TEST_F(ConnectionTest, DescribesMonitors) {
    std::vector<std::string> events;
    const auto added = connection->on_monitor_added.listen(
        [&](const Monitor &monitor) { events.push_back("added " + monitor.name); });
    const auto changed = connection->on_monitor_changed.listen(
        [&](const Monitor &monitor) { events.push_back("changed " + monitor.name); });
    const auto removed = connection->on_monitor_removed.listen(
        [&](const Monitor &monitor) { events.push_back("removed " + monitor.name); });
    ASSERT_EQ(connection->monitors().size(), 1U);
    const auto *first = connection->monitor("TEST-1");
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->description, "Test monitor TEST-1");
    EXPECT_EQ(first->size, (Size{1920, 1080}));
    EXPECT_DOUBLE_EQ(first->scale, 1);
    EXPECT_DOUBLE_EQ(first->refresh_rate, 59.951);

    auto &output = compositor->add_output({.compositor = *compositor,
                                           .name = "TEST-2",
                                           .x = 1920,
                                           .y = -100,
                                           .mode = {2560, 1440},
                                           .scale = 180,
                                           .transform = 1});
    settle();
    const auto *second = connection->monitor("TEST-2");
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(second->x, 1920);
    EXPECT_EQ(second->y, -100);
    EXPECT_EQ(second->size, (Size{960, 1707}));
    EXPECT_EQ(second->pixels, (Size{1440, 2560}));
    EXPECT_DOUBLE_EQ(second->scale, 1.5);
    EXPECT_EQ(second->rotation, 90);
    EXPECT_FALSE(second->flipped);
    EXPECT_EQ(connection->monitor(second->output), second);

    output.send(); // the same again
    settle();
    output.transform = 6;
    output.scale = 120;
    output.send();
    settle();
    EXPECT_EQ(second->rotation, 180);
    EXPECT_TRUE(second->flipped);
    EXPECT_EQ(second->size, (Size{2560, 1440}));
    compositor->remove_output(output);
    settle();
    EXPECT_EQ(connection->monitor("TEST-2"), nullptr);
    EXPECT_EQ(events,
              (std::vector<std::string>{"added TEST-2", "changed TEST-2", "removed TEST-2"}));
}

TEST_F(ConnectionTest, AnnouncesEachMonitorOnceBeforeItIsReady) {
    compositor->add_output({.compositor = *compositor, .name = "TEST-2"});
    std::vector<std::string> events;
    const auto other = std::move(*Connection::connect(*loop, compositor->connect()));
    const auto added = other->on_monitor_added.listen(
        [&](const Monitor &monitor) { events.push_back(monitor.name); });
    const auto ready = other->on_ready.listen([&] { events.emplace_back("ready"); });
    until([&] { return other->ready(); });
    EXPECT_EQ(events, (std::vector<std::string>{"TEST-1", "TEST-2", "ready"}));
}

TEST_F(ConnectionTest, DescribesMonitorsOfOldCompositors) {
    start({.without = {"zxdg_output_manager_v1"}, .versions = {{"wl_output", 2}}});
    ASSERT_EQ(connection->monitors().size(), 1U);
    const auto &monitor = *connection->monitors()[0];
    EXPECT_TRUE(monitor.name.starts_with("monitor-"));
    EXPECT_EQ(monitor.description, "Minnow Test");
    EXPECT_EQ(monitor.size, (Size{1920, 1080}));
    start({.versions = {{"wl_output", 3}, {"zxdg_output_manager_v1", 2}}});
    ASSERT_EQ(connection->monitors().size(), 1U);
    EXPECT_EQ(connection->monitors()[0]->name, "TEST-1");
}

TEST_F(ConnectionTest, MonitorsThatVanishAtOnceAreNeverMentioned) {
    int events = 0;
    const auto added = connection->on_monitor_added.listen([&](const Monitor &) { ++events; });
    const auto removed = connection->on_monitor_removed.listen([&](const Monitor &) { ++events; });
    auto &output = compositor->add_output({.compositor = *compositor, .name = "TEST-2"});
    compositor->remove_output(output);
    settle();
    EXPECT_EQ(events, 0);
    EXPECT_FALSE(lost);
}

TEST_F(ConnectionTest, StartsWithoutMonitorsAndInput) {
    start({.output = false, .seat = false});
    EXPECT_TRUE(connection->monitors().empty());
    Owner owner;
    LayerWindow window(*connection, owner, bar());
    owner.window = &window;
    // The compositor has nowhere to put it.
    EXPECT_TRUE(window.show());
    settle();
    EXPECT_EQ(owner.closes, 1);
    EXPECT_FALSE(window.visible());
    auto options = bar();
    options.monitor = "TEST-1";
    EXPECT_TRUE(window.change(options));
    EXPECT_EQ(window.show().error().message, "There is no monitor called TEST-1");
}

TEST_F(ConnectionTest, ReportsACrashedCompositor) {
    expect_loss = true;
    Owner owner, other;
    const auto window = show(owner, bar());
    const auto second = show(other, bar());
    window->request_frame();
    compositor->die();
    until([&] { return lost.has_value(); });
    EXPECT_EQ(*lost, "The compositor has closed the connection");
    EXPECT_FALSE(window->visible());
    EXPECT_FALSE(second->visible());
    EXPECT_EQ(owner.closes, 0);
    EXPECT_FALSE(window->show());
    EXPECT_EQ(connection->display(), nullptr);
    // Everything still answers.
    window->request_frame();
    window->hide();
    connection->after_sync([] { FAIL(); });
    loop->turn(0ms);
    // There is nothing left to wake up for.
    const auto before = Loop::Clock::now();
    loop->turn(50ms);
    EXPECT_GE(Loop::Clock::now() - before, 50ms);
}

TEST_F(ConnectionTest, MayBeDestroyedWhenItIsLost) {
    expect_loss = true;
    Owner owner;
    auto window = show(owner, bar());
    bool heard = false;
    auto listener = connection->on_lost.listen([&](const Error &) {
        heard = true;
        window.reset();
        connection.reset();
    });
    compositor->die();
    until([&] { return heard; });
    EXPECT_EQ(connection, nullptr);
    loop->turn(0ms);
}

TEST_F(ConnectionTest, ReportsItsOwnMistakes) {
    expect_loss = true;
    EXPECT_FALSE(lost);
    Owner owner;
    const auto window = show(owner, bar());
    wl_resource_post_error(compositor->window()->resource, 3, "you did something wrong");
    until([&] { return lost.has_value(); });
    EXPECT_NE(lost->find("has refused a request from Minnow"), std::string::npos) << *lost;
    EXPECT_NE(lost->find("you did something wrong"), std::string::npos) << *lost;
}

TEST_F(ConnectionTest, FailsWithoutACompositor) {
    const auto result = Connection::connect(*loop, "no-such-socket");
    ASSERT_FALSE(result);
    EXPECT_NE(result.error().message.find("Could not connect"), std::string::npos);
}

TEST_F(ConnectionTest, NoticesACompositorThatLeavesDuringTheStart) {
    int ends[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends), 0);
    auto other = Connection::connect(*loop, Fd(ends[0]));
    ASSERT_TRUE(other);
    bool gone = false;
    const auto listener = (*other)->on_lost.listen([&](const Error &) { gone = true; });
    loop->turn(0ms);
    EXPECT_FALSE((*other)->ready());
    close(ends[1]);
    until([&] { return gone; });
}

TEST_F(ConnectionTest, WaitsForASlowCompositorWithoutSpinning) {
    Owner owner;
    const auto window = show(owner, bar());
    compositor->freeze(true);
    // Far more than a socket holds.
    int answers = 0;
    constexpr int requests = 60000;
    for (int i = 0; i < requests; ++i) {
        connection->after_sync([&] { ++answers; });
    }
    loop->turn(0ms);
    const auto before = Loop::Clock::now();
    loop->turn(100ms);
    EXPECT_GE(Loop::Clock::now() - before, 100ms) << "the loop is busy although nobody reads";
    EXPECT_EQ(answers, 0);
    compositor->freeze(false);
    until([&] { return answers == requests || lost; });
    EXPECT_FALSE(lost);
    // The loop sleeps again.
    settle();
    loop->turn(0ms);
    const auto after = Loop::Clock::now();
    loop->turn(50ms);
    EXPECT_GE(Loop::Clock::now() - after, 50ms);
}

TEST_F(ConnectionTest, RequestsFromHooksAreSentBeforeSleeping) {
    bool asked = false, answered = false;
    const auto hook = loop->on_prepare([&] {
        if (!std::exchange(asked, true)) {
            connection->after_sync([&] { answered = true; });
        }
    });
    loop->turn(0ms);
    for (int i = 0; i < 3; ++i) {
        loop->turn(5s);
        if (answered) {
            break;
        }
    }
    EXPECT_TRUE(answered);
}

} // namespace
} // namespace minnow::wayland
