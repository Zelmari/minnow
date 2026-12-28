#include "fixture.hpp"

#include "text/finder.hpp"

namespace minnow::shell {
namespace {

using test::Surface;

constexpr std::uint32_t top = 1, bottom = 2, left = 4, right = 8;

constexpr const char *plain_bar = R"(
    local ui = require("minnow.ui")
    ui.bar { id = "main", height = 20, content = function() return ui.spacer() end }
)";

TEST_F(ShellTest, ShowsABarOnEachMonitor) {
    compositor->add_output({.compositor = *compositor, .name = "TEST-2", .x = 1920});
    start(R"(
        local ui = require("minnow.ui")
        ui.bar { id = "main", height = 30, margin = { 4, 5, 6, 7 }, background = "#ff0000",
          content = function(monitor)
            return ui.box { width = monitor.name == "TEST-2" and 40 or 20, height = 30,
                            background = "#00ff00" }
          end }
    )");
    const auto bars = windows("minnow-main");
    ASSERT_EQ(bars.size(), 2U);
    for (const auto *bar : bars) {
        EXPECT_EQ(bar->layer.anchors, top | left | right);
        EXPECT_EQ(bar->layer.size, (wayland::Size{0, 30}));
        EXPECT_EQ(bar->layer.zone, 36) << "the margin below it is also reserved";
        EXPECT_EQ(bar->pixels, (wayland::Size{1908, 30}));
        const int width = bar->output->name == "TEST-2" ? 40 : 20;
        EXPECT_EQ(bar->pixel(width - 1, 10), green);
        EXPECT_EQ(bar->pixel(width, 10), red);
        EXPECT_EQ(bar->painted, 1) << "one frame is enough";
        EXPECT_EQ(bar->opaque, (std::vector<wayland::Area>{{0, 0, 1908, 30}}));
    }
}

TEST_F(ShellTest, BarsAreAsThickAsTheirContent) {
    start(R"(
        local ui = require("minnow.ui")
        local minnow = require("minnow")
        local size = minnow.state { height = 24 }
        ui.bar { id = "side", position = "left",
                 content = function() return ui.box { width = 48, height = 10 } end }
        ui.bar { id = "low", position = "bottom", reserve = false, content = function()
          return ui.box { width = 48, height = function() return size.height end }
        end }
        minnow.command("grow", function() size.height = 50 end)
    )");
    EXPECT_EQ(window("minnow-side").layer.anchors, top | bottom | left);
    EXPECT_EQ(window("minnow-side").layer.size, (wayland::Size{48, 0}));
    EXPECT_EQ(window("minnow-side").layer.zone, 48);
    EXPECT_EQ(window("minnow-low").layer.anchors, bottom | left | right);
    EXPECT_EQ(window("minnow-low").layer.zone, 0);
    EXPECT_EQ(window("minnow-low").pixels.height, 24);

    command("grow");
    EXPECT_EQ(window("minnow-low").pixels.height, 50);
    EXPECT_EQ(window("minnow-low").painted, 2) << "nothing is drawn at the old size";
}

TEST_F(ShellTest, FollowsMonitorsThatComeAndGo) {
    start(R"(
        local ui = require("minnow.ui")
        ui.bar { id = "all", height = 20, content = function() return ui.spacer() end }
        ui.bar { id = "desk", height = 20, monitor = "DP-7", content = function() return ui.spacer() end }
        ui.bar { id = "one", height = 20, monitor = "focused", content = function() return ui.spacer() end }
    )");
    EXPECT_EQ(windows("minnow-all").size(), 1U);
    EXPECT_EQ(windows("minnow-desk").size(), 0U);
    EXPECT_EQ(windows("minnow-one").size(), 1U);

    for (int i = 0; i < 3; ++i) {
        auto &added = compositor->add_output({.compositor = *compositor, .name = "DP-7"});
        until([&] { return windows("minnow-desk").size() == 1; });
        settle();
        EXPECT_EQ(windows("minnow-all").size(), 2U);
        EXPECT_EQ(windows("minnow-one").size(), 1U);
        EXPECT_EQ(window("minnow-desk").output, &added);
        compositor->remove_output(added, i % 2 == 0);
        until([&] { return windows("minnow-desk").empty(); });
        settle();
        EXPECT_EQ(windows("minnow-all").size(), 1U);
    }

    compositor->remove_output(*compositor->outputs.front());
    until([&] { return compositor->window_count() == 0; });
    settle();
    compositor->add_output({.compositor = *compositor, .name = "NEW-1"});
    until([&] { return compositor->window_count() == 2; });
    settle();
    EXPECT_TRUE(window("minnow-one").mapped);
}

TEST_F(ShellTest, DrawsOnlyWhatChanged) {
    start(R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local state = minnow.state { color = "#0000ff" }
        ui.bar { id = "main", height = 30, background = "#ff0000", content = function()
          return ui.box { width = 10, height = 30, margin_left = 100,
                          background = function() return state.color end }
        end }
        minnow.command("color", function(color) state.color = color end)
    )");
    auto &bar = window("minnow-main");
    const int commits = bar.commits;
    EXPECT_EQ(bar.pixel(105, 15), blue);
    compositor->hold_frames = true;
    command("color", "#00ff00");
    EXPECT_EQ(bar.pixel(105, 15), green);
    ASSERT_EQ(bar.damage.size(), 1U);
    EXPECT_EQ(bar.damage.front(), (wayland::Area{100, 0, 10, 30}));

    // Until the monitor is ready again, changes only add up.
    for (const auto *color : {"#123456", "#654321", "#0000ff"}) {
        command("color", color);
    }
    EXPECT_EQ(bar.painted, 2);
    compositor->finish_frames();
    settle();
    EXPECT_EQ(bar.painted, 3);
    EXPECT_EQ(bar.pixel(105, 15), blue);

    // A change that cannot be seen is not even sent.
    compositor->finish_frames();
    settle();
    const int before = bar.commits;
    command("color", "#0000ff");
    EXPECT_EQ(bar.commits, before);
    EXPECT_GT(before, commits);
}

// Fontconfig finds only one font in this test, which is written to while it is used.
class ShellFontTest : public ShellTest {
  protected:
    ShellFontTest() {
        std::filesystem::create_directory(folder / "fonts");
        std::ofstream(folder / "fonts.conf")
            << "<?xml version=\"1.0\"?><!DOCTYPE fontconfig SYSTEM \"fonts.dtd\"><fontconfig><dir>"
            << (folder / "fonts").string() << "</dir><cachedir>" << (folder / "cache").string()
            << "</cachedir></fontconfig>";
        text::FontFinder finder;
        sans = finder.match({.family = "sans-serif", .language = {}}).at(0).path;
        mono = finder.match({.family = "monospace", .language = {}}).at(0).path;
        setenv("FONTCONFIG_FILE", (folder / "fonts.conf").c_str(), 1);
    }
    ~ShellFontTest() override { unsetenv("FONTCONFIG_FILE"); }

