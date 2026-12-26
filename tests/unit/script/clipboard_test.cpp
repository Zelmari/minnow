#include "desktop/clipboard.hpp"

#include "fixture.hpp"
#include "script/types.hpp"
#include "support/compositor.hpp"

namespace minnow::script {
namespace {

class ClipboardModuleTest : public ScriptTest {
  protected:
    void SetUp() override {
        ScriptTest::SetUp();
        compositor = std::make_unique<test::Compositor>(*loop, test::Compositor::Options{});
        connection = std::move(*wayland::Connection::connect(*loop, compositor->connect()));
        wait_for([this] { return connection->ready(); });
        modules->provide(Clipboard_type, [this] {
            return std::make_unique<desktop::ClipboardHistory>(*connection);
        });
    }
    void TearDown() override {
        ScriptTest::TearDown();
        connection.reset();
        EXPECT_EQ(compositor->faults, std::vector<std::string>());
    }
    void copy(std::map<std::string, std::string> data) {
        compositor->offer(std::move(data));
        settle();
    }
    void settle() {
        for (int i = 0; i < 6; ++i) {
            bool done = false;
            connection->after_sync([&] { done = true; });
            wait_for([&] { return done; });
        }
        Reactor::run_effects();
    }

    std::unique_ptr<test::Compositor> compositor;
    std::unique_ptr<wayland::Connection> connection;
    const std::string begin = "local clipboard = require('minnow.clipboard')\n";
};

TEST_F(ClipboardModuleTest, ShowsAndChangesTheHistory) {
    ASSERT_TRUE(run(begin + R"(
        require("minnow").watch(function()
          local line = ""
          for _, entry in ipairs(clipboard.entries) do
            line = line .. " [" .. (entry.picture and entry.type or entry.preview) .. "]"
          end
          print(#clipboard.entries .. line)
        end)
    )")) << all_problems();
    settle();
    copy({{"text/plain", "one"}});
    copy({{"text/plain", "password"}, {"x-kde-passwordManagerHint", "secret"}});
    copy({{"image/png", "a picture"}});
    EXPECT_EQ(printed, "0\n1 [one]\n2 [image/png] [one]\n");

    printed.clear();
    ASSERT_TRUE(run(begin + R"(
        local picture, text = clipboard.entries[1], clipboard.entries[2]
        print(picture.text, picture.picture:match("^memory:%d+$") ~= nil, picture.size)
        print(text.text, text.picture, text.type, os.time() - text.time < 60)
        print(clipboard.current == picture, clipboard.available, clipboard.limit)
        text:copy()
    )")) << all_problems();
    EXPECT_EQ(printed, "nil\ttrue\t9\none\tnil\ttext/plain\ttrue\ntrue\ttrue\t50\n");
    printed.clear();
    settle();
    EXPECT_EQ(printed, "2 [one] [image/png]\n");
    EXPECT_EQ(all_problems(), "");
}

// An entry goes while its own function runs.
TEST_F(ClipboardModuleTest, EntriesCanGo) {
    ASSERT_TRUE(run(begin + "require('minnow').watch(function() print(#clipboard.entries) end)"));
    settle();
    copy({{"text/plain", "one"}});
    copy({{"text/plain", "two"}});
    printed.clear();
    ASSERT_TRUE(run(begin + R"(
        local two, one = clipboard.entries[1], clipboard.entries[2]
        one:remove()
        two:remove()
        print(#clipboard.entries, clipboard.current)
        print(two.exists, pcall(function() return two.size end))
    )")) << all_problems();
    EXPECT_TRUE(printed.starts_with("0\tnil\nfalse\tfalse\tconfig.lua:7: ")) << printed;
    EXPECT_NE(printed.find("is gone"), std::string::npos) << printed;
    settle();
    EXPECT_TRUE(compositor->clipboard.empty());

    printed.clear();
    ASSERT_TRUE(run(begin + "clipboard.copy('from Lua')")) << all_problems();
    settle();
    ASSERT_TRUE(run(begin + "print(clipboard.current.text)\n"
                            "clipboard.clear()\n"
                            "print(clipboard.current)"))
        << all_problems();
    EXPECT_EQ(printed, "1\nfrom Lua\nnil\n0\n");
}

} // namespace
} // namespace minnow::script
