#include "fixture.hpp"

namespace minnow::shell {
namespace {

using test::Surface;
using Role = Surface::Role;

class PopupTest : public ShellTest {
  protected:
    std::vector<Surface *> with_role(Role role) const {
        std::vector<Surface *> found;
        for (std::size_t i = 0; i < compositor->window_count(); ++i) {
            if (auto *window = compositor->window(i); window->role == role) {
                found.push_back(window);
            }
        }
        return found;
    }
    std::vector<Surface *> popups() const { return with_role(Role::popup); }
};

// A bar with a button that opens a menu, which has a button that opens another.
std::string menu(std::string_view position = "top", std::string_view options = "") {
    return R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local state = minnow.state { closed = 0, clicked = 0, left = 100 }
        local more = ui.popup { id = "more", attach_to = "item", side = "right", width = 80, height = 60,
          background = "#0000ff", content = function() return ui.row {} end }
        local menu = ui.popup { id = "menu", attach_to = "button", background = "#00ff00", )" +
           std::string(options) + R"(
          on_close = function() state.closed = state.closed + 1 end,
          content = function()
            return ui.column { width = 200, height = 100,
              ui.button { id = "item", width = 200, height = 20,
                          on_click = function() more:toggle() end },
              ui.entry { height = 30, autofocus = true, id = "entry",
                         on_change = function(text) state.text = text end },
            }
          end }
        ui.bar { id = "main", position = ")" +
           std::string(position) + R"(", height = 30, width = 30, background = "#ff0000",
          content = function()
            return ui.row {
              ui.button { id = "button", width = 40, height = 30,
                          margin_left = function() return state.left end,
                          on_click = function() menu:toggle() end },
              ui.button { width = 40, height = 30,
                          on_click = function() state.clicked = state.clicked + 1 end },
            }
          end }
        minnow.command("toggle", function() menu:toggle() end)
        minnow.command("closed", function() return tostring(state.closed) end)
        minnow.command("clicked", function() return tostring(state.clicked) end)
        minnow.command("text", function() return state.text end)
        minnow.command("move", function() state.left = 300 end)
    )";
}

TEST_F(PopupTest, OpensBesideItsElement) {
    start(menu());
    click(window("minnow-main"), 120, 10);
    ASSERT_EQ(popups().size(), 1U);
    const auto *popup = popups().front();
    EXPECT_EQ(popup->parent, &window("minnow-main"));
    EXPECT_EQ(popup->pixels, (wayland::Size{200, 100}));
    EXPECT_EQ(popup->pixel(5, 90), green);
    // Centered below the button, with the usual distance.
    EXPECT_EQ(popup->positioner.place(), (wayland::Area{100 + 20 - 100, 34, 200, 100}));
    EXPECT_TRUE(popup->grab) << "it was opened by a click";

    // The button closes it as well.
    click(window("minnow-main"), 120, 10);
    EXPECT_EQ(popups().size(), 0U);
    EXPECT_EQ(command("closed"), "1");
}

TEST_F(PopupTest, OpensAwayFromTheEdge) {
    start(menu("bottom"));
    command("toggle");
    ASSERT_EQ(popups().size(), 1U);
    EXPECT_FALSE(popups().front()->grab);
    EXPECT_EQ(popups().front()->positioner.place().y, -104);
}

TEST_F(PopupTest, ClosesWithAClickElsewhere) {
    start(menu());
    auto &bar = window("minnow-main");
    // In another program: the compositor ends the grab.
    click(bar, 120, 10);
    popups().at(0)->close();
    settle();
    EXPECT_EQ(popups().size(), 0U);
    EXPECT_EQ(command("closed"), "1");
    // In a window of the config, where the click still counts.
    click(bar, 120, 10);
    ASSERT_EQ(popups().size(), 1U);
    click(bar, 160, 10);
    EXPECT_EQ(popups().size(), 0U);
    EXPECT_EQ(command("closed"), "2");
    EXPECT_EQ(command("clicked"), "1");
    // Inside, it stays.
    click(bar, 120, 10);
    click(*popups().at(0), 100, 80);
    EXPECT_EQ(popups().size(), 1U);
}