    void write_font(const std::string &from) const {
        std::ifstream input(from, std::ios::binary);
        std::ofstream(folder / "fonts" / "font.ttf", std::ios::binary) << input.rdbuf();
    }
    std::vector<std::uint32_t> picture() const {
        const auto &bar = window("minnow-main");
        std::vector<std::uint32_t> result;
        for (int y = 0; y < bar.pixels.height; ++y) {
            for (int x = 0; x < 500; ++x) {
                result.push_back(bar.pixel(x, y));
            }
        }
        return result;
    }

    std::string sans, mono;
    static constexpr const char *config = R"(
        local ui = require("minnow.ui")
        local minnow = require("minnow")
        local state = minnow.state { text = "a" }
        ui.bar { id = "main", height = 90, background = "#000000", content = function()
          return ui.row {
            ui.text { width = 200, wrap = true, "A long text is laid out only once, and kept." },
            ui.text { "label" },
            ui.entry { width = 80, placeholder = "entry" },
            ui.text { function() return state.text end },
          }
        end }
        minnow.command("text", function(text) state.text = text end)
    )";
};

TEST_F(ShellFontTest, TextsAreMadeAgainWhenAFontChanges) {
    write_font(mono);
    start(config);
    command("text", "b");
    const auto expected = picture();
    shell.reset();
    compositor = std::make_unique<test::Compositor>(*loop);
    seat().keymap = keymap();

    write_font(sans);
    start(config);
    EXPECT_NE(picture(), expected);
    write_font(mono);
    command("text", "b"); // something has to be drawn to notice it
    until([&] { return picture() == expected; });
}

