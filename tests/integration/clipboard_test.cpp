#include "desktop/clipboard.hpp"
#include "integration/compositor.hpp"

#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace minnow::desktop {
namespace {

using namespace std::chrono_literals;
using test::RealCompositor;

// Copies and pastes with wl-clipboard, on each compositor.
class RealClipboardTest : public testing::TestWithParam<const char *> {
  protected:
    void SetUp() override {
        const std::string name = GetParam();
        for (const auto *program : {GetParam(), "sway", "wl-copy", "wl-paste"}) {
            if (!RealCompositor::installed(program)) {
                GTEST_SKIP() << program << " is not installed";
            }
        }
        if (name == "niri") {
            ASSERT_TRUE(outer.start_sway()) << outer.log();
            ASSERT_TRUE(compositor.start_niri(outer, "")) << compositor.log();
        } else {
            ASSERT_TRUE(name == "sway" ? compositor.start_sway() : compositor.start_labwc(""))
                << compositor.log();
        }
        auto connected = wayland::Connection::connect(*loop, compositor.socket().c_str());
        ASSERT_TRUE(connected) << connected.error().message;
        connection = std::move(*connected);
        history = std::make_unique<ClipboardHistory>(*connection);
        hold = Source::Hold(*history);
        until([&] { return history->available(); });
    }
    void TearDown() override {
        if (HasFailure()) {
            std::fprintf(stderr, "%s\n", compositor.log().c_str());
        }
        hold = {};
        history.reset();
    }
    void until(const std::function<bool()> &condition) {
        const auto deadline = Loop::Clock::now() + 20s;
        while (!condition()) {
            ASSERT_LT(Loop::Clock::now(), deadline) << "nothing happened";
            loop->turn(20ms);
        }
    }
    void shell(const std::string &line) { EXPECT_TRUE(compositor.run({"sh", "-c", line})) << line; }
    std::string current() const {
        auto *entry = history->current();
        return entry ? entry->text().value_or(entry->type()) : "nothing";
    }
    std::string pasted(const std::string &arguments = "") {
        const auto file = compositor.folder() + "/pasted";
        shell("rm -f '" + file + "'; (wl-paste --no-newline " + arguments + " > '" + file +
              ".new'; mv '" + file + ".new' '" + file + "') > /dev/null 2>&1 &");
        std::ifstream stream;
        until([&] {
            stream.open(file, std::ios::binary);
            return stream.is_open();
        });
        return {std::istreambuf_iterator(stream), {}};
    }

    std::unique_ptr<Loop> loop = std::move(*Loop::create());
    Reactor reactor{*loop};
    RealCompositor outer, compositor;
    std::unique_ptr<wayland::Connection> connection;
    std::unique_ptr<ClipboardHistory> history;
    Source::Hold hold;
};

TEST_P(RealClipboardTest, CopiesAndPastes) {
    shell("printf 'from outside' | wl-copy > /dev/null 2>&1");
    until([&] { return current() == "from outside"; });
    shell("printf 'my password' | wl-copy --sensitive > /dev/null 2>&1");
    until([&] { return current() == "nothing"; });
    shell("printf 'not really a picture' | wl-copy --type image/png > /dev/null 2>&1");
    until([&] { return current() == "image/png"; });
    EXPECT_EQ(history->entries().size(), 2U) << "the password was kept";

    // Another program gets what Minnow copies.
    ASSERT_TRUE(history->copy("from Minnow"));
    until([&] { return current() == "from Minnow"; });
    EXPECT_EQ(pasted(), "from Minnow");
    ASSERT_TRUE(history->entries()[1]->copy());
    until([&] { return current() == "image/png"; });
    EXPECT_EQ(pasted("--type image/png"), "not really a picture");

    shell("wl-copy --clear");
    until([&] { return current() == "nothing"; });
    ASSERT_EQ(history->entries().size(), 3U);
    // 3 MB take many turns.
    shell("head -c 3000000 /dev/zero | tr '\\0' x | wl-copy > /dev/null 2>&1");
    until([&] { return current().size() == 3000000; });
    history->clear();
    // The other program can be faster than the message to the compositor.
    until([&] { return pasted().empty(); });
}

INSTANTIATE_TEST_SUITE_P(, RealClipboardTest, testing::Values("sway", "labwc", "niri"),
                         [](const auto &name) { return std::string(name.param); });

} // namespace
} // namespace minnow::desktop
