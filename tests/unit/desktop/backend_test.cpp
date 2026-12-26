#include "desktop/backend.hpp"

#include "server.hpp"
#include "window_server.hpp"

#include <map>
#include <optional>

namespace minnow::desktop {
namespace {

using namespace std::chrono_literals;
using Names = std::vector<std::string>;

class BackendTest : public SocketTest {
  protected:
    explicit BackendTest(test::Compositor::Options options = {})
        : compositor(std::make_unique<test::Compositor>(*loop, std::move(options))) {
        connect();
    }
    ~BackendTest() override {
        reader = {};
        details = {};
        workspaces = {};
        backend.reset();
        connection.reset();
        // It still tells the window server which objects are gone.
        compositor->die();
    }

    void connect() {
        connection = std::move(*wayland::Connection::connect(*loop, compositor->connect()));
        lost_ = connection->on_lost.listen([this](const Error &error) { lost = error.message; });
        until([&] { return connection->ready(); });
    }
    void begin() {
        backend = std::make_unique<WaylandBackend>(desktop, *connection, [this](const char *name) {
            const auto place = variables.find(name);
            return place == variables.end() ? nullptr : place->second.c_str();
        });
    }
    void read_windows() {
        reader = desktop.hold(Desktop::Part::windows);
        settle();
    }
    // Runs until both sides have handled everything the other one said.
    void settle() {
        for (int i = 0; i < 4 && !lost; ++i) {
            bool done = false;
            connection->after_sync([&] { done = true; });
            until([&] { return done || lost; });
        }
    }
    const Window *find(std::string_view title) {
        for (const auto &window : desktop.windows()) {
            if (window->title == title) {
                return window.get();
            }
        }
        return nullptr;
    }
    std::string workspace_of(std::string_view title) {
        const auto *window = find(title);
        if (!window) {
            return "no window";
        }
        const auto *workspace = desktop.workspace(window->workspace);
        return workspace ? workspace->name : "unknown";
    }
    Names workspace_names() {
        Names names;
        for (const auto &workspace : desktop.workspaces()) {
            names.push_back(workspace->name);
        }
        return names;
    }
    wl_resource *output(std::size_t index = 0) const {
        return compositor->outputs.at(index)->resources.front();
    }

    Reactor reactor{*loop};
    std::unique_ptr<test::Compositor> compositor;
    test::WindowServer server{*compositor};
    std::unique_ptr<wayland::Connection> connection;
    Desktop desktop{*loop};
    std::map<std::string, std::string, std::less<>> variables;
    std::unique_ptr<WaylandBackend> backend;
    Source::Hold reader, details, workspaces;
    std::optional<std::string> lost;