TEST_F(ShellTest, FollowsTheScaleOfTheMonitor) {
    start(R"(
        local ui = require("minnow.ui")
        ui.bar { id = "main", height = 30, background = "#ff0000", content = function()
          return ui.box { width = 10, height = 30, background = "#00ff00" }
        end }
    )");
    auto &bar = window("minnow-main");
    bar.set_scale(180);
    settle();
    EXPECT_EQ(bar.pixels, (wayland::Size{2880, 45}));
    EXPECT_EQ(bar.size(), (wayland::Size{1920, 30}));
    EXPECT_EQ(bar.pixel(14, 44), green);
    EXPECT_EQ(bar.pixel(15, 44), red);
}

TEST_F(ShellTest, ElementsHearAboutThePointerAndKeys) {
    start(R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local state = minnow.state { clicks = 0 }
        ui.bar { id = "main", height = 30, keyboard = "on_click", background = "#ff0000",
          content = function()
            return ui.button {
              width = 20, height = 30,
              on_click = function() state.clicks = state.clicks + 1 end,
              background = function() return state.clicks % 2 == 1 and "#00ff00" or "#0000ff" end,
            }
          end }
    )");
    auto &bar = window("minnow-main");
    EXPECT_EQ(bar.layer.keyboard, 2U);
    EXPECT_EQ(bar.pixel(5, 5), blue);
    click(bar, 5, 5);
    EXPECT_EQ(bar.pixel(5, 5), green);
    click(bar, 50, 5);
    EXPECT_EQ(bar.pixel(5, 5), green) << "beside the button";
    seat().focus(bar);
    tap_key(KEY_TAB);
    tap_key(KEY_ENTER);
    EXPECT_EQ(bar.pixel(5, 5), blue);
}

TEST_F(ShellTest, HiddenWindowsLeaveNothingBehind) {
    start(R"(
        local ui = require("minnow.ui")
        local minnow = require("minnow")
        local panel = ui.panel { id = "side", width = 200, height = 100, open = false,
                                 background = "#ff0000",
                                 content = function() return ui.text { "Hello" } end }
        minnow.command("open", function() panel:open() end)
        minnow.command("close", function() panel:close() end)
        minnow.command("both", function() panel:open() panel:close() end)
    )");
    EXPECT_EQ(compositor->window_count(), 0U);
    for (int i = 0; i < 5; ++i) {
        command("open");
        EXPECT_EQ(window("minnow-side").pixels, (wayland::Size{200, 100}));
        command("close");
        EXPECT_EQ(compositor->surfaces.size(), 0U);
        EXPECT_EQ(shell->config()->windows().shown().size(), 0U);
    }
    // Both in one go come to nothing.
    command("both");
    EXPECT_EQ(compositor->surfaces.size(), 0U);
}

TEST_F(ShellTest, ClosingWindowsKeepWhatTheyShowed) {
    start(R"(
        local ui = require("minnow.ui")
        local minnow = require("minnow")
        local shared = minnow.state { song = { color = "#ff0000", width = 200 } }
        ui.panel { id = "song", height = 100, leave = { opacity = 0 }, transition = { opacity = 60 },
                   open = function() return shared.song ~= nil end,
                   width = function() return shared.song.width end,
                   background = function() return shared.song.color end,
                   content = function()
                       return ui.row { ui.box { width = 50, height = 50, background = shared.song.color } }
                   end }
        minnow.command("play", function(color) shared.song = { color = color, width = 300 } end)
        minnow.command("stop", function() shared.song = nil end)
    )");
    // The background, and the box in the content. It has hardly begun to fade.
    const auto shows = [&](std::uint32_t color) {
        for (const auto pixel :
             {window("minnow-song").pixel(150, 5), window("minnow-song").pixel(5, 50)}) {
            if (((pixel ^ color) & 0xc0c0c0U) != 0) {
                return testing::AssertionFailure() << std::hex << pixel;
            }
        }
        return testing::AssertionSuccess();
    };
    EXPECT_TRUE(shows(red));
    command("stop");
    EXPECT_FALSE(shell->config()->windows().shown().empty()) << "it fades out slowly";
    EXPECT_TRUE(shows(red));
    command("play", "#0000ff");
    until([&] { return static_cast<bool>(shows(blue)); });
    EXPECT_EQ(window("minnow-song").pixels, (wayland::Size{300, 100}));
    command("stop");
    EXPECT_TRUE(shows(blue));
}