TEST_F(PopupTest, MenusHaveMenus) {
    start(menu());
    auto &bar = window("minnow-main");
    click(bar, 120, 10);
    click(*popups().at(0), 50, 10);
    ASSERT_EQ(popups().size(), 2U);
    auto &second = *popups().at(1);
    EXPECT_EQ(second.parent, popups().at(0));
    EXPECT_EQ(second.positioner.place().x, 204);
    click(second, 10, 10);
    EXPECT_EQ(popups().size(), 2U) << "a click in the second one is not outside of the first";
    click(*popups().at(0), 100, 80);
    EXPECT_EQ(popups().size(), 1U) << "but the other way round it is";
    click(*popups().at(0), 50, 10);
    EXPECT_EQ(popups().size(), 2U);
    click(bar, 160, 10);
    EXPECT_EQ(popups().size(), 0U);
}

TEST_F(PopupTest, ShadowsDoNotMoveThem) {
    const std::string shadow = R"(shadow = { y = 4, blur = 8, color = "#000000" },)";
    start(menu("top", shadow));
    click(window("minnow-main"), 120, 10);
    auto &popup = *popups().at(0);
    // The same place as without a shadow.
    EXPECT_EQ(popup.positioner.place(), (wayland::Area{20, 34, 200, 100}));
    EXPECT_EQ(popup.geometry, (wayland::Area{13, 9, 200, 100}));
    EXPECT_EQ(popup.pixels, (wayland::Size{200 + 2 * 13, 9 + 100 + 17}));
    EXPECT_EQ(popup.input, (std::vector<wayland::Area>{{13, 9, 200, 100}}));
    EXPECT_EQ(popup.pixel(13, 108), green);
    EXPECT_NE(popup.pixel(12, 108), green);
    // A popup of it is next to the content too.
    click(popup, 13 + 50, 9 + 10);
    ASSERT_EQ(popups().size(), 2U);
    EXPECT_EQ(popups().at(1)->positioner.place().x, 204);
    EXPECT_EQ(popups().at(1)->positioner.anchor_rect, (wayland::Area{0, 0, 200, 20}));
    EXPECT_EQ(popups().at(1)->geometry, std::nullopt);
}

TEST_F(PopupTest, AShadowThatGrowsMovesNoPopup) {
    start(R"(
        local ui, minnow = require("minnow.ui"), require("minnow")
        local state = minnow.state { active = false }
        ui.bar { id = "main", height = 30, margin = 40, background = "#ff0000",
                 shadow = function() return state.active
                   and { blur = 20, color = "#000000" } or { y = 4, blur = 8, color = "#000000" } end,
                 content = function() return ui.row {
                   ui.box { id = "b", margin_left = 100, width = 50, height = 30 } } end }
        ui.popup { id = "p", attach_to = "b", open = true, width = 60, height = 40,
                   background = "#00ff00", content = function() return ui.box { id = "c" } end }
        ui.popup { attach_to = "c", open = true, width = 30, height = 20,
                   content = function() return ui.row {} end }
        minnow.command("grow", function() state.active = true end)
    )");
    auto &bar = window("minnow-main");
    ASSERT_EQ(popups().size(), 2U);
    auto &popup = *popups().at(0);
    const auto on_monitor = [&] {
        const auto [x, y, width, height] = popup.place;
        return wayland::Area{x + bar.layer.left, y + bar.layer.top, width, height};
    };
    const auto before = on_monitor();
    EXPECT_EQ(before, (wayland::Area{40 + 100 - 5, 40 + 30 + 4, 60, 40}));
    int frames = 0;
    compositor->on_frame = [&] {
        ++frames;
        EXPECT_EQ(on_monitor(), before) << "in frame " << frames;
    };
    command("grow");
    compositor->on_frame = {};
    EXPECT_GT(frames, 0);
    EXPECT_EQ(bar.input->at(0).y, 31);
    EXPECT_EQ(popup.configures.size(), 0U) << "each place was taken";
}

