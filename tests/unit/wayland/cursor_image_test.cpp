#include "wayland/cursor_image.hpp"

#include "base/files.hpp"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <random>

#include "support/drives.hpp"

namespace minnow::wayland {
namespace {

struct Picture {
    std::uint32_t size, width, height, hot_x, hot_y, color;
};

std::vector<std::uint8_t> cursor_file(const std::vector<Picture> &pictures) {
    std::vector<std::uint8_t> file;
    const auto add = [&](std::uint32_t number) {
        for (int shift = 0; shift < 32; shift += 8) {
            file.push_back(static_cast<std::uint8_t>(number >> shift));
        }
    };
    add(0x72756358);
    add(16);
    add(0x10000);
    add(static_cast<std::uint32_t>(pictures.size()));
    auto place = static_cast<std::uint32_t>(16 + 12 * pictures.size());
    for (const auto &picture : pictures) {
        add(0xfffd0002);
        add(picture.size);
        add(place);
        place += 36 + picture.width * picture.height * 4;
    }
    for (const auto &picture : pictures) {
        for (const auto number : {36U, 0xfffd0002U, picture.size, 1U, picture.width, picture.height,
                                  picture.hot_x, picture.hot_y, 0U}) {
            add(number);
        }
        for (std::uint32_t i = 0; i < picture.width * picture.height; ++i) {
            add(picture.color);
        }
    }
    return file;
}

TEST(CursorImage, PicksTheClosestSize) {
    const auto file = cursor_file({{24, 24, 24, 1, 2, 0xff0000ff}, {48, 48, 40, 3, 4, 0xff00ff00}});
    const auto small = read_cursor(file, 20);
    ASSERT_TRUE(small);
    EXPECT_EQ(small->size, (Size{24, 24}));
    EXPECT_EQ(small->pixels[0], 0xff0000ffU);
    const auto large = read_cursor(file, 64);
    ASSERT_TRUE(large);
    EXPECT_EQ(large->size, (Size{48, 40}));
    EXPECT_EQ(large->hot_x, 3);
    EXPECT_EQ(large->hot_y, 4);
    EXPECT_EQ(large->pixels.size(), 48U * 40U);
}

TEST(CursorImage, RefusesBrokenFiles) {
    const auto file = cursor_file({{24, 24, 24, 1, 2, 0xff0000ff}});
    EXPECT_FALSE(read_cursor({}, 24));
    for (std::size_t length = 0; length < file.size(); length += 7) {
        EXPECT_FALSE(read_cursor(std::span(file).first(length), 24)) << length;
    }
    EXPECT_FALSE(read_cursor(cursor_file({{24, 0, 24, 0, 0, 0}}), 24));
    EXPECT_FALSE(read_cursor(cursor_file({{24, 24, 24, 25, 0, 0}}), 24));
    EXPECT_FALSE(read_cursor(cursor_file({}), 24));
    // Random damage must never read outside of the file.
    std::mt19937 random(1);
    for (int round = 0; round < 20000; ++round) {
        auto broken = file;
        for (int i = 0; i < 4; ++i) {
            broken[random() % 64] = static_cast<std::uint8_t>(random());
        }
        if (const auto image = read_cursor(broken, 24)) {
            ASSERT_EQ(image->pixels.size(), static_cast<std::size_t>(image->size.width) *
                                                static_cast<std::size_t>(image->size.height));
        }
    }
}

class CursorThemeTest : public ::testing::Test {
  protected:
    void SetUp() override {
        std::string pattern = ::testing::TempDir() + "minnow-cursors-XXXXXX";
        root = mkdtemp(pattern.data());
        setenv("XCURSOR_PATH", root.c_str(), 1);
        setenv("XCURSOR_SIZE", "24", 1);
        setenv("XCURSOR_THEME", "mine", 1);
    }
    void TearDown() override { std::filesystem::remove_all(root); }

    void add(const std::string &theme, const std::string &name, std::uint32_t color) {
        const auto folder = root / theme / "cursors";
        std::filesystem::create_directories(folder);
        const auto data = cursor_file({{24, 24, 24, 0, 0, color}, {48, 48, 48, 0, 0, color}});
        std::ofstream(folder / name, std::ios::binary)
            .write(reinterpret_cast<const char *>(data.data()),
                   static_cast<std::streamsize>(data.size()));
    }
    void inherit(const std::string &theme, const std::string &parents) {
        std::filesystem::create_directories(root / theme);
        std::ofstream(root / theme / "index.theme")
            << "[Icon Theme]\nName=Test\nInherits=" << parents << "\n";
    }
    static std::uint32_t color(Cursor cursor) {
        const auto image = find_cursor(cursor, 1);
        return image ? image->pixels[0] : 0;
    }

    std::filesystem::path root;
};

TEST_F(CursorThemeTest, FollowsInheritedThemes) {
    inherit("mine", "first, second");
    inherit("second", "mine"); // a circle
    add("mine", "default", 1);
    add("second", "hand2", 2); // the old name of "pointer"
    add("default", "text", 3);
    EXPECT_EQ(color(Cursor::normal), 1U);
    EXPECT_EQ(color(Cursor::pointer), 2U);
    EXPECT_EQ(color(Cursor::text), 3U);
    EXPECT_EQ(color(Cursor::wait), 0U);
}

TEST_F(CursorThemeTest, UsesTheSizeForTheScale) {
    add("mine", "default", 1);
    EXPECT_EQ(find_cursor(Cursor::normal, 1)->size, (Size{24, 24}));
    EXPECT_EQ(find_cursor(Cursor::normal, 2)->size, (Size{48, 48}));
    setenv("XCURSOR_SIZE", "nonsense", 1);
    EXPECT_EQ(find_cursor(Cursor::normal, 1)->size, (Size{24, 24}));
}

TEST_F(CursorThemeTest, SkipsDrivesThatDoNotAnswer) {
    minnow::testing::with_drives(root.string(), [&](minnow::testing::Drives &drives) {
        inherit("live/mine", "second");
        add("live/mine", "default", 1);
        add("second", "text", 2);
        setenv("XCURSOR_PATH", (drives.dead + ":" + drives.live + ":" + root.string()).c_str(), 1);
        drive_patience = std::chrono::milliseconds(100);
        EXPECT_FALSE(read_file_in_time(drives.dead + "/a"));
        // The dead one is known now, and may not take more time.
        drive_patience = std::chrono::seconds(20);
        EXPECT_EQ(color(Cursor::normal), 1U);
        EXPECT_EQ(color(Cursor::text), 2U);
        EXPECT_EQ(color(Cursor::wait), 0U);
    });
}

TEST(Cursor, HasTheNamesFromCss) {
    EXPECT_EQ(cursor_name(Cursor::normal), "default");
    EXPECT_EQ(cursor_name(Cursor::nwse_resize), "nwse-resize");
    EXPECT_EQ(cursor_name(Cursor::zoom_out), "zoom-out");
}

} // namespace
} // namespace minnow::wayland
