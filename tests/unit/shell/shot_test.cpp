#include "base/picture.hpp"
#include "shell/shot.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <png.h>

namespace minnow::shell {
namespace {

constexpr std::uint32_t red = 0xffff0000, green = 0xff00ff00, blue = 0xff0000ff;

class ShotTest : public testing::Test {
  protected:
    ShotTest() {
        std::string name = (std::filesystem::temp_directory_path() / "minnow-shot-XXXXXX").string();
        folder = mkdtemp(name.data());
    }
    ~ShotTest() override { std::filesystem::remove_all(folder); }

    Shot take(std::string_view config, ShotOptions options = {}) {
        std::ofstream(folder / "init.lua") << config;
        options.config = {.folder = folder.string()};
        auto shot = take_shot(*loop, options);
        EXPECT_TRUE(shot) << shot.error().message;
        return shot ? std::move(*shot) : Shot{};
    }
    static std::uint32_t at(const Shot &shot, int x, int y) {
        return shot.pixels.at(static_cast<std::size_t>(y * shot.width + x));
    }

    std::filesystem::path folder;
    std::unique_ptr<Loop> loop = std::move(*Loop::create());
};

constexpr const char *desktop = R"(
    local ui = require("minnow.ui")
    ui.bar { id = "top", height = 30, background = "#ff0000", content = function()
      return ui.row { ui.box { id = "place", width = 40, height = 30, margin_left = 200 } }
    end }
    ui.bar { id = "side", position = "left", width = 50, background = "#0000ff",
             content = function() return ui.row {} end }
    ui.panel { id = "wallpaper", layer = "background", width = "fill", height = "fill", open = true,
               background = "#00ff00", content = function() return ui.row {} end }
    ui.panel { id = "corner", position = "bottom_right", margin = 10, open = true,
               background = "#ff0000", content = function() return ui.box { width = 20, height = 20 } end }
    ui.popup { id = "menu", attach_to = "place", open = true, background = "#0000ff",
               content = function() return ui.box { width = 100, height = 60 } end }
    ui.panel { id = "launcher", width = 60, height = 40, background = "#0000ff",
               content = function() return ui.row {} end }
)";

TEST_F(ShotTest, HasWhatTheUserWantsBehindIt) {
    const auto usual = take("");
    EXPECT_NE(at(usual, 0, 0), at(usual, 16, 0));
    const auto plain = take("", {.background = paint::Color{0x33, 0x66, 0x99}});
    EXPECT_TRUE(std::ranges::all_of(plain.pixels, [](auto pixel) { return pixel == 0xff336699; }));
}

TEST_F(ShotTest, PutsWindowsWhereACompositorWould) {
    const auto shot = take(desktop, {.monitor = {800, 600}});
    EXPECT_EQ(shot.width, 800);
    EXPECT_EQ(shot.height, 600);
    EXPECT_TRUE(shot.problems.empty());
    EXPECT_EQ(at(shot, 0, 0), red);
    EXPECT_EQ(at(shot, 799, 29), red);
    EXPECT_EQ(at(shot, 0, 30), blue) << "below the first bar";
    EXPECT_EQ(at(shot, 49, 599), blue);
    EXPECT_EQ(at(shot, 50, 30), green);
    EXPECT_EQ(at(shot, 789, 589), red);
    EXPECT_EQ(at(shot, 790, 589), green);
    EXPECT_EQ(at(shot, 769, 580), green);
    // Centered below its element: 220 - 50, and 4 away.
    EXPECT_EQ(at(shot, 170, 34), blue);
    EXPECT_EQ(at(shot, 269, 93), blue);
    EXPECT_EQ(at(shot, 169, 34), green);
    EXPECT_EQ(at(shot, 170, 33), green);
    EXPECT_EQ(shot.closed, (std::vector<std::string>{"launcher"}));
}

TEST_F(ShotTest, DrawsOneWindow) {
    const auto shot = take(desktop, {.window = "launcher", .scale = 2});
    EXPECT_EQ(shot.width, 120);
    EXPECT_EQ(shot.height, 80);
    EXPECT_EQ(at(shot, 119, 79), blue);
    ShotOptions options{.window = "nothing"};
    options.config = {.folder = folder.string()};
    const auto missing = take_shot(*loop, options);
    ASSERT_FALSE(missing);
    EXPECT_TRUE(missing.error().message.contains("launcher")) << missing.error().message;
}

TEST_F(ShotTest, TellsWhatIsWrong) {
    const auto broken = take("nonsense");
    EXPECT_FALSE(broken.problems.empty());
    EXPECT_TRUE(broken.pixels.empty());
    const auto partly = take(R"(
        local ui = require("minnow.ui")
        ui.bar { height = 30, background = "#ff0000", content = function() return ui.nonsense() end }
    )");
    EXPECT_EQ(partly.problems.size(), 1U);
    EXPECT_EQ(at(partly, 5, 5), red) << "the rest is drawn";
}

TEST_F(ShotTest, WarnsWhenElementsCoverEachOther) {
    const auto warnings = [&](std::string_view elements) {
        const auto shot = take(R"(
            local ui = require("minnow.ui")
            local function square(more) return ui.progress { style = more, width = 60, shrink = 0 } end
            ui.bar { id = "bar", height = 30, content = function() return )" +
                                   std::string(elements) + " end }",
                               {.monitor = {200, 100}});
        std::string all;
        for (const auto &problem : shot.problems) {
            all += problem.message;
        }
        return all;
    };
    const auto sides = warnings(R"(ui.row {
        ui.row { grow = 1, basis = 0, square() },
        ui.text { "A long title that takes all of the room there is" },
        ui.row { grow = 1, basis = 0, ui.text { "" }, square { id = "second" } },
    })");
    EXPECT_TRUE(sides.contains("in the window 'bar', the progress and the text 'A long title"))
        << sides;
    EXPECT_TRUE(sides.contains("shrink = 0")) << sides;
    const auto later = warnings(R"(ui.column { ui.row { ui.row { width = 20, square { id = "a" } },
                                                        ui.row { square { id = "b" } } } })");
    EXPECT_TRUE(later.contains("the progress with the id 'a' and the progress with the id 'b'"))
        << later;

    for (const auto *fine : {
             "ui.row { ui.row { grow = 1, basis = 0, shrink = 0, square() }, "
             "ui.text { 'A long title that takes all of the room there is' }, square() }",
             "ui.box { square(), square() }",
             "ui.row { square(), square { margin_left = -20 } }",
             "ui.row { square(), ui.row { square { margin = { x = -20 } } } }",
             "ui.row { square(), square { translate_x = -20 } }",
             "ui.row { square(), square { position = 'absolute', left = 10 } }",
             "ui.row { square(), square { left = -10 } }",
             "ui.row { ui.row { width = 20, overflow = 'hidden', square() }, square() }",
             "ui.row { ui.scroll { width = 20, horizontal = true, square() }, square() }",
             "ui.row { ui.row { width = 20, opacity = 0, square() }, square() }",
             "ui.row { ui.row { width = 20, square() }, ui.spacer(), ui.text { '' } }",
             "ui.row { square(), square(), square(), square(), square() }",
         }) {
        EXPECT_EQ(warnings(fine), "") << fine;
    }
}