// The pointer rests on the element while the window gets more room above it.
TEST_F(PopupTest, AShadowThatGrowsMovesNoTooltip) {
    bool resting = false;
    const auto tell = loop->on_prepare([&] {
        if (resting) {
            const auto content = window("minnow-main").input->at(0);
            seat().motion(content.x + 105, content.y + 1);
        }
    });
    start(R"(
        local ui, minnow = require("minnow.ui"), require("minnow")
        local state = minnow.state { active = false, hovered = false, left = 0 }
        ui.defaults { tooltip = { delay = 0.01, distance = 4, padding = 0, radius = 0,
                                  background = "#00ff00" } }
        ui.bar { id = "main", height = 30, margin = 40, background = "#ff0000",
                 shadow = function() return (state.active or state.hovered)
                   and { blur = state.active and 20 or 14, color = "#000000" }
                   or { y = 4, blur = 8, color = "#000000" } end,
                 content = function() return ui.row {
                   ui.box { margin_left = 100, width = 50, height = 30,
                            on_enter = function() state.hovered = true end,
                            on_leave = function() state.left = state.left + 1 end,
                            tooltip = function() return ui.box { width = 60, height = 20 } end },
                 } end }
        minnow.command("grow", function() state.active = true end)
        minnow.command("left", function() return tostring(state.left) end)
    )");
    auto &bar = window("minnow-main");
    const auto room = bar.input->at(0).y;
    seat().enter(bar, bar.input->at(0).x + 105, room + 1);
    resting = true;
    until([&] { return !popups().empty(); });
    settle();
    ASSERT_EQ(popups().size(), 1U);
    const auto hovered = bar.input->at(0).y;
    EXPECT_GT(hovered, room);
    auto *tooltip = popups().at(0);
    const auto on_monitor = [&] {
        const auto [x, y, width, height] = tooltip->place;
        return wayland::Area{x + bar.layer.left, y + bar.layer.top, width, height};
    };
    const wayland::Area below{40 + 100 - 5, 40 + 30 + 4, 60, 20};
    EXPECT_EQ(on_monitor(), below);

    int frames = 0;
    compositor->on_frame = [&] {
        ++frames;
        EXPECT_EQ(on_monitor(), below) << "in frame " << frames;
    };
    command("grow");
    settle();
    compositor->on_frame = {};
    EXPECT_GT(frames, 0);
    EXPECT_GT(bar.input->at(0).y, hovered);
    ASSERT_EQ(popups().size(), 1U);
    EXPECT_EQ(popups().at(0), tooltip) << "it was not opened again";
    EXPECT_EQ(command("left"), "0");
}