TEST_F(ShellTest, PanelsGoWhereTheyShould) {
    start(R"(
        local ui = require("minnow.ui")
        ui.panel { open = true, id = "corner", position = "bottom_right", margin = 10,
                   width = 200, height = 100, content = function() return ui.spacer() end }
        ui.panel { open = true, id = "middle",
                   content = function() return ui.box { width = 70, height = 50 } end }
        ui.panel { open = true, id = "wallpaper", width = "fill", height = "fill", layer = "background",
                   click_through = true, content = function() return ui.spacer() end }
        ui.panel { open = true, id = "dock", position = "left", width = 60, height = "fill",
                   reserve = true, content = function() return ui.spacer() end }
    )");
    const auto &corner = window("minnow-corner");
    EXPECT_EQ(corner.layer.anchors, bottom | right);
    EXPECT_EQ(corner.pixels, (wayland::Size{200, 100}));
    EXPECT_EQ(corner.layer.zone, 0);
    EXPECT_EQ(corner.input, std::nullopt);
    const auto &middle = window("minnow-middle");
    EXPECT_EQ(middle.layer.anchors, 0U);
    EXPECT_EQ(middle.pixels, (wayland::Size{70, 50}));
    const auto &wallpaper = window("minnow-wallpaper");
    EXPECT_EQ(wallpaper.layer.anchors, top | bottom | left | right);
    EXPECT_EQ(wallpaper.layer.zone, -1);
    EXPECT_EQ(wallpaper.layer.layer, 0U);
    EXPECT_EQ(wallpaper.pixels, (wayland::Size{1920, 1080}));
    EXPECT_EQ(wallpaper.input, std::vector<wayland::Area>{});
    const auto &dock = window("minnow-dock");
    EXPECT_EQ(dock.layer.anchors, top | bottom | left);
    EXPECT_EQ(dock.layer.zone, 60);
}

// The shadow reaches 9 up, 13 to the sides and 17 down.
constexpr std::string_view shadow = R"(shadow = { y = 4, blur = 8, color = "#000000" })";

TEST_F(ShellTest, BarsHaveRoomForTheirShadow) {
    start(R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local state = minnow.state { clicks = 0 }
        ui.bar { id = "main", height = 30, margin = { 4, 5, 6, 7 }, background = "#ff0000", )" +
          std::string(shadow) + R"(,
          content = function()
            return ui.button { width = 20, height = 30, background = "#00ff00",
                               on_click = function() state.clicks = state.clicks + 1 end }
          end }
        minnow.command("clicks", function() return tostring(state.clicks) end)
    )");
    auto &bar = window("minnow-main");
    // What is beyond the edges of the monitor is left out.
    EXPECT_EQ(bar.pixels, (wayland::Size{1920, 4 + 30 + 17}));
    EXPECT_EQ(bar.layer.size, (wayland::Size{0, 51}));
    EXPECT_EQ(bar.layer.top, 0);
    EXPECT_EQ(bar.layer.left, 0);
    EXPECT_EQ(bar.layer.right, 0);
    EXPECT_EQ(bar.layer.zone, 4 + 36) << "as much as without a shadow, together with the margin";
    EXPECT_EQ(bar.input, (std::vector<wayland::Area>{{7, 4, 1908, 30}}));
    EXPECT_EQ(bar.opaque, (std::vector<wayland::Area>{{7, 4, 1908, 30}}));
    EXPECT_EQ(bar.painted, 1);
    EXPECT_EQ(bar.pixel(7, 4), green);
    EXPECT_EQ(bar.pixel(27, 4), red);
    EXPECT_EQ(bar.pixel(1914, 33), red);
    EXPECT_GT(bar.pixel(900, 35) >> 24U, 100U) << "the shadow";
    EXPECT_EQ(bar.pixel(900, 50) >> 24U, 0U) << "which ends before the window does";
    click(bar, 8, 32);
    EXPECT_EQ(command("clicks"), "1");
    click(bar, 28, 32);
    EXPECT_EQ(command("clicks"), "1");

    bar.set_scale(180);
    settle();
    EXPECT_EQ(bar.pixels, (wayland::Size{2880, 78}));
    EXPECT_EQ(bar.pixel(11, 6), green);
    EXPECT_NE(bar.pixel(10, 6), green);
    EXPECT_NE(bar.pixel(11, 5), green);
}