TEST_F(ShotTest, WaitsForPictures) {
    const std::vector<std::uint32_t> pixels(64, blue);
    std::ofstream(folder / "blue.png", std::ios::binary) << to_png(8, 8, pixels);
    const auto shot = take(R"(
        local ui = require("minnow.ui")
        ui.bar { background = "#ff0000", content = function()
          return ui.row { ui.image { source = "blue.png" }, ui.image { source = "none.png" } }
        end }
    )",
                           {.images = {.helper = MINNOW_IMAGE}});
    EXPECT_EQ(at(shot, 7, 7), blue);
    EXPECT_EQ(at(shot, 8, 7), red);
    EXPECT_NE(at(shot, 8, 8), red) << "the bar is as high as the picture";
    ASSERT_EQ(shot.problems.size(), 1U);
    EXPECT_TRUE(shot.problems.front().message.contains("none.png"));
}

TEST_F(ShotTest, ShowsPicturesFromOtherPrograms) {
    const auto pixels = [](std::uint32_t color) {
        return std::make_shared<const Pixels>(
            Pixels{.width = 8, .height = 8, .data = std::vector<std::uint32_t>(64, color)});
    };
    const auto file = to_png(8, 8, std::vector<std::uint32_t>(64, red));
    const auto sent = Picture::create({.pixels = pixels(blue)});
    const auto encoded = Picture::create({.file = {file.begin(), file.end()}});
    const auto gone = Picture::create({.pixels = pixels(blue)})->name();
    const auto shot = take(R"(
        local ui = require("minnow.ui")
        ui.bar { background = "#00ff00", content = function()
          return ui.row {
            ui.image { source = ")" +
                               sent->name() + R"(" },
            ui.image { source = ")" +
                               encoded->name() + R"(" },
            ui.icon { name = ")" +
                               sent->name() + R"(", size = 8 },
            ui.image { source = ")" +
                               gone + R"(", width = 8, height = 8 },
          }
        end }
    )",
                           {.images = {.helper = MINNOW_IMAGE}});
    EXPECT_EQ(at(shot, 4, 4), blue);
    EXPECT_EQ(at(shot, 12, 4), red);
    EXPECT_EQ(at(shot, 20, 4), blue);
    EXPECT_EQ(at(shot, 28, 4), green);
    EXPECT_TRUE(shot.problems.empty()) << "a program may leave at any time";
}

TEST_F(ShotTest, StarterConfigHasItsTextInTheMiddle) {
    ShotOptions options{.monitor = {800, 600}};
    options.config = {.folder = MINNOW_STARTER};
    const auto shot = take_shot(*loop, options);
    ASSERT_TRUE(shot) << shot.error().message;
    EXPECT_TRUE(shot->problems.empty());
    constexpr int height = 32;
    const auto back = at(*shot, 1, 1);
    EXPECT_EQ(at(*shot, 798, height - 1), back);
    // The name on the left and the time on the right.
    for (const auto &[from, to] : {std::pair(0, 400), std::pair(400, 800)}) {
        int first = height;
        int last = -1;
        for (int y = 0; y < height; ++y) {
            for (int x = from; x < to; ++x) {
                if (at(*shot, x, y) != back) {
                    first = std::min(first, y);
                    last = y;
                }
            }
        }
        ASSERT_LT(first, last);
        // Letters are not quite in the middle of their line.
        EXPECT_NEAR((first + last + 1) / 2.0, height / 2.0, 3);
    }
}

TEST_F(ShotTest, WritesPngFiles) {
    const std::vector<std::uint32_t> pixels{red, green, blue, 0xff123456, 0xffffffff, 0xff000000};
    const auto file = to_png(3, 2, pixels);
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    ASSERT_NE(png_image_begin_read_from_memory(&image, file.data(), file.size()), 0);
    EXPECT_EQ(image.width, 3U);
    EXPECT_EQ(image.height, 2U);
    image.format = PNG_FORMAT_BGRA;
    std::vector<std::uint32_t> read(6);
    ASSERT_NE(png_image_finish_read(&image, nullptr, read.data(), 0, nullptr), 0);
    EXPECT_EQ(read, pixels);
}

} // namespace
} // namespace minnow::shell
