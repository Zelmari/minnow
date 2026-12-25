#include "adapter.hpp"

#include <map>

namespace minnow::desktop {
namespace {

// Made from Hyprland's documentation and source. No test has seen a real one.
std::string row(const char *address, const char *stable, const char *workspace,
                const char *id = R"("id":1,)") {
    return R"({"address":")" + std::string(address) +
           R"(","mapped":true,"hidden":false,"at":[0,0],"size":[800,600],"workspace":{)" + id +
           R"("name":")" + workspace +
           R"("},"floating":false,"monitor":0,"class":"foot","title":"a \"title\"",)"
           R"("pid":4242,"xwayland":false,"focusHistoryID":0,"stableId":")" +
           stable + R"("})";
}

class HyprlandTest : public AdapterTest {
  protected:
    HyprlandTest() {
        requests.on_receive = [this](Server::Client &client) {
            asked.push_back(client.received);
            if (const auto answer = answers.find(client.received); answer != answers.end()) {
                Server::send(client, answer->second);
                Server::close(client);
            } else if (client.received.starts_with("dispatch ")) {
                Server::send(client, "ok");
                Server::close(client);
            }
        };
    }
    void start() {
        connect(Compositor::Kind::hyprland, folder.path);
        until([&] { return changes != 0 || ended; });
    }
    void event(const std::string &text) {
        Server::send(*events.last(), text + "\n");
        settle();
    }
    std::size_t times_asked(const char *text) const {
        return static_cast<std::size_t>(std::ranges::count(asked, text));
    }

    Server events{*loop, folder.path + "/.socket2.sock"};
    Server requests{*loop, folder.path + "/.socket.sock"};
    std::vector<std::string> asked;
    std::map<std::string, std::string> answers{
        {"j/clients", "[" + row("0x55d0a1b2c3d0", "18000001", "1") + "," +
                          row("0x55d0a1b2ffff", "18000002", "special:magic", R"("id":-98,)") + "]"},
        {"j/status", R"({"configProvider": "hyprlang","backend": "drm"})"},
        {"j/workspaces", R"([{"id":1,"name":"1","monitor":"DP-1"},)"
                         R"({"id":3,"name":"mail","monitor":"DP-1"},)"
                         R"({"id":-1337,"name":"web","monitor":"DP-1"},)"
                         R"({"id":7,"name":"twin"},{"id":8,"name":"twin"}])"}};
    static constexpr std::uint64_t first = 0x55d0a1b2c3d0;
};

TEST_F(HyprlandTest, ReadsTheWindows) {
    start();
    ASSERT_EQ(compositor->windows().size(), 2U);
    EXPECT_EQ(window(first)->identifier, "18000001");
    EXPECT_EQ(workspace_of(first), "1");
    EXPECT_EQ(workspace_of(0x55d0a1b2ffff), "special:magic");
}

TEST_F(HyprlandTest, AsksAgainOnlyForWhatMovesWindows) {
    start();
    event("activewindow>>foot,>>odd, title");
    event("windowtitlev2>>55d0a1b2c3d0,title");
    event("workspacev2>>1,1");
    event("nonsense");
    event("");
    event(">>");
    EXPECT_EQ(times_asked("j/clients"), 1U);
    answers["j/clients"] = "[" + row("0x55d0a1b2c3d0", "18000001", "mail") + "]";
    event("movewindowv2>>55d0a1b2c3d0,3,mail");
    until([&] { return changes == 2; });
    EXPECT_EQ(workspace_of(first), "mail");
    EXPECT_EQ(compositor->windows().size(), 1U);
}

TEST_F(HyprlandTest, AsksOneAtATimeAndNotForEachEvent) {
    start();
    const auto answer = answers.extract("j/clients");
    event("openwindow>>55d0a1b2aaaa,1,foot,foot");
    event("openwindow>>55d0a1b2bbbb,1,foot,foot");
    event("movewindowv2>>55d0a1b2bbbb,1,1");
    EXPECT_EQ(times_asked("j/clients"), 2U);
    // The first answer can be older than the last event.
    answers["j/clients"] = answer.mapped();
    Server::send(*requests.last(), answer.mapped());
    Server::close(*requests.last());
    settle();
    EXPECT_EQ(times_asked("j/clients"), 3U);
    settle();
    EXPECT_EQ(times_asked("j/clients"), 3U);
    EXPECT_EQ(changes, 1);
}