TEST_F(ShellTest, RoomForShadowsIsWholePixelsAtEveryScale) {
    start(R"(
        local ui = require("minnow.ui")
        ui.panel { id = "main", position = "top_left", margin = 60, width = 101, height = 51,
                   open = true, background = "#ff0000", )" +
          std::string(shadow) + R"(, content = function() return ui.row {} end }
    )");
    auto &panel = window("minnow-main");
    for (const int scale : {120, 150, 180, 210, 132}) {
        SCOPED_TRACE(scale);
        panel.set_scale(static_cast<std::uint32_t>(scale));
        settle();
        const auto content = panel.input->at(0);
        EXPECT_EQ(content.x * scale % 120, 0) << content.x;
        EXPECT_EQ(content.y * scale % 120, 0) << content.y;
        EXPECT_EQ(content.x + panel.layer.left, 60);
        EXPECT_EQ(panel.pixel(content.x * scale / 120, content.y * scale / 120), red);
    }
}

TEST_F(ShellTest, PanelsHaveRoomForTheirShadow) {
    start(R"(
        local minnow = require("minnow")
        local ui = require("minnow.ui")
        local state = minnow.state { blur = 8 }
        local function panel(id, position, room)
          ui.panel { id = id, position = position, width = 100, height = 50, open = true,
                     margin = 20, reserve = position == "left", background = "#ff0000", )" +
          std::string(shadow) + R"(, shadow_room = room,
                     content = function() return ui.row {} end }
        end
        panel("middle", "center")
        panel("corner", "bottom_right")
        panel("side", "left")
        panel("less", "center", { x = 5, y = 3 })
        panel("none", "center", 0)
        ui.panel { id = "through", open = true, width = 50, height = 50, click_through = true,
                   shadow = function() return { blur = state.blur, color = "#000000" } end,
                   content = function() return ui.row {} end }
        minnow.command("blur", function(blur) state.blur = tonumber(blur) end)
    )");
    // As much above as below, or the panel would not be in the middle.
    EXPECT_EQ(window("minnow-middle").pixels, (wayland::Size{100 + 2 * 13, 50 + 2 * 17}));
    EXPECT_EQ(window("minnow-middle").input, (std::vector<wayland::Area>{{13, 17, 100, 50}}));
    EXPECT_EQ(window("minnow-middle").pixel(13, 17), red);
    const auto &corner = window("minnow-corner");
    EXPECT_EQ(corner.pixels, (wayland::Size{126, 9 + 50 + 17}));
    EXPECT_EQ(corner.layer.right, 20 - 13);
    EXPECT_EQ(corner.layer.bottom, 20 - 17);
    EXPECT_EQ(corner.input, (std::vector<wayland::Area>{{13, 9, 100, 50}}));
    const auto &side = window("minnow-side");
    EXPECT_EQ(side.layer.left + side.layer.zone, 20 + 100);
    EXPECT_EQ(window("minnow-less").pixels, (wayland::Size{110, 56}));
    EXPECT_EQ(window("minnow-none").pixels, (wayland::Size{100, 50}));
    EXPECT_EQ(window("minnow-none").input, std::nullopt);

    auto &through = window("minnow-through");
    EXPECT_EQ(through.input, std::vector<wayland::Area>{});
    EXPECT_EQ(through.pixels, (wayland::Size{76, 76}));
    command("blur", "20");
    EXPECT_EQ(through.pixels, (wayland::Size{112, 112}));
    command("blur", "0");
    EXPECT_EQ(through.pixels, (wayland::Size{112, 112})) << "it could still be fading out";
    EXPECT_EQ(through.input, std::vector<wayland::Area>{});
}

