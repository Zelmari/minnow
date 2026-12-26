#include "adapter.hpp"

#include <cstring>

namespace minnow::desktop {
namespace {

enum Type : std::uint32_t {
    run_command = 0,
    subscribe = 2,
    get_tree = 4,
    workspace_event = 0x80000000,
    window_event = 0x80000003,
};

// Recorded from Sway 1.12, with some of the fields that are not used.
std::string window_node(int id, const char *name, const char *identifier,
                        const char *more = R"("sandbox_engine":null,"sandbox_app_id":null)",
                        const char *urgent = "false") {
    return R"({"id":)" + std::to_string(id) +
           R"(,"type":"con","orientation":"none","percent":1.0,)" + R"("urgent":)" + urgent +
           R"(,"marks":[],"focused":false,"layout":"none","name":")" + name +
           R"(","window":null,"nodes":[],"floating_nodes":[],"focus":[],"pid":4242,)" +
           R"("app_id":"foot","foreign_toplevel_identifier":")" + identifier +
           R"(","visible":true,"shell":"xdg_shell",)" + more + "}";
}
std::string workspace_node(int id, const char *name, const std::string &nodes,
                           const std::string &floating = "") {
    return R"({"id":)" + std::to_string(id) + R"(,"type":"workspace","urgent":false,"name":")" +
           name + R"(","num":-1,"output":"DP-1","nodes":[)" + nodes + R"(],"floating_nodes":[)" +
           floating + "]}";
}
std::string tree(const std::string &workspaces, const std::string &scratchpad = "") {
    return R"({"id":1,"type":"root","name":"root","nodes":[{"id":2147483647,"type":"output",)"
           R"("name":"__i3","nodes":[)" +
           workspace_node(2147483646, "__i3_scratch", "", scratchpad) +
           R"(],"floating_nodes":[]},{"id":3,"type":"output","name":"DP-1","nodes":[)" +
           workspaces + R"(],"floating_nodes":[]}],"floating_nodes":[]})";
}

class SwayTest : public AdapterTest {
  protected:
    SwayTest() {
        server.on_receive = [this](Server::Client &client) {
            // Splits what the adapter sent into requests.
            while (client.received.size() >= 14) {
                std::uint32_t size, type;
                std::memcpy(&size, client.received.data() + 6, 4);
                std::memcpy(&type, client.received.data() + 10, 4);
                if (client.received.size() < 14 + size) {
                    break;
                }
                requests.push_back(std::to_string(type) + ":" + client.received.substr(14, size));
                client.received.erase(0, 14 + size);
            }
        };
    }
    void start(const std::string &answer) {
        requests.clear();
        connect(Compositor::Kind::sway, folder.path + "/socket");
        until([&] { return requests.size() == 2; });
        send(subscribe, R"({"success": true})");
        send(get_tree, answer);
        until([&] { return changes != 0 || ended; });
    }
    void send(std::uint32_t type, std::string_view body) {
        const auto size = static_cast<std::uint32_t>(body.size());
        std::string message = "i3-ipc";
        message.append(reinterpret_cast<const char *>(&size), 4);
        message.append(reinterpret_cast<const char *>(&type), 4);
        message.append(body);
        // The same thread has to read it, so not more than fits at once.
        constexpr std::size_t part = 65536;
        for (std::size_t sent = 0; sent < message.size(); sent += part) {
            if (sent != 0) {
                loop->turn({});
            }
            Server::send(*server.last(), std::string_view(message).substr(sent, part));
        }
    }
    void window(const char *change, int id, bool urgent = false) {
        send(window_event, R"({"change":")" + std::string(change) + R"(","container":{"id":)" +
                               std::to_string(id) + R"(,"type":"con","urgent":)" +
                               (urgent ? "true" : "false") + "}}");
        settle();
    }
    std::size_t trees_asked() const {
        return static_cast<std::size_t>(std::ranges::count(requests, "4:"));
    }

    Server server{*loop, folder.path + "/socket"};
    std::vector<std::string> requests;
    const std::string two_windows =
        tree(workspace_node(5, "1", window_node(7, "one", "cd83")) + "," +
                 workspace_node(10, "web stuff",
                                R"({"id":11,"type":"con","name":null,"nodes":[)" +
                                    window_node(8, "two", "3a17",
                                                R"("sandbox_engine":"org.flatpak",)"
                                                R"("sandbox_app_id":"org.example.App")",
                                                "true") +
                                    R"(],"floating_nodes":[]})"),
             window_node(9, "pad", "9999"));
};

TEST_F(SwayTest, ReadsTheTree) {
    start(two_windows);
    EXPECT_EQ(requests, (std::vector<std::string>{R"(2:["window","workspace"])", "4:"}));
    ASSERT_EQ(compositor->windows().size(), 3U);
    ASSERT_EQ(compositor->workspaces().size(), 2U);
    EXPECT_EQ(workspace_of(7), "1");
    EXPECT_EQ(AdapterTest::window(7)->identifier, "cd83");
    // Inside a container of a workspace.
    EXPECT_EQ(workspace_of(8), "web stuff");
    EXPECT_TRUE(AdapterTest::window(8)->attention);
    EXPECT_EQ(AdapterTest::window(8)->sandbox, "org.example.App");
    EXPECT_EQ(workspace_of(9), "none");
}

