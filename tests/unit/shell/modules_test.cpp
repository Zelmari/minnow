#include "fixture.hpp"
#include "unit/desktop/window_server.hpp"

namespace minnow::shell {
namespace {

std::string config(std::string_view text) {
    return R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        ui.bar { id = "main", height = 30, content = function()
          return ui.text { function() return )" +
           std::string(text) + R"( end }
        end }
    )";
}

constexpr std::string_view titles = R"((function()
    local names = {}
    for _, window in ipairs(require("minnow.windows").all) do names[#names + 1] = window.title end
    return table.concat(names, " ")
end)())";
constexpr std::string_view places = R"(#require("minnow.workspaces").all)";

class ModulesTest : public ShellTest {
  protected:
    ModulesTest() { program = MINNOW; }
    ~ModulesTest() override {
        shell.reset();
        compositor.reset(); // it still tells the server about its end
    }

    void change(std::string_view text) {
        const int before = shell->reloads();
        write(text);
        until([&] { return shell->reloads() != before; });
        settle();
    }
    bool shows(std::string_view text) const {
        return shell->config()->windows().shown().front().view.scene()->tree().dump().contains(
            "\"" + std::string(text) + "\"");
    }

    test::WindowServer server{*compositor};
};

TEST_F(ModulesTest, OnlyRunWhileAConfigUsesThem) {
    server.open("mail");
    start(config("'nothing'"));
    EXPECT_FALSE(server.control);
    EXPECT_FALSE(server.places);

    change(config(titles));
    until([this] { return shows("mail"); });
    EXPECT_TRUE(server.control);
    EXPECT_FALSE(server.places);
    server.open("music");
    until([this] { return shows("mail music"); });

    // The next config goes on with the same list.
    auto *list = server.control;
    change(config("'Open: ' .. " + std::string(titles)));
    EXPECT_TRUE(shows("Open: mail music"));
    EXPECT_EQ(server.control, list);

    // Unused parts stop after a few seconds, which this does not wait for.
    change(config(places));
    Reactor::stop_unused_services();
    until([this] { return !server.control && server.places; });
    change(config("'nothing'"));
    Reactor::stop_unused_services();
    until([this] { return !server.places; });
}

TEST_F(ModulesTest, BrokenConfigDoesNotStopTheOldOne) {
    server.open("mail");
    start(config(titles));
    until([this] { return shows("mail"); });
    auto *list = server.control;
    change("error('no')");
    messages.clear();
    EXPECT_EQ(server.control, list);
    server.open("music");
    until([this] { return shows("mail music"); });
}

} // namespace
} // namespace minnow::shell