TEST_F(ShellTest, ALargerShadowMovesNothing) {
    start(R"(
        local ui = require("minnow.ui")
        local state = require("minnow").state { active = false }
        ui.bar { id = "main", height = 30, margin = { 40, 40, 0, 40 }, background = "#ff000080",
                 radius = 4, blur = true, transition = 0.05,
                 shadow = function() return state.active
                   and { blur = 20, color = "#000000" } or { y = 4, blur = 8, color = "#000000" } end,
                 content = function()
                   return ui.box { grow = 1, on_enter = function() state.active = true end,
                                   on_leave = function() state.active = false end }
                 end }
    )");
    auto &bar = window("minnow-main");
    int commits = 0;
    const auto look = [&] {
        ++commits;
        const auto content = bar.input->at(0);
        EXPECT_EQ(bar.size().height, bar.layer.size.height);
        EXPECT_EQ(bar.pixels, bar.size()) << "and not stretched";
        EXPECT_EQ((wayland::Area{content.x + bar.layer.left, content.y + bar.layer.top,
                                 content.width, content.height}),
                  (wayland::Area{40, 40, 1840, 30}));
        EXPECT_EQ(bar.layer.zone + bar.layer.top, 70);
        // The blurred area begins below the round corner.
        EXPECT_EQ(std::ranges::min(bar.blur, {}, &wayland::Area::x).x, content.x);
        EXPECT_EQ(std::ranges::min(bar.blur, {}, &wayland::Area::y).y, content.y);
        const auto middle = static_cast<std::uint32_t>(0x80800000);
        EXPECT_EQ(bar.pixel(content.x + 10, content.y + 15), middle);
        EXPECT_EQ(bar.pixel(content.x, content.y + 15), middle);
    };
    look();
    EXPECT_EQ(bar.pixels.height, 9 + 30 + 17);
    bar.on_commit = look;
    seat().enter(bar, 100, 20);
    settle();
    EXPECT_EQ(bar.pixels.height, 31 + 30 + 31);
    seat().leave(bar);
    settle();
    EXPECT_EQ(bar.pixels.height, 31 + 30 + 31);
    EXPECT_GE(commits, 3);
    bar.on_commit = {};
}

// Its content moves down and to the right in the window when that has to be larger.
constexpr std::string_view growing = R"(
    local ui, minnow = require("minnow.ui"), require("minnow")
    local state = minnow.state { active = false, log = "" }
    local function log(what) return function() state.log = state.log .. what .. " " end end
    local function grow(what) return function() log(what)(); state.active = true end end
    minnow.command("log", function() local log = state.log; state.log = ""; return log end)
    minnow.command("reset", function() state.active = false end)
    ui.bar { id = "main", height = 30, margin = { 40, 40, 0, 40 }, background = "#ff0000",
             shadow = function() return state.active
               and { blur = 20, color = "#000000" } or { y = 4, blur = 8, color = "#000000" } end,
             content = function() return ui.row { )";

TEST_F(ShellTest, ThePointerRestsWhileTheShadowGrows) {
    // The compositor says again and again where the pointer is, as far as it knows
    // about the window, also between a request from Minnow and its effect.
    bool resting = false;
    const auto tell = loop->on_prepare([&] {
        if (resting) {
            const auto content = window("minnow-main").input->at(0);
            seat().motion(content.x + 5, content.y + 1);
        }
    });
    start(std::string(growing) + R"(
        ui.box { width = 50, height = 30, on_enter = grow("enter"), on_leave = log("leave"),
                 on_click = log("click"), on_scroll = log("scroll") } } end })");
    auto &bar = window("minnow-main");
    const auto before = bar.input->at(0);
    seat().enter(bar, before.x + 5, before.y + 1);
    resting = true;
    settle();
    ASSERT_EQ(bar.input->at(0).y, before.y + 22);
    EXPECT_EQ(command("log"), "enter ");
    resting = false;
    press();
    auto *pointer = seat().pointers.at(0);
    wl_pointer_send_axis(pointer, 1, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(10));
    seat().frame();
    settle();
    EXPECT_EQ(command("log"), "click scroll ");
    seat().leave(bar);
    settle();
    EXPECT_EQ(command("log"), "leave ");
}

TEST_F(ShellTest, TheWindowStaysInPlaceWhileAButtonIsHeld) {
    start(std::string(growing) + R"(
        ui.box { width = 50, height = 30, on_press = grow("press"),
                 on_drag = function(event) log(event.phase .. event.delta_x)() end },
        ui.slider { width = 100, height = 30, knob_size = 0, max = 100, step = 1,
                    on_change = function(value) grow(tostring(value))() end } } end })");
    auto &bar = window("minnow-main");
    const auto before = bar.input->at(0);
    const auto larger = before.y + 22;
    // Sway counts from the place that the window had at the click.
    const auto drag = [&](int from, int to) {
        const auto content = bar.input->at(0);
        seat().enter(bar, content.x + from, content.y + 1);
        seat().button(BTN_LEFT, true);
        settle();
        EXPECT_EQ(bar.input->at(0), content);
        seat().motion(content.x + to, content.y + 1);
        settle();
        seat().button(BTN_LEFT, false);
        settle();
        EXPECT_EQ(bar.input->at(0).y, larger);
    };
    drag(5, 25);
    EXPECT_EQ(command("log"), "press start0 move20 end20 ");
    drag(60, 100);
    EXPECT_EQ(command("log"), "10 50 50 ");
}

