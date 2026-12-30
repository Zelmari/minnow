#include "adapter.hpp"

namespace minnow::desktop {
namespace {

// The messages are those from docs/ipc.md in Seaside.
constexpr std::string_view windows =
    R"({"v":1,"id":2,"seq":57,"ok":true,"result":{"windows":[)"
    R"({"id":12,"title":"notes.txt","app_id":"org.example.Editor","icon_name":null,)"
    R"("has_icon_bitmap":false,"workspace_id":2,"output_id":"out-1",)"
    R"("identifier":"3f2a9c51d07be84692ac04be71d5f038",)"
    R"("sandbox":{"engine":"org.flatpak","app_id":"org.example.Editor"},"mapped":true,)"
    R"("floating":false,"fullscreen":false,"maximized":false,"pinned":false,)"
    R"("always_on_top":false,"attention":false},)"
    R"({"id":13,"title":"","app_id":"foot","workspace_id":null,"workspace_name":"scratchpad",)"
    R"("identifier":"77","sandbox":null,"mapped":true,"attention":true},)"
    R"({"id":14,"title":"","app_id":"","workspace_id":null,"identifier":null,"sandbox":null,)"
    R"("mapped":false,"attention":false}]}})"
    "\n";

class SeasideTest : public AdapterTest {
  protected:
    void start(std::string_view answer = windows) {
        connect(Compositor::Kind::seaside, folder.path + "/socket");
        until([&] { return server.last() && count(server.last()->received, "\n") == 3; });
        send("{\"v\":1,\"id\":1,\"seq\":57,\"ok\":true,\"result\":{\"events\":[]}}\n");
        send(answer);
        until([&] { return changes != 0 || ended; });
    }
    void send(std::string_view text) { Server::send(*server.last(), text); }
    void event(int seq, const char *name, const char *data) {
        send(R"({"v":1,"event":")" + std::string(name) + R"(","seq":)" + std::to_string(seq) +
             R"(,"data":)" + data + "}\n");
        settle();
    }
    Server server{*loop, folder.path + "/socket"};
};

TEST_F(SeasideTest, ReadsTheWindows) {
    start();
    EXPECT_NE(server.last()->received.find(
                  R"("events":["window.mapped","window.unmapped","window.destroyed",)"),
              std::string::npos);
    EXPECT_NE(server.last()->received.find(R"("method":"query.windows")"), std::string::npos);
    ASSERT_EQ(compositor->windows().size(), 2U);
    EXPECT_EQ(window(12)->identifier, "3f2a9c51d07be84692ac04be71d5f038");
    EXPECT_EQ(window(12)->sandbox, "org.example.Editor");
    EXPECT_FALSE(window(12)->attention);
    EXPECT_EQ(workspace_of(12), "2");
    EXPECT_EQ(workspace_of(13), "none");
    EXPECT_TRUE(window(13)->attention);
    EXPECT_EQ(window(13)->sandbox, "");
}

TEST_F(SeasideTest, FollowsEvents) {
    start();
    event(58, "window.changed", R"({"window_id":12,"workspace_id":10,"attention":true})");
    EXPECT_EQ(workspace_of(12), "10");
    EXPECT_TRUE(window(12)->attention);
    EXPECT_EQ(window(12)->identifier, "3f2a9c51d07be84692ac04be71d5f038");
    event(59, "window.mapped",
          R"({"window_id":20,"workspace_id":1,"identifier":"aa","mapped":true,"attention":false})");
    EXPECT_EQ(workspace_of(20), "1");
    event(60, "window.unmapped", R"({"window_id":20})");
    EXPECT_EQ(workspace_of(20), "gone");
    event(61, "window.destroyed", R"({"window_id":12})");
    EXPECT_EQ(workspace_of(12), "gone");
    EXPECT_EQ(changes, 5);
}

TEST_F(SeasideTest, IgnoresWhatItAlreadyKnowsOrDoesNotKnow) {
    start();
    // The query was answered at 57, so this is older.
    event(57, "window.destroyed", R"({"window_id":12})");
    EXPECT_EQ(workspace_of(12), "2");
    event(58, "window.changed", R"({"window_id":12,"workspace_id":2,"attention":false})");
    event(59, "window.changed", R"({"window_id":99,"workspace_id":2,"attention":false})");
    event(60, "window.sings", R"({"window_id":12,"song":[1,2,3]})");
    event(61, "window.destroyed", R"({"window_id":"12"})");
    event(62, "window.destroyed", "null");
    EXPECT_EQ(changes, 1);
    EXPECT_FALSE(ended);
}

TEST_F(SeasideTest, EventsBeforeTheAnswerAreNotLost) {
    connect(Compositor::Kind::seaside, folder.path + "/socket");
    until([&] { return server.last() && count(server.last()->received, "\n") == 3; });
    event(56, "window.destroyed", R"({"window_id":12})");
    EXPECT_EQ(changes, 0);
    send(windows);
    until([&] { return changes == 1; });
    EXPECT_EQ(workspace_of(12), "2");
}

TEST_F(SeasideTest, MovesInTheBackgroundIfItCan) {
    start();
    server.last()->received.clear();
    compositor->move(12, "5", "DP-1");
    settle();
    EXPECT_EQ(server.last()->received, R"({"v":1,"id":4,"method":"action.window_move_background",)"
                                       R"("params":{"window_id":12,"workspace_id":5}})"
                                       "\n");
    send("{\"v\":1,\"id\":4,\"seq\":58,\"ok\":true,\"result\":{\"accepted\":true,\"changed\":true}}"
         "\n");
    settle();
    EXPECT_EQ(count(server.last()->received, "\n"), 1U);

    // One of the workspaces is on the screen.
    compositor->move(12, "6", "DP-1");
    settle();
    server.last()->received.clear();
    send("{\"v\":1,\"id\":5,\"seq\":58,\"ok\":false,\"error\":{\"code\":\"invalid_state\"}}\n");
    settle();
    EXPECT_EQ(server.last()->received, R"({"v":1,"id":6,"method":"action.window_to_workspace",)"
                                       R"("params":{"window_id":12,"workspace_id":6}})"
                                       "\n");
}

TEST_F(SeasideTest, DoesNotRepeatOtherFailuresOrMoveToOddNames) {
    start();
    server.last()->received.clear();
    compositor->move(12, "scratchpad", "");
    compositor->move(12, "", "");
    compositor->move(12, "3 ", "");
    compositor->move(12, "-3", "");
    settle();
    EXPECT_EQ(server.last()->received, "");
    compositor->move(12, "3", "");
    settle();
    send("{\"v\":1,\"id\":4,\"seq\":58,\"ok\":false,\"error\":{\"code\":\"no_target\"}}\n");
    settle();
    EXPECT_EQ(count(server.last()->received, "\n"), 1U);
    EXPECT_FALSE(ended);
}

// Every monitor has its own workspaces 1 to 10.
constexpr std::string_view two_outputs =
    R"({"v":1,"id":3,"seq":57,"ok":true,"result":{"outputs":[)"
    R"({"id":"out-1","connector":"DP-1","connected":true,"enabled":true},)"
    R"({"id":"out-2","connector":"HDMI-A-1","connected":true,"enabled":true}]}})"
    "\n";

TEST_F(SeasideTest, KeepsTheWorkspacesOfEachMonitorApart) {
    start();
    EXPECT_NE(server.last()->received.find(R"("method":"query.outputs")"), std::string::npos);
    EXPECT_EQ(compositor->workspaces().size(), 10U);
    EXPECT_EQ(compositor->workspaces().front().monitor, "");
    send(two_outputs);
    until([&] { return changes == 2; });
    ASSERT_EQ(compositor->workspaces().size(), 20U);
    EXPECT_EQ(compositor->workspaces()[2].monitor, "DP-1");
    EXPECT_EQ(compositor->workspaces()[12].monitor, "HDMI-A-1");
    EXPECT_EQ(compositor->workspaces()[12].name, "3");

    event(58, "window.changed",
          R"({"window_id":12,"workspace_id":3,"output_id":"out-2","attention":false})");
    const auto *found = window(12);
    ASSERT_TRUE(found && found->workspace);
    EXPECT_EQ(*found->workspace, compositor->workspaces()[12].key);
    EXPECT_NE(*found->workspace, compositor->workspaces()[2].key);

    server.last()->received.clear();
    compositor->move(12, "4", "HDMI-A-1");
    settle();
    EXPECT_EQ(server.last()->received, R"({"v":1,"id":4,"method":"action.window_move_background",)"
                                       R"("params":{"window_id":12,"workspace_id":4,)"
                                       R"("output_id":"out-2"}})"
                                       "\n");

    // An unplugged monitor takes its workspaces along, after Seaside is asked.
    server.last()->received.clear();
    event(59, "output.changed", R"({"output_id":"out-2","connected":false})");
    EXPECT_NE(server.last()->received.find(R"("method":"query.outputs")"), std::string::npos);
    send(R"({"v":1,"id":5,"seq":59,"ok":true,"result":{"outputs":[)"
         R"({"id":"out-1","connector":"DP-1","connected":true,"enabled":true},)"
         R"({"id":"out-2","connector":"HDMI-A-1","connected":false,"enabled":false}]}})"
         "\n");
    until([&] { return compositor->workspaces().size() == 10U; });
    EXPECT_EQ(compositor->workspaces().front().monitor, "");
}

TEST_F(SeasideTest, EndsWithTheConnection) {
    start();
    Server::close(*server.last());
    until([&] { return ended.has_value(); });
    EXPECT_FALSE(*ended);
}

TEST_F(SeasideTest, GivesUpOnAnotherProtocol) {
    for (const std::string_view answer :
         {"hello\n", "[]\n",
          "{\"v\":2,\"id\":2,\"seq\":1,\"ok\":false,\"error\":{\"code\":\"unsupported_version\"}}"
          "\n",
          "{\"v\":1,\"id\":1,\"ok\":false,\"error\":{\"code\":\"invalid_params\"}}\n"}) {
        start(answer);
        ASSERT_TRUE(ended) << answer;
        EXPECT_TRUE(*ended) << answer;
    }
}

TEST_F(SeasideTest, SurvivesDamagedMessages) {
    const std::string events[] = {
        R"({"v":1,"event":"window.changed","seq":99,"data":{"window_id":12,"workspace_id":3,"attention":true}})",
        R"({"v":1,"event":"window.mapped","seq":99,"data":{"window_id":21,"workspace_id":1,"identifier":"b","sandbox":{"engine":"x","app_id":"y"},"mapped":true,"attention":false}})",
        R"({"v":1,"id":9,"seq":58,"ok":false,"error":{"code":"invalid_state"}})"};
    std::mt19937 random(7);
    for (int i = 0; i < 300; ++i) {
        start(damage(std::string(windows), random) + "\n" + std::string(windows));
        for (int j = 0; j < 5 && !ended; ++j) {
            send(damage(events[random() % 3], random) + "\n");
            loop->turn({});
            loop->turn({});
        }
        survived += ended ? 0 : 1;
    }
    EXPECT_GT(survived, 100);
}

} // namespace
} // namespace minnow::desktop
