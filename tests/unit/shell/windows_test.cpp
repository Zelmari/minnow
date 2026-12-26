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