TEST_F(ShellTest, FingersStayWhereTheyAreWhileTheShadowGrows) {
    start(std::string(growing) + R"(
        ui.box { width = 50, height = 30, on_press = grow("press"), on_click = log("click") } } end })");
    auto &bar = window("minnow-main");
    const auto before = bar.input->at(0);
    auto *touch = seat().touches.at(0);
    for (int i = 0; i < 2; ++i) {
        const auto content = bar.input->at(0);
        const auto x = wl_fixed_from_int(content.x + 5), y = wl_fixed_from_int(content.y + 1);
        wl_touch_send_down(touch, compositor->serial(), 1, bar.resource, 0, x, y);
        wl_touch_send_frame(touch);
        settle();
        EXPECT_EQ(bar.input->at(0), content);
        wl_touch_send_motion(touch, 2, 0, x, y);
        wl_touch_send_up(touch, compositor->serial(), 3, 0);
        wl_touch_send_frame(touch);
        settle();
        EXPECT_EQ(command("log"), "press click ");
        EXPECT_EQ(bar.input->at(0).y, before.y + 22);
    }
}

TEST_F(ShellTest, ShadowsOfFullPanelsStayOnTheMonitor) {
    start(R"(
        local ui = require("minnow.ui")
        ui.panel { id = "all", width = "fill", height = "fill", open = true, background = "#ff0000", )" +
          std::string(shadow) + R"(, content = function() return ui.row {} end }
        ui.panel { id = "most", width = "fill", height = "fill", margin = 10, open = true,
                   background = "#ff0000", )" +
          std::string(shadow) + R"(, content = function() return ui.row {} end }
    )");
    EXPECT_EQ(window("minnow-all").pixels, (wayland::Size{1920, 1080}));
    EXPECT_EQ(window("minnow-all").pixel(0, 0), red);
    const auto &most = window("minnow-most");
    EXPECT_EQ(most.pixels, (wayland::Size{1920, 1079})) << "9 of the 10 above are enough";
    EXPECT_EQ(most.layer.top, 1);
    EXPECT_EQ(most.input, (std::vector<wayland::Area>{{10, 9, 1900, 1060}}));
    EXPECT_EQ(most.pixel(10, 9), red);
    EXPECT_NE(most.pixel(9, 9), red);
}

TEST_F(ShellTest, ShowsAWindowAgainThatTheCompositorHasClosed) {
    start(plain_bar);
    window("minnow-main").close();
    until([this] { return windows("minnow-main").empty(); });
    until([this] { return windows("minnow-main").size() == 1; });
    settle();
    EXPECT_TRUE(window("minnow-main").mapped);
}

TEST_F(ShellTest, DoesNotFightWithTheCompositor) {
    start(plain_bar);
    for (int again = 5; again >= 0; --again) {
        window("minnow-main").close();
        until([this] { return windows("minnow-main").empty(); });
        if (again > 0) {
            until([this] { return !windows("minnow-main").empty(); });
            settle();
        }
    }
    until([this] { return !messages.empty(); });
    EXPECT_TRUE(messages.front().contains("keeps closing the window 'main'")) << messages.front();
    expected = messages;
    settle();
    EXPECT_TRUE(windows("minnow-main").empty());
    // Other monitors are a reason to try again, and to have as many tries as before.
    compositor->add_output({.compositor = *compositor, .name = "TEST-2", .x = 1920});
    until([this] { return windows("minnow-main").size() == 2; });
    settle();
    windows("minnow-main").front()->close();
    until([this] { return windows("minnow-main").size() == 1; });
    until([this] { return windows("minnow-main").size() == 2; });
}

TEST_F(ShellTest, EndsWhenTheCompositorDoes) {
    start(plain_bar);
    expect_loss = true;
    compositor->die();
    EXPECT_EQ(loop->run(), 1);
    ASSERT_EQ(messages.size(), 1U);
    expected = messages;
}

} // namespace
} // namespace minnow::shell