TEST_F(HyprlandTest, AttentionEndsWithFocus) {
    start();
    event("urgent>>55d0a1b2c3d0");
    EXPECT_TRUE(window(first)->attention);
    // The answer to a question does not tell, so it stays.
    event("renameworkspace>>1,1");
    until([&] { return times_asked("j/clients") == 2; });
    settle();
    EXPECT_TRUE(window(first)->attention);
    event("activewindowv2>>55d0a1b2c3d0");
    EXPECT_FALSE(window(first)->attention);
    event("activewindowv2>>");
    event("closewindow>>55d0a1b2c3d0");
    EXPECT_EQ(workspace_of(first), "gone");
    EXPECT_EQ(changes, 4);
}

TEST_F(HyprlandTest, MovesWithTheOldSyntax) {
    start();
    compositor->move(first, "mail", "DP-1");
    until([&] { return times_asked("dispatch movetoworkspacesilent 3,address:0x55d0a1b2c3d0"); });
    compositor->move(first, "web", "DP-1");
    until([&] {
        return times_asked("dispatch movetoworkspacesilent name:web,address:0x55d0a1b2c3d0");
    });
    EXPECT_EQ(times_asked("j/status"), 1U);
    EXPECT_EQ(times_asked("dispatch movetoworkspacesilent 3,address:0x55d0a1b2c3d0"), 1U);
    // Nobody knows which twin is meant, and the other does not exist.
    const auto before = asked.size();
    compositor->move(first, "twin", "DP-1");
    compositor->move(first, "missing", "DP-1");
    until([&] { return asked.size() == before + 2; });
    settle();
    EXPECT_EQ(asked.size(), before + 2);
}

TEST_F(HyprlandTest, MovesWithTheLuaSyntax) {
    answers["j/status"] = R"({"configProvider": "lua","backend": "drm"})";
    answers["j/workspaces"] = R"([{"address":"3","id":3,"type":"numbered","name":"mail"},)"
                              R"({"address":"a\"]] b","type":"named","name":"odd"},)"
                              R"({"address":"special:magic","type":"special","name":"magic"}])";
    start();
    compositor->move(first, "mail", "");
    compositor->move(first, "odd", "");
    compositor->move(first, "magic", "");
    until([&] { return asked.size() == 8; });
    EXPECT_TRUE(times_asked(R"(dispatch hl.dsp.window.move({ workspace = "3", )"
                            R"(window = "address:0x55d0a1b2c3d0", follow = false }))"));
    EXPECT_TRUE(times_asked(R"(dispatch hl.dsp.window.move({ workspace = "name:a\"]] b", )"
                            R"(window = "address:0x55d0a1b2c3d0", follow = false }))"));
    EXPECT_TRUE(times_asked(R"(dispatch hl.dsp.window.move({ workspace = "special:magic", )"
                            R"(window = "address:0x55d0a1b2c3d0", follow = false }))"));
}

TEST_F(HyprlandTest, OldVersionsHaveNoIdentifiers) {
    answers["j/clients"] =
        R"([{"address":"0x55d0a1b2c3d0","workspace":{"id":1,"name":"1"},"title":"x"}])";
    start();
    EXPECT_TRUE(compositor->windows().empty());
}

TEST_F(HyprlandTest, EndsWithTheConnection) {
    start();
    Server::close(*events.last());
    until([&] { return ended.has_value(); });
    EXPECT_FALSE(*ended);
}

TEST_F(HyprlandTest, EndsWhenItNoLongerAnswers) {
    answers["j/clients"] = "";
    start();
    ASSERT_TRUE(ended);
    EXPECT_FALSE(*ended);
    answers["j/clients"] = "unknown request";
    start();
    ASSERT_TRUE(ended);
    EXPECT_TRUE(*ended);
}

TEST_F(HyprlandTest, MovingWithoutASocketEndsLater) {
    start();
    std::filesystem::remove(folder.path + "/.socket.sock");
    compositor->move(first, "mail", "");
    EXPECT_FALSE(ended);
    until([&] { return ended.has_value(); });
    EXPECT_FALSE(*ended);
}

TEST_F(HyprlandTest, SurvivesDamagedMessages) {
    std::mt19937 random(7);
    const auto good = answers;
    for (int i = 0; i < 300; ++i) {
        for (const auto &[question, answer] : good) {
            answers[question] = random() % 2 == 0 ? answer : damage(answer, random);
        }
        connect(Compositor::Kind::hyprland, folder.path);
        const auto clients = events.clients.size();
        until([&] { return events.clients.size() > clients || ended || changes != 0; });
        for (int j = 0; j < 5 && !ended; ++j) {
            if (events.last()) {
                Server::send(*events.last(),
                             damage("movewindowv2>>55d0a1b2c3d0,3,mail", random) + "\n");
                Server::send(*events.last(), damage("urgent>>55d0a1b2c3d0", random) + "\n");
            }
            if (compositor) {
                compositor->move(first, "mail", "");
            }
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