  private:
    Signal<const Error &>::Listener lost_;
};

TEST_F(BackendTest, BindsOnlyWhatIsRead) {
    begin();
    settle();
    EXPECT_TRUE(desktop.supports(Feature::windows));
    EXPECT_TRUE(desktop.supports(Feature::workspaces));
    EXPECT_EQ(server.control, nullptr);
    read_windows();
    EXPECT_NE(server.control, nullptr);
    EXPECT_EQ(server.list, nullptr);
    EXPECT_EQ(server.places, nullptr);
    details = desktop.hold(Desktop::Part::details);
    settle();
    EXPECT_NE(server.list, nullptr);
    EXPECT_NE(server.places, nullptr);

    server.open("a");
    settle();
    reader = {};
    details = {};
    Reactor::stop_unused_services();
    settle();
    EXPECT_EQ(server.control, nullptr);
    EXPECT_EQ(server.list, nullptr);
    EXPECT_EQ(server.places, nullptr);
    // The client has given its objects back.
    EXPECT_EQ(server.windows.front()->control, nullptr);
    EXPECT_EQ(server.windows.front()->listed, nullptr);
    EXPECT_FALSE(lost);
}

TEST_F(BackendTest, ShowsAWindowOnlyWhenItIsComplete) {
    begin();
    read_windows();
    auto &window = server.announce("a", "app", "");
    settle();
    EXPECT_TRUE(desktop.windows().empty());
    server.set_states(window, {ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED,
                               ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN, 77});
    zwlr_foreign_toplevel_handle_v1_send_output_enter(window.control, output());
    server.done(window);
    settle();
    ASSERT_EQ(desktop.windows().size(), 1U);
    const auto &shown = *desktop.windows().front();
    EXPECT_EQ(shown.app_id, "app");
    EXPECT_TRUE(shown.active);
    EXPECT_TRUE(shown.fullscreen);
    EXPECT_FALSE(shown.minimized);
    EXPECT_FALSE(shown.maximized);
    EXPECT_EQ(shown.monitors, Names{compositor->outputs.front()->name});

    zwlr_foreign_toplevel_handle_v1_send_title(window.control, "b\nc");
    settle();
    EXPECT_EQ(shown.title, "a");
    server.done(window);
    settle();
    EXPECT_EQ(shown.title, "b c");
    server.close(window);
    settle();
    EXPECT_TRUE(desktop.windows().empty());
}

TEST_F(BackendTest, WindowsThatOnlyFlashNeverShow) {
    begin();
    read_windows();
    const auto changes = desktop.windows().size();
    server.close(server.announce("a", "app", ""));
    settle();
    EXPECT_EQ(desktop.windows().size(), changes);
    EXPECT_FALSE(lost);
}

TEST_F(BackendTest, DialogsKnowTheirParentInAnyOrder) {
    begin();
    read_windows();
    auto &parent = server.announce("parent", "app", "");
    auto &dialog = server.announce("dialog", "app", "");
    zwlr_foreign_toplevel_handle_v1_send_parent(dialog.control, parent.control);
    server.done(dialog);
    settle();
    EXPECT_EQ(find("dialog")->parent, WindowId::none);
    server.done(parent);
    settle();
    EXPECT_EQ(find("dialog")->parent, find("parent")->id);
    server.close(parent);
    server.done(dialog);
    settle();
    EXPECT_EQ(find("dialog")->parent, WindowId::none);
}

// libwayland ends the connection if a window arrives for a list that no longer
// exists.
TEST_F(BackendTest, WindowsThatOpenWhileItStopsDoNoHarm) {
    begin();
    server.hold_confirmations = true;
    details = desktop.hold(Desktop::Part::details);
    settle();
    server.open("a", "app", "1");
    settle();
    auto *control = server.control;
    details = {};
    Reactor::stop_unused_services();
    settle();
    ASSERT_EQ(server.stopped.size(), 3U);
    server.introduce_late(control);
    server.introduce_late(control);
    settle();
    EXPECT_FALSE(lost) << *lost;

    // It can start again before the last time has ended.
    read_windows();
    EXPECT_EQ(desktop.windows().size(), 1U);
    server.confirm();
    server.open("b");
    settle();
    EXPECT_FALSE(lost) << *lost;
    EXPECT_EQ(desktop.windows().size(), 2U);
}

TEST_F(BackendTest, FindsIdentifiers) {
    begin();
    server.open("same", "app", "1");
    server.open("same", "app", "2");
    server.open("other", "app", "3");
    details = desktop.hold(Desktop::Part::details);
    settle();
    EXPECT_EQ(find("other")->identifier, "3");
    EXPECT_EQ(find("same")->identifier, "");
    server.rename(*server.windows[1], "changed");
    until([&] { return find("changed") && !find("changed")->identifier.empty(); });
    EXPECT_EQ(find("changed")->identifier, "2");
    EXPECT_EQ(find("same")->identifier, "1");
    // From now on a title says nothing new.
    server.rename(*server.windows[1], "same");
    settle();
    EXPECT_EQ(desktop.windows()[1]->identifier, "2");
}

TEST_F(BackendTest, FindsIdentifiersOfWindowsItAlreadyKnows) {
    begin();
    read_windows();
    server.open("a", "app", "1");
    server.open("b", "app", "2");
    settle();
    details = desktop.hold(Desktop::Part::details);
    settle();
    EXPECT_EQ(find("a")->identifier, "1");
    EXPECT_EQ(find("b")->identifier, "2");
}

TEST_F(BackendTest, ClosedWindowsDoNotConfuseEqualOnes) {
    begin();
    details = desktop.hold(Desktop::Part::details);
    settle();
    server.open("same", "app", "1");
    server.open("same", "app", "2");
    settle();
    EXPECT_EQ(find("same")->identifier, "");
    server.close(*server.windows.front());
    until([&] { return find("same") && !find("same")->identifier.empty(); });
    EXPECT_EQ(find("same")->identifier, "2");
    server.close(*server.windows.front());
    server.open("same", "app", "3");
    until([&] { return find("same") && find("same")->identifier == "3"; });
}

TEST_F(BackendTest, CanStopWhileItCompares) {
    begin();
    details = desktop.hold(Desktop::Part::details);
    settle();
    server.open("a", "app", "1");
    const int before = server.syncs;
    until([&] { return server.syncs > before; });
    details = {};
    Reactor::stop_unused_services();
    settle();
    EXPECT_TRUE(desktop.windows().empty());
    EXPECT_FALSE(lost);
}

TEST_F(BackendTest, ComparesEqualWindowsOnlyNowAndThen) {
    begin();
    details = desktop.hold(Desktop::Part::details);
    settle();
    server.open("same", "app", "1");
    server.open("same", "app", "2");
    settle();
    const int before = server.syncs;
    const auto start = Loop::Clock::now();
    int renamed = 0;
    while (Loop::Clock::now() - start < 3 * IdentifierList::pause) {
        const auto title = std::to_string(++renamed);
        server.rename(*server.windows[0], title);
        server.rename(*server.windows[1], title);
        loop->turn(1ms);
    }
    const auto took = Loop::Clock::now() - start;
    EXPECT_GT(renamed, 10);
    EXPECT_LE(server.syncs - before, took / IdentifierList::pause + 1);
    EXPECT_EQ(desktop.windows()[0]->identifier, "");
}

TEST_F(BackendTest, WindowsLeaveAMonitorThatGoes) {
    begin();
    read_windows();
    compositor->add_output({.compositor = *compositor, .name = "DP-9", .x = 1920});
    settle();
    auto &window = server.open("a");
    zwlr_foreign_toplevel_handle_v1_send_output_enter(window.control, output(0));
    zwlr_foreign_toplevel_handle_v1_send_output_enter(window.control, output(1));
    server.done(window);
    settle();
    EXPECT_EQ(find("a")->monitors, (Names{"TEST-1", "DP-9"}));
    // Not every compositor says that the window has left it.
    compositor->remove_output(*compositor->outputs[1]);
    settle();
    EXPECT_EQ(find("a")->monitors, Names{"TEST-1"});
    zwlr_foreign_toplevel_handle_v1_send_output_leave(window.control, output(0));
    settle();
    EXPECT_EQ(find("a")->monitors, Names{"TEST-1"});
    server.done(window);
    settle();
    EXPECT_EQ(find("a")->monitors, Names{});
}

// The name of a monitor comes later with these.
class OldMonitorTest : public BackendTest {
  protected:
    OldMonitorTest() : BackendTest({.versions = {{"wl_output", 3}}}) {}
};

TEST_F(OldMonitorTest, WindowsCanEnterAMonitorBeforeItsNameIsKnown) {
    begin();
    read_windows();
    auto &window = server.open("a");
    settle();
    auto &added = compositor->add_output({.compositor = *compositor, .name = "DP-9", .x = 1920});
    until([&] { return !added.resources.empty(); });
    zwlr_foreign_toplevel_handle_v1_send_output_enter(window.control, added.resources.front());
    server.done(window);
    until([&] { return find("a")->monitors == Names{"DP-9"}; });
}

TEST_F(BackendTest, WorkspacesCanChangeTheirGroup) {
    begin();
    workspaces = desktop.hold(Desktop::Part::workspaces);
    settle();
    compositor->add_output({.compositor = *compositor, .name = "DP-9", .x = 1920});
    settle();
    auto *first = server.add_group(output());
    auto *second = server.add_group(output(1));
    server.add_workspace(first, "0");
    auto *moving = server.add_workspace(first, "9", 0, {7});
    server.places_done();
    settle();
    // Those with a place come before those without.
    EXPECT_EQ(workspace_names(), (Names{"9", "0"}));
    ext_workspace_group_handle_v1_send_workspace_enter(second, moving);
    ext_workspace_group_handle_v1_send_workspace_leave(first, moving);
    server.places_done();
    settle();
    EXPECT_EQ(workspace_names(), (Names{"0", "9"}));
    EXPECT_EQ(desktop.workspaces()[1]->monitors, Names{"DP-9"});
    EXPECT_EQ(desktop.workspaces()[1]->order, 1U);
}

TEST_F(BackendTest, WorkspacesAreSortedAndComplete) {
    begin();
    workspaces = desktop.hold(Desktop::Part::workspaces);
    settle();
    compositor->add_output({.compositor = *compositor, .name = "DP-9", .x = 1920});
    settle();
    auto *first = server.add_group(output());
    auto *second = server.add_group(output(1));
    server.add_workspace(second, "b2", EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE, {1});
    server.add_workspace(first, "10");
    server.add_workspace(first, "mail", EXT_WORKSPACE_HANDLE_V1_STATE_HIDDEN);
    auto *two = server.add_workspace(first, "2: web", EXT_WORKSPACE_HANDLE_V1_STATE_URGENT);
    server.add_workspace(second, "b1", 0, {0});
    server.add_workspace(nullptr, "nowhere");
    settle();
    EXPECT_TRUE(desktop.workspaces().empty());
    server.places_done();
    settle();
    EXPECT_EQ(workspace_names(), (Names{"2: web", "10", "mail", "b1", "b2", "nowhere"}));
    const auto all = desktop.workspaces();
    EXPECT_TRUE(all[0]->urgent);
    EXPECT_TRUE(all[2]->hidden);
    EXPECT_EQ(all[2]->order, 3U);
    EXPECT_EQ(all[3]->order, 1U);
    EXPECT_EQ(all[3]->monitors, Names{"DP-9"});
    EXPECT_TRUE(all[4]->active);
    EXPECT_EQ(all[5]->monitors, Names{});

    const auto gone = all[0]->id;
    ext_workspace_handle_v1_send_removed(two);
    settle();
    EXPECT_NE(desktop.workspace(gone), nullptr);
    server.places_done();
    settle();
    EXPECT_EQ(desktop.workspace(gone), nullptr);
    EXPECT_EQ(desktop.workspaces().size(), 5U);

    // The monitor goes, and its group later.
    compositor->remove_output(*compositor->outputs[1]);
    settle();
    EXPECT_EQ(desktop.workspaces()[2]->monitors, Names{});
    ext_workspace_group_handle_v1_send_removed(second);
    server.places_done();
    settle();
    EXPECT_FALSE(lost);
}

TEST_F(BackendTest, PassesActionsOn) {
    begin();
    read_windows();
    workspaces = desktop.hold(Desktop::Part::workspaces);
    settle();
    server.open("a");
    server.add_workspace(nullptr, "1");
    server.places_done();
    settle();
    const auto window = desktop.windows().front()->id;
    EXPECT_TRUE(desktop.focus(window));
    EXPECT_TRUE(desktop.set_minimized(window, true));
    EXPECT_TRUE(desktop.set_minimized(window, false));
    EXPECT_TRUE(desktop.set_maximized(window, true));
    EXPECT_TRUE(desktop.set_maximized(window, false));
    EXPECT_TRUE(desktop.set_fullscreen(window, true));
    EXPECT_TRUE(desktop.set_fullscreen(window, false));
    EXPECT_TRUE(desktop.close(window));
    EXPECT_TRUE(desktop.activate(desktop.workspaces().front()->id));
    settle();
    EXPECT_EQ(server.log, "activate minimize unminimize maximize unmaximize fullscreen "
                          "unfullscreen close workspace commit ");
}

TEST_F(BackendTest, LosesEverythingWithTheCompositor) {
    begin();
    details = desktop.hold(Desktop::Part::details);
    settle();
    server.open("a", "app", "1");
    settle();
    EXPECT_EQ(desktop.windows().size(), 1U);
    compositor->die();
    until([&] { return lost.has_value(); });
    EXPECT_TRUE(desktop.windows().empty());
    EXPECT_FALSE(desktop.supports(Feature::windows));
}

// A niri that the test plays, because its messages are short.
class SocketBackendTest : public BackendTest {
  protected:
    SocketBackendTest() {
        variables["NIRI_SOCKET"] = folder.path + "/niri";
        listen();
    }
    void listen() {
        niri = std::make_unique<Server>(*loop, folder.path + "/niri");
        niri->on_receive = [this](Server::Client &client) {
            if (client.received == "\"EventStream\"\n") {
                ++streams;
                events = &client;
                Server::send(client, state);
            } else {
                actions += client.received;
                client.received.clear();
                Server::send(client, "{\"Ok\":\"Handled\"}\n");
            }
        };
    }
    void start() {
        begin();
        details = desktop.hold(Desktop::Part::details);
        settle();
        auto *group = server.add_group(output());
        server.add_workspace(group, "chat", EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE, {0, 1});
        server.add_workspace(group, "2", 0, {0, 2});
        server.places_done();
        settle();
    }
    static std::string window(int id, int workspace) {
        return R"({"WindowOpenedOrChanged":{"window":{"id":)" + std::to_string(id) +
               R"(,"workspace_id":)" + std::to_string(workspace) + R"(,"is_urgent":false}}})" +
               "\n";
    }
    std::string state = R"({"WorkspacesChanged":{"workspaces":[)"
                        R"({"id":1,"idx":1,"name":"chat","output":"TEST-1"},)"
                        R"({"id":2,"idx":2,"name":null,"output":"TEST-1"}]}})"
                        "\n"
                        R"({"WindowsChanged":{"windows":[{"id":5,"workspace_id":1},)"
                        R"({"id":6,"workspace_id":2,"is_urgent":true}]}})"
                        "\n";
    std::unique_ptr<Server> niri;
    Server::Client *events = nullptr;
    int streams = 0;
    std::string actions;
};

TEST_F(SocketBackendTest, JoinsBothSides) {
    ASSERT_EQ(compositor->outputs.front()->name, "TEST-1");
    server.open("a", "app", "5");
    start();
    until([&] { return workspace_of("a") == "chat"; });
    server.open("b", "app", "6");
    until([&] { return workspace_of("b") == "2"; });
    EXPECT_TRUE(find("b")->attention);
    EXPECT_FALSE(find("a")->attention);
    // The socket does not know this one.
    server.open("c", "app", "7");
    settle();
    EXPECT_EQ(workspace_of("c"), "unknown");
    Server::send(*events, window(7, 1));
    until([&] { return workspace_of("c") == "chat"; });
    Server::send(*events, window(7, 99));
    until([&] { return workspace_of("c") == "unknown"; });
}

TEST_F(SocketBackendTest, NeverGuessesBetweenWorkspacesWithTheSameName) {
    server.open("a", "app", "5");
    start();
    until([&] { return workspace_of("a") == "chat"; });
    server.add_workspace(server.add_group(output()), "chat");
    server.places_done();
    until([&] { return workspace_of("a") == "unknown"; });
}

TEST_F(SocketBackendTest, NeverGuessesWhenTheSocketHasTheSameNameTwice) {
    server.open("a", "app", "5");
    server.open("b", "app", "6");
    start();
    until([&] { return workspace_of("a") == "chat" && workspace_of("b") == "2"; });
    Server::send(*events, R"({"WorkspacesChanged":{"workspaces":[)"
                          R"({"id":1,"idx":1,"name":"chat","output":"TEST-1"},)"
                          R"({"id":3,"idx":3,"name":"chat","output":"TEST-1"},)"
                          R"({"id":2,"idx":2,"name":null,"output":"TEST-1"}]}})"
                          "\n");
    until([&] { return workspace_of("a") == "unknown"; });
    EXPECT_EQ(workspace_of("b"), "2");
}

TEST_F(SocketBackendTest, MovesWaitUntilTheWindowIsKnown) {
    server.open("a", "app", "5");
    begin();
    read_windows();
    workspaces = desktop.hold(Desktop::Part::workspaces);
    settle();
    server.add_workspace(server.add_group(output()), "2");
    server.places_done();
    settle();
    EXPECT_EQ(streams, 0);
    EXPECT_TRUE(desktop.move(find("a")->id, desktop.workspaces().front()->id));
    until([&] { return !actions.empty(); });
    EXPECT_NE(actions.find(R"("window_id":5,"reference":{"Id":2})"), std::string::npos);
}

TEST_F(SocketBackendTest, ConnectsAgainAndKeepsWhatItKnows) {
    server.open("a", "app", "5");
    start();
    until([&] { return workspace_of("a") == "chat"; });
    const auto lost_at = Loop::Clock::now();
    Server::close(*events);
    settle();
    EXPECT_EQ(workspace_of("a"), "chat");
    until([&] { return streams == 2; });
    EXPECT_GE(Loop::Clock::now() - lost_at, Details::first_wait);
    EXPECT_EQ(workspace_of("a"), "chat");
    // It is gone again, so what is known is too old now.
    Server::close(*events);
    until([&] { return workspace_of("a") == "unknown"; });
    until([&] { return streams == 3 && workspace_of("a") == "chat"; });
}

TEST_F(SocketBackendTest, AnUnusableSocketTurnsItsFeaturesOff) {
    state = "HTTP/1.1 400 Bad Request\n";
    server.open("a", "app", "5");
    begin();
    EXPECT_TRUE(desktop.supports(Feature::window_workspace));
    EXPECT_FALSE(desktop.supports(Feature::minimize));
    details = desktop.hold(Desktop::Part::details);
    until([&] { return !desktop.supports(Feature::window_workspace); });
    settle();
    EXPECT_EQ(find("a")->identifier, "5");
    EXPECT_EQ(streams, 1);
}

TEST_F(SocketBackendTest, NothingRunsWhenNothingChanges) {
    server.open("a", "app", "5");
    server.open("same", "app", "6");
    server.open("same", "app", "7");
    start();
    until([&] { return workspace_of("a") == "chat"; });
    settle();
    loop->turn(150ms);
    const auto start = Loop::Clock::now();
    loop->turn(400ms);
    EXPECT_GE(Loop::Clock::now() - start, 400ms);
}

TEST_F(BackendTest, KnowsWhatEachCompositorCanDo) {
    struct Case {
        const char *variable, *path;
        bool minimize, maximize, workspace, sandbox;
    };
    for (const auto &item :
         {Case{"NONE", "", true, true, false, false},
          Case{"SEASIDE_SOCKET", "/seaside", false, true, true, true},
          Case{"SWAYSOCK", "/sway", false, false, true, true},
          Case{"NIRI_SOCKET", "/niri", false, true, true, false},
          Case{"HYPRLAND_INSTANCE_SIGNATURE", "/hypr/x/.socket2.sock", false, true, true, false}}) {
        std::filesystem::create_directories(folder.path + "/hypr/x");
        const Server socket(*loop, folder.path + item.path +
                                       (std::string_view(item.path).empty() ? "/unused" : ""));
        variables = {{"XDG_RUNTIME_DIR", folder.path},
                     {item.variable, item.path == std::string_view("/hypr/x/.socket2.sock")
                                         ? "x"
                                         : folder.path + item.path}};
        begin();
        for (int checked = 0; checked < 2; ++checked) {
            EXPECT_TRUE(desktop.supports(Feature::fullscreen));
            EXPECT_EQ(desktop.supports(Feature::minimize), item.minimize) << item.variable;
            EXPECT_EQ(desktop.supports(Feature::maximize), item.maximize) << item.variable;
            EXPECT_EQ(desktop.supports(Feature::window_workspace), item.workspace) << item.variable;
            EXPECT_EQ(desktop.supports(Feature::sandbox), item.sandbox) << item.variable;
            // The first use checks whether the variable is right.
            read_windows();
        }
        reader = {};
        Reactor::stop_unused_services();
        backend.reset();
    }
    // The variable is there, but the socket is not.
    variables = {{"SWAYSOCK", folder.path + "/gone"}};
    begin();
    EXPECT_FALSE(desktop.supports(Feature::minimize));
    read_windows();
    EXPECT_TRUE(desktop.supports(Feature::minimize));
    EXPECT_FALSE(desktop.supports(Feature::window_workspace));
}

} // namespace
} // namespace minnow::desktop