TEST_F(SwayTest, AsksAgainOnlyForWhatCanMoveAWindow) {
    start(two_windows);
    window("title", 7);
    window("mark", 7);
    window("floating", 7);
    window("fullscreen_mode", 7);
    send(workspace_event, R"({"change":"urgent","current":{"id":5}})");
    settle();
    EXPECT_EQ(trees_asked(), 1U);
    EXPECT_EQ(changes, 1);

    window("move", 7);
    EXPECT_EQ(trees_asked(), 2U);
    send(get_tree, tree(workspace_node(5, "1", "") + "," +
                        workspace_node(6, "2", window_node(7, "one", "cd83"))));
    settle();
    EXPECT_EQ(workspace_of(7), "2");
    EXPECT_EQ(workspace_of(8), "gone");
    EXPECT_EQ(changes, 2);

    compositor->window_shown();
    settle();
    EXPECT_EQ(trees_asked(), 3U);
}

TEST_F(SwayTest, AsksOnceForManyEvents) {
    start(two_windows);
    window("move", 7);
    window("focus", 7);
    window("new", 12);
    send(workspace_event, R"({"change":"init","current":{"id":6}})");
    settle();
    EXPECT_EQ(trees_asked(), 2U);
    // This answer can be older than the last event.
    send(get_tree, two_windows);
    settle();
    EXPECT_EQ(trees_asked(), 3U);
    send(get_tree, two_windows);
    settle();
    EXPECT_EQ(trees_asked(), 3U);
    // The same tree is no change.
    EXPECT_EQ(changes, 1);
}

TEST_F(SwayTest, AppliesClosingAndUrgencyAtOnce) {
    start(two_windows);
    window("urgent", 7, true);
    EXPECT_TRUE(AdapterTest::window(7)->attention);
    window("urgent", 8, false);
    EXPECT_FALSE(AdapterTest::window(8)->attention);
    window("close", 7);
    EXPECT_EQ(workspace_of(7), "gone");
    window("close", 7);
    EXPECT_EQ(changes, 4);
    EXPECT_EQ(trees_asked(), 1U);
}

TEST_F(SwayTest, QuotesTheWorkspaceItMovesTo) {
    start(tree(workspace_node(5, R"(a \"b\" \\ ; exit)", window_node(7, "one", "cd83"))));
    requests.clear();
    EXPECT_FALSE(compositor->move(7, "missing", "DP-1"));
    EXPECT_FALSE(compositor->move(7, "", "DP-1"));
    compositor->move(7, R"(a "b" \ ; exit)", "DP-1");
    settle();
    EXPECT_EQ(requests,
              (std::vector<std::string>{R"(0:[con_id=7] move --no-auto-back-and-forth container )"
                                        R"(to workspace "a \"b\" \\ ; exit")"}));
    send(run_command, R"([{"success":false,"parse_error":true,"error":"no"}])");
    settle();
    EXPECT_FALSE(ended);
}

TEST_F(SwayTest, OldVersionsHaveNoIdentifiers) {
    start(tree(workspace_node(5, "1", R"({"id":7,"type":"con","name":"x","app_id":"foot"})")));
    EXPECT_TRUE(compositor->windows().empty());
    EXPECT_EQ(compositor->workspaces().size(), 1U);
}

TEST_F(SwayTest, NamesThatAreNotFitToShowAreLeftOut) {
    start(tree(workspace_node(5, R"(a\u0007b)", window_node(7, "one", "cd83"))));
    EXPECT_EQ(workspace_of(7), "");
}

TEST_F(SwayTest, DeepTreesAreFine) {
    constexpr int levels = 300000;
    std::string inner;
    for (int i = 0; i < levels; ++i) {
        inner += R"({"nodes":[)";
    }
    inner += window_node(7, "one", "cd83");
    for (int i = 0; i < levels; ++i) {
        inner += "]}";
    }
    start(tree(workspace_node(5, "1", inner)));
    EXPECT_EQ(workspace_of(7), "1");
}

TEST_F(SwayTest, EndsWithTheConnectionOrWithNonsense) {
    start(two_windows);
    Server::close(*server.last());
    until([&] { return ended.has_value(); });
    EXPECT_FALSE(*ended);
    start("not json");
    ASSERT_TRUE(ended);
    EXPECT_TRUE(*ended);
}

TEST_F(SwayTest, SurvivesDamagedMessages) {
    std::mt19937 random(7);
    for (int i = 0; i < 300; ++i) {
        start(damage(two_windows, random));
        for (int j = 0; j < 5 && !ended; ++j) {
            if (random() % 2 == 0) {
                send(get_tree, damage(two_windows, random));
            } else {
                send(window_event,
                     damage(R"({"change":"urgent","container":{"id":7,"urgent":true}})", random));
            }
            loop->turn({});
            loop->turn({});
        }
        survived += ended ? 0 : 1;
    }
    EXPECT_GT(survived, 100);
}

} // namespace
} // namespace minnow::desktop
