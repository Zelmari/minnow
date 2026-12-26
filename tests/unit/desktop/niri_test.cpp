#include "adapter.hpp"

namespace minnow::desktop {
namespace {

// Recorded from niri 26.04. The second monitor is made up.
constexpr const char *workspaces =
    R"({"WorkspacesChanged":{"workspaces":[)"
    R"({"id":1,"idx":1,"name":"chat","output":"winit","is_urgent":false,"is_active":true,)"
    R"("is_focused":true,"active_window_id":null},)"
    R"({"id":2,"idx":2,"name":null,"output":"winit","is_urgent":false,"is_active":false,)"
    R"("is_focused":false,"active_window_id":null},)"
    R"({"id":6,"idx":2,"name":null,"output":"DP-2","is_urgent":false,"is_active":true,)"
    R"("is_focused":false,"active_window_id":null}]}})";
constexpr const char *no_windows = R"({"WindowsChanged":{"windows":[]}})";
constexpr const char *others =
    R"-({"KeyboardLayoutsChanged":{"keyboard_layouts":{"names":["English (US)"],"current_idx":0}}})-"
    "\n"
    R"({"OverviewOpenedOrClosed":{"is_open":false}})"
    "\n"
    R"({"ConfigLoaded":{"failed":false}})"
    "\n"
    R"({"CastsChanged":{"casts":[]}})"
    "\n"
    R"({"WorkspaceActiveWindowChanged":{"workspace_id":1,"active_window_id":2}})";
constexpr const char *opened =
    R"({"WindowOpenedOrChanged":{"window":{"id":2,"title":"one","app_id":"foot","pid":259182,)"
    R"("workspace_id":1,"is_focused":true,"is_floating":false,"is_urgent":false,)"
    R"("layout":{"pos_in_scrolling_layout":[1,1],"tile_size":[372.0,554.0],)"
    R"("window_size":[372,554],"tile_pos_in_workspace_view":null,)"
    R"("window_offset_in_tile":[0.0,0.0]},"focus_timestamp":{"secs":18518,"nanos":310686858}}}})";
constexpr const char *moved =
    R"({"WindowOpenedOrChanged":{"window":{"id":2,"title":"one","app_id":"foot","pid":259182,)"
    R"("workspace_id":6,"is_focused":true,"is_floating":false,"is_urgent":false}}})";

class NiriTest : public AdapterTest {
  protected:
    void start() {
        connect(Compositor::Kind::niri, folder.path + "/socket");
        until([&] { return server.last() && server.last()->received == "\"EventStream\"\n"; });
        events = server.last();
        event(R"({"Ok":"Handled"})");
        event(workspaces);
        EXPECT_EQ(changes, 0);
        event(no_windows);
        event(others);
    }
    void event(const std::string &text) {
        Server::send(*events, text + "\n");
        settle();
    }
    Server server{*loop, folder.path + "/socket"};
    Server::Client *events = nullptr;
};

TEST_F(NiriTest, FollowsTheEvents) {
    start();
    EXPECT_EQ(changes, 1);
    event(opened);
    ASSERT_EQ(compositor->windows().size(), 1U);
    EXPECT_EQ(window(2)->identifier, "2");
    EXPECT_EQ(workspace_of(2), "chat");
    event(moved);
    // An unnamed workspace is called by its number.
    EXPECT_EQ(workspace_of(2), "2");
    EXPECT_EQ(window(2)->workspace, 6U);
    event(R"({"WindowUrgencyChanged":{"id":2,"urgent":true}})");
    EXPECT_TRUE(window(2)->attention);
    event(R"({"WindowClosed":{"id":2}})");
    EXPECT_EQ(workspace_of(2), "gone");
    EXPECT_EQ(changes, 5);
}

TEST_F(NiriTest, IgnoresWhatChangesNothingOrIsUnknown) {
    start();
    event(opened);
    event(opened);
    event(R"({"WindowClosed":{"id":77}})");
    event(R"({"WindowClosed":{}})");
    event(R"({"WindowOpenedOrChanged":{"window":{"title":"no number"}}})");
    event(R"({"SomethingNew":{"a":[1,2,{"b":null}]}})");
    event(R"({"SomethingNew":null})");
    EXPECT_EQ(changes, 2);
    EXPECT_EQ(compositor->windows().size(), 1U);
    EXPECT_FALSE(ended);
}

TEST_F(NiriTest, MovesOverAnotherConnection) {
    start();
    event(opened);
    compositor->move(2, "2", "DP-2");
    compositor->move(2, "chat", "winit");
    until([&] { return server.clients.size() == 2 && count(server.last()->received, "\n") == 2; });
    EXPECT_EQ(server.last()->received,
              R"({"Action":{"MoveWindowToWorkspace":{"window_id":2,"reference":{"Id":6},)"
              R"("focus":false}}})"
              "\n"
              R"({"Action":{"MoveWindowToWorkspace":{"window_id":2,"reference":{"Id":1},)"
              R"("focus":false}}})"
              "\n");
    Server::send(*server.last(), "{\"Ok\":\"Handled\"}\n");
    settle();
    EXPECT_NE(server.last(), nullptr);
    // It closes after the last answer, and a new one opens for the next.
    Server::send(*server.last(), "{\"Err\":\"no such window\"}\n");
    until([&] { return server.last() == nullptr; });
    EXPECT_FALSE(events->closed);
    compositor->move(2, "2", "winit");
    until([&] { return server.clients.size() == 3 && !server.last()->received.empty(); });
    EXPECT_NE(server.last()->received.find(R"("Id":2)"), std::string::npos);
    Server::close(*server.last());
    settle();
    EXPECT_FALSE(ended);
}

TEST_F(NiriTest, MovesNowhereWithoutTheWorkspace) {
    start();
    EXPECT_FALSE(compositor->move(2, "2", "DP-3"));
    EXPECT_FALSE(compositor->move(2, "", "winit"));
    settle();
    EXPECT_EQ(server.clients.size(), 1U);
}

TEST_F(NiriTest, EndsWithTheConnectionOrWithNonsense) {
    start();
    Server::close(*events);
    until([&] { return ended.has_value(); });
    EXPECT_FALSE(*ended);
    for (const auto *answer :
         {R"({"Err":"error parsing request"})", "text", "[]", "{}", "\"Ok\""}) {
        const auto clients = server.clients.size();
        connect(Compositor::Kind::niri, folder.path + "/socket");
        until([&] { return server.clients.size() > clients; });
        Server::send(*server.last(), std::string(answer) + "\n");
        until([&] { return ended.has_value(); });
        EXPECT_TRUE(*ended) << answer;
    }
}

TEST_F(NiriTest, SurvivesDamagedMessages) {
    std::mt19937 random(7);
    const std::string all[] = {workspaces, no_windows, opened, moved};
    for (int i = 0; i < 300; ++i) {
        const auto clients = server.clients.size();
        connect(Compositor::Kind::niri, folder.path + "/socket");
        until([&] { return server.clients.size() > clients; });
        for (int j = 0; j < 8 && !ended; ++j) {
            Server::send(*server.last(), damage(all[random() % 4], random) + "\n");
            loop->turn({});
            loop->turn({});
        }
        survived += ended ? 0 : 1;
        compositor.reset();
    }
    EXPECT_GT(survived, 100);
}

} // namespace
} // namespace minnow::desktop