TEST_F(PopupTest, ShadowsFollowTheScale) {
    start(menu("top", R"(shadow = { y = 4, blur = 8, color = "#000000" }, blur = true, )"));
    click(window("minnow-main"), 120, 10);
    auto &popup = *popups().at(0);
    popup.set_scale(180);
    settle();
    // The room is a whole number of pixels, which it was not with 13 and 9.
    EXPECT_EQ(popup.pixels, (wayland::Size{342, 192}));
    EXPECT_EQ(popup.geometry, (wayland::Area{14, 10, 200, 100}));
    EXPECT_EQ(popup.opaque, (std::vector<wayland::Area>{{14, 10, 200, 100}}));
    EXPECT_EQ(popup.pixel(21, 160), green);
    EXPECT_NE(popup.pixel(20, 160), green);
    EXPECT_NE(popup.pixel(21, 165), green);
}

TEST_F(PopupTest, HearsTheKeyboard) {
    start(menu());
    click(window("minnow-main"), 120, 10);
    seat().focus(*popups().at(0));
    settle();
    tap_key(KEY_H);
    tap_key(KEY_I);
    EXPECT_EQ(command("text"), "hi");
    tap_key(KEY_ESC);
    EXPECT_EQ(popups().size(), 0U);
    EXPECT_EQ(command("closed"), "1");
}

TEST_F(PopupTest, AClickOnlyCountsForAMoment) {
    start(menu());
    // The other button, which does not open anything.
    click(window("minnow-main"), 160, 10);
    EXPECT_EQ(command("clicked"), "1");
    for (const auto end = Loop::Clock::now() + 1100ms; Loop::Clock::now() < end;) {
        loop->turn(50ms);
    }
    // Compositors close a menu at once if the click it names is too long ago.
    command("toggle");
    ASSERT_EQ(popups().size(), 1U);
    EXPECT_FALSE(popups().front()->grab);
}

TEST_F(PopupTest, WorksWithoutAPointer) {
    start(R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local state = minnow.state { pressed = "" }
        local function entry(name)
          return ui.button { name, on_click = function() state.pressed = state.pressed .. name end }
        end
        local menu = ui.panel {
          id = "menu", open = true, keyboard = "always",
          content = function() return ui.column { entry("a"), entry("b"), entry("c") } end,
        }
        minnow.command("pressed", function() return state.pressed end)
    )");
    seat().focus(window("minnow-menu"));
    settle();
    for (const auto key : {KEY_TAB, KEY_ENTER, KEY_TAB, KEY_SPACE, KEY_TAB, KEY_TAB, KEY_ENTER}) {
        tap_key(key);
    }
    EXPECT_EQ(command("pressed"), "aba") << "after the last one comes the first";
    seat().modifiers(1); // Shift
    tap_key(KEY_TAB);
    seat().modifiers(0);
    tap_key(KEY_ENTER);
    EXPECT_EQ(command("pressed"), "abac");
}

TEST_F(PopupTest, FollowsItsElement) {
    start(menu());
    command("toggle");
    const int before = popups().at(0)->positioner.place().x;
    command("move");
    EXPECT_EQ(popups().at(0)->positioner.place().x, before + 200);
    EXPECT_EQ(popups().size(), 1U);
}

TEST_F(PopupTest, ClosesWithItsWindow) {
    start(menu());
    for (int i = 0; i < 3; ++i) {
        click(window("minnow-main"), 120, 10);
        click(*popups().at(0), 50, 10);
        EXPECT_EQ(popups().size(), 2U);
        compositor->remove_output(*compositor->outputs.front(), i % 2 == 0);
        until([this] { return compositor->window_count() == 0; });
        settle();
        compositor->add_output({.compositor = *compositor, .name = "NEXT"});
        until([this] { return windows("minnow-main").size() == 1; });
        settle();
        EXPECT_EQ(popups().size(), 0U);
    }
    EXPECT_EQ(command("closed"), "3");
}

TEST_F(PopupTest, AReloadClosesThem) {
    start(menu());
    click(window("minnow-main"), 120, 10);
    click(*popups().at(0), 50, 10);
    std::optional<bool> done;
    shell->reload([&](bool worked) { done = worked; });
    until([&] { return done.has_value(); });
    settle();
    EXPECT_TRUE(*done);
    EXPECT_EQ(popups().size(), 0U);
    click(window("minnow-main"), 120, 10);
    EXPECT_EQ(popups().size(), 1U);
}

TEST_F(PopupTest, NeedsAnElementOnTheScreen) {
    start(R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local popup = ui.popup { id = "lost", attach_to = "nothing",
                                 content = function() return ui.row {} end }
        minnow.command("open", function() popup:open() end)
    )");
    command("open");
    EXPECT_EQ(popups().size(), 0U);
    ASSERT_EQ(messages.size(), 1U);
    EXPECT_TRUE(messages.front().contains("'nothing'")) << messages.front();
    expected = messages;
}

TEST_F(PopupTest, StaysClosedIfItsWindowIsGone) {
    start(menu());
    auto &bar = window("minnow-main");
    bar.close();
    // Minnow has heard of it, but its window is only gone after this turn.
    until([this] { return shell->config()->windows().shown().empty(); });
    static_cast<void>(shell->config()->engine().run_command("toggle", {}));
    settle();
    EXPECT_EQ(popups().size(), 0U);
    until([this] { return windows("minnow-main").size() == 1; });
    settle();
    command("toggle");
    EXPECT_EQ(popups().size(), 1U) << "it was not open, so this opens it";
    expected = messages;
}

TEST_F(PopupTest, PanelsCloseLikeMenus) {
    start(R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local function panel(id, options)
          options.id, options.width, options.height = id, 100, 100
          options.keyboard, options.open = "always", true
          options.content = function() return ui.row {} end
          return ui.panel(options)
        end
        local launcher = panel("launcher", { close_on_click_outside = true })
        local pinned = panel("pinned", { close_on_escape = false })
        minnow.command("open", function() launcher:open() end)
    )");
    seat().focus(window("minnow-launcher"));
    settle();
    tap_key(KEY_ESC);
    EXPECT_EQ(windows("minnow-launcher").size(), 0U);
    seat().focus(window("minnow-pinned"));
    settle();
    tap_key(KEY_ESC);
    EXPECT_EQ(windows("minnow-pinned").size(), 1U);
    seat().unfocus(window("minnow-pinned"));
    settle();
    EXPECT_EQ(windows("minnow-pinned").size(), 1U);

    // A click in another program takes the keyboard away.
    command("open");
    seat().focus(window("minnow-launcher"));
    settle();
    seat().unfocus(window("minnow-launcher"));
    settle();
    EXPECT_EQ(windows("minnow-launcher").size(), 0U);
    // And one in a window of the config.
    command("open");
    EXPECT_EQ(windows("minnow-launcher").size(), 1U);
    click(window("minnow-pinned"), 5, 5);
    EXPECT_EQ(windows("minnow-launcher").size(), 0U);
}

TEST_F(PopupTest, NormalWindowsBelongToTheUser) {
    start(R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local settings = ui.window { id = "settings", title = "Settings", width = 300, height = 200,
          resizable = false, open = true, background = "#ff0000",
          content = function() return ui.row {} end }
        minnow.command("open", function() return tostring(settings.is_open) end)
    )");
    const auto toplevels = with_role(Role::toplevel);
    ASSERT_EQ(toplevels.size(), 1U);
    auto &window = *toplevels.front();
    EXPECT_EQ(window.title, "Settings");
    EXPECT_EQ(window.app_id, "minnow");
    EXPECT_EQ(window.pixels, (wayland::Size{300, 200}));
    window.configure({500, 400});
    settle();
    EXPECT_EQ(window.pixels, (wayland::Size{500, 400})) << "tiled";
    EXPECT_EQ(window.pixel(450, 350), red);
    window.close();
    settle();
    EXPECT_EQ(with_role(Role::toplevel).size(), 0U);
}

TEST_F(PopupTest, ShowsATooltip) {
    start(R"(
        local ui = require("minnow.ui")
        ui.bar { id = "main", height = 30, content = function()
          return ui.row { ui.box { width = 50, height = 30, tooltip = "Explains it" },
                          ui.box { width = 50, height = 30 } }
        end }
    )");
    auto &bar = window("minnow-main");
    seat().enter(bar, 10, 10);
    until([this] { return popups().size() == 1; });
    settle();
    EXPECT_GT(popups().front()->pixels.width, 40);
    EXPECT_EQ(popups().front()->input, std::vector<wayland::Area>{}) << "clicks go through";
    seat().motion(80, 10);
    until([this] { return popups().empty(); });
    // It goes away with its window as well.
    seat().motion(10, 10);
    until([this] { return popups().size() == 1; });
    bar.close();
    until([this] { return popups().empty(); });
    until([this] { return windows("minnow-main").size() == 1; });
}

TEST_F(PopupTest, ShowsAListInATooltip) {
    start(R"(
        local ui = require("minnow.ui")
        ui.defaults { tooltip = { delay = 0, padding = 0, radius = 0 } }
        ui.bar { id = "main", height = 30, content = function()
          return ui.box { width = 50, height = 30, tooltip = function()
            return ui.list { width = 60, height = 60, row_height = 20, items = { 1, 2, 3 },
              function(item) return ui.box { height = 20,
                background = item == 3 and "#0000ff" or "#00ff00" } end }
          end }
        end }
    )");
    seat().enter(window("minnow-main"), 10, 10);
    until([this] { return popups().size() == 1; });
    settle();
    const auto &tooltip = *popups().front();
    ASSERT_EQ(tooltip.pixels, (wayland::Size{60, 60}));
    EXPECT_EQ(tooltip.pixel(5, 5), green);
    EXPECT_EQ(tooltip.pixel(5, 55), blue);
}

TEST_F(PopupTest, ShowsATooltipAsTheConfigWants) {
    start(R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local state = minnow.state { width = 40, side = "auto" }
        ui.defaults { tooltip = { delay = 0.01, distance = 10, padding = 5, radius = 0,
                                  background = "#00ff00", side = function() return state.side end } }
        ui.bar { id = "main", position = "bottom", height = 30, content = function()
          return ui.row {
            ui.box { width = 100, height = 30, tooltip = function()
              return state.width and ui.box { width = state.width, height = 20, background = "#0000ff" }
            end },
            ui.box { width = 100, height = 30, tooltip = "words", tooltip_distance = 3,
                     tooltip_style = { background = "#ff0000", padding = { 0, 20 } } },
          }
        end }
        minnow.command("wider", function() state.width = 80 end)
        minnow.command("nothing", function() state.width = nil end)
        minnow.command("right", function() state.side = "right" end)
    )");
    auto &bar = window("minnow-main");
    seat().enter(bar, 50, 10);
    until([this] { return popups().size() == 1; });
    settle();
    auto *tooltip = popups().front();
    EXPECT_EQ(tooltip->pixels, (wayland::Size{50, 30}));
    EXPECT_EQ(tooltip->pixel(2, 2), green);
    EXPECT_EQ(tooltip->pixel(25, 15), blue);
    // Above the bar, because that is at the bottom.
    EXPECT_EQ(tooltip->positioner.place(), (wayland::Area{25, -40, 50, 30}));
    command("wider");
    settle();
    EXPECT_EQ(popups().front()->pixels, (wayland::Size{90, 30}));
    command("right");
    settle();
    EXPECT_EQ(popups().front()->positioner.place(), (wayland::Area{110, 0, 90, 30}));
    seat().motion(150, 10);
    const auto drawn = [this](std::uint32_t color) {
        const auto found = popups();
        return found.size() == 1 && found.front()->pixels.width > 2 &&
               found.front()->pixel(2, 2) == color;
    };
    until([&] { return drawn(red); });
    EXPECT_EQ(popups().front()->positioner.place().x, 203);
    seat().motion(50, 10);
    until([&] { return drawn(green); });
    command("nothing");
    until([this] { return popups().empty(); });
}

TEST_F(PopupTest, TooltipsHaveShadows) {
    start(R"(
        local ui = require("minnow.ui")
        ui.defaults { tooltip = { delay = 0.01, padding = 5, radius = 0, background = "#00ff00",
                                  shadow = { y = 4, blur = 8, color = "#000000" } } }
        ui.bar { id = "main", height = 30, content = function()
          return ui.box { width = 100, height = 30, tooltip = function()
            return ui.box { width = 40, height = 20 }
          end }
        end }
    )");
    seat().enter(window("minnow-main"), 50, 10);
    until([this] { return popups().size() == 1; });
    settle();
    const auto &tooltip = *popups().front();
    EXPECT_EQ(tooltip.pixels, (wayland::Size{50 + 2 * 13, 9 + 30 + 17}));
    EXPECT_EQ(tooltip.geometry, (wayland::Area{13, 9, 50, 30}));
    EXPECT_EQ(tooltip.positioner.place(), (wayland::Area{25, 34, 50, 30}));
    EXPECT_EQ(tooltip.pixel(13, 9), green);
    EXPECT_EQ(tooltip.input, std::vector<wayland::Area>{});
}

} // namespace
} // namespace minnow::shell
