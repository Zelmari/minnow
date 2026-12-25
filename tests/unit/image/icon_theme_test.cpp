#include "files.hpp"
#include "image/program/icon_theme.hpp"

#include <gtest/gtest.h>
#include <string>
#include <sys/stat.h>

namespace minnow::image {
namespace {

std::string folder(const std::string &name, const std::string &rest) {
    return "[" + name + "]\n" + rest + "\n";
}

class IconThemeTest : public testing::Test {
  protected:
    void theme(const std::string &base, const std::string &name, const std::string &directories,
               const std::string &sections, const std::string &inherits = "") {
        files.write(base + "/" + name + "/index.theme",
                    "# A comment\n[Icon Theme]\nName=" + name + "\nInherits=" + inherits +
                        "\nDirectories=" + directories + "\n\n" + sections);
    }
    void icon(const std::string &path) { files.write(path, "x"); }

    // The path below the test's folder, or "" if there is none.
    std::string find(const IconThemes::Query &query) {
        IconThemes themes({files.path() + "/home", files.path() + "/usr"},
                          {files.path() + "/pixmaps"});
        const auto found = themes.find(query);
        return found ? found->substr(files.path().size() + 1) : "";
    }

    TemporaryFolder files;
};

TEST_F(IconThemeTest, PrefersTheRightSizeAndScale) {
    theme("usr", "a", "16,24,24@2,48,any",
          folder("16", "Size=16\nType=Fixed") + folder("24", "Size=24\nType=Fixed") +
              folder("24@2", "Size=24\nScale=2\nType=Fixed") + folder("48", "Size=48\nType=Fixed") +
              folder("any", "Size=128\nMinSize=8\nMaxSize=512\nType=Scalable"));
    for (const auto *name : {"16/x.png", "24/x.png", "24@2/x.png", "48/x.png", "any/x.svg"}) {
        icon(std::string("usr/a/") + name);
    }
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 16}), "usr/a/16/x.png");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 24}), "usr/a/24/x.png");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 24, .scale = 2}), "usr/a/24@2/x.png");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 24, .scale = 1.5F}), "usr/a/24@2/x.png");
    // Nothing was made for this size, so the drawing is better than any bitmap.
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 33}), "usr/a/any/x.svg");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 48, .scale = 2}), "usr/a/any/x.svg");
}

TEST_F(IconThemeTest, ShrinksABitmapRatherThanEnlargingIt) {
    theme("usr", "a", "16,32,256",
          folder("16", "Size=16") + folder("32", "Size=32") + folder("256", "Size=256"));
    icon("usr/a/16/x.png");
    icon("usr/a/32/x.png");
    icon("usr/a/256/x.png");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 20}), "usr/a/32/x.png");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 18}), "usr/a/16/x.png") << "by threshold";
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 48}), "usr/a/256/x.png");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 512}), "usr/a/256/x.png");
}

TEST_F(IconThemeTest, DrawingsForTheSizeOnScreenComeFirst) {
    theme("usr", "a", "16,24,64",
          folder("16", "Size=16\nType=Fixed") + folder("24", "Size=24\nType=Fixed") +
              folder("64", "Size=64\nType=Fixed"));
    icon("usr/a/16/x.svg");
    icon("usr/a/24/x.svg");
    icon("usr/a/64/x.svg");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 24, .scale = 3}), "usr/a/24/x.svg");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 17}), "usr/a/16/x.svg");
}

TEST_F(IconThemeTest, SearchesParentsThenHicolorThenLooseFiles) {
    const std::string sections = folder("s", "Size=24");
    theme("usr", "a", "s", sections, "hicolor, b,c");
    theme("usr", "b", "s", sections, "d");
    theme("usr", "c", "s", sections, "a");
    theme("usr", "d", "s", sections);
    theme("usr", "hicolor", "s", sections);
    const auto expect = [&](const std::string &path) {
        icon(path);
        EXPECT_EQ(find({.name = "x", .theme = "a", .size = 24}), path);
    };
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 24}), "");
    expect("pixmaps/x.png");
    expect("usr/x.png");
    expect("usr/hicolor/s/x.png");
    expect("usr/c/s/x.png");
    expect("usr/d/s/x.png");
    expect("usr/b/s/x.png");
    expect("usr/a/s/x.png");
    EXPECT_EQ(find({.name = "x", .theme = "none", .size = 24}), "usr/hicolor/s/x.png");
}

TEST_F(IconThemeTest, ThemesMaySpreadOverSeveralFolders) {
    theme("usr", "a", "s", folder("s", "Size=24"));
    icon("usr/a/s/x.png");
    icon("usr/a/s/y.png");
    icon("home/a/s/x.png");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 24}), "home/a/s/x.png");
    EXPECT_EQ(find({.name = "y", .theme = "a", .size = 24}), "usr/a/s/y.png");
}

TEST_F(IconThemeTest, IconsMayBringTheirFolder) {
    theme("usr", "hicolor", "s", folder("s", "Size=24"));
    icon("app/tray-1.png");
    icon("app/hicolor/s/tray-2.png");
    const auto extra = files.path() + "/app";
    EXPECT_EQ(find({.name = "tray-1", .size = 24, .folder = extra}), "app/tray-1.png");
    EXPECT_EQ(find({.name = "tray-2", .size = 24, .folder = extra}), "app/hicolor/s/tray-2.png");
    EXPECT_EQ(find({.name = "tray-1", .size = 24}), "");
}

TEST_F(IconThemeTest, FindsLessSpecificNamesOnlyWhenAsked) {
    theme("usr", "hicolor", "s", folder("s", "Size=24"));
    icon("usr/hicolor/s/battery-symbolic.svg");
    icon("usr/hicolor/s/battery-level.png");
    EXPECT_EQ(find({.name = "battery-level-80-symbolic", .size = 24}), "");
    EXPECT_EQ(find({.name = "battery-level-80-symbolic", .size = 24, .generic = true}),
              "usr/hicolor/s/battery-symbolic.svg");
    EXPECT_EQ(find({.name = "battery-level-80", .size = 24, .generic = true}),
              "usr/hicolor/s/battery-level.png");
    EXPECT_EQ(find({.name = "-x-", .size = 24, .generic = true}), "");
}

TEST_F(IconThemeTest, NamesCannotLeadElsewhere) {
    theme("usr", "a", "s,../../secret,..",
          folder("s", "Size=24") + folder("../../secret", "Size=24"));
    icon("secret/x.png");
    icon("usr/a/s/x.y.png");
    EXPECT_EQ(find({.name = "x", .theme = "a", .size = 24}), "");
    EXPECT_EQ(find({.name = "../../../secret/x", .theme = "a", .size = 24}), "");
    EXPECT_EQ(find({.name = "x", .theme = "../secret", .size = 24}), "");
    EXPECT_EQ(find({.name = "", .theme = "", .size = 24}), "");
    EXPECT_EQ(find({.name = std::string(5000, 'x'), .theme = "a", .size = 24}), "");
    EXPECT_EQ(find({.name = "x.y", .theme = "a", .size = 24}), "usr/a/s/x.y.png");
    EXPECT_EQ(find({.name = "x.y.png", .theme = "a", .size = 24}), "usr/a/s/x.y.png");
}

TEST_F(IconThemeTest, SurvivesBrokenIndexFiles) {
    icon("usr/hicolor/s/x.png");
    const std::string broken[] = {
        "",
        "[",
        "]\n=\n[]\n===",
        "[Icon Theme]",
        "Size=1\n[Icon Theme]\nDirectories=s\n[s",
        "[Icon Theme]\nDirectories=,,,\nInherits=,,\n",
        "[Icon Theme]\nInherits=hicolor,hicolor\nDirectories=s\n[s]\nSize=-5\nScale=0\nMinSize=x\n",
        std::string(100, '\0'),
        std::string(2 << 20, '['),
    };
    for (const auto &text : broken) {
        files.write("usr/hicolor/index.theme", text);
        find({.name = "x", .theme = "hicolor", .size = 24});
    }
    files.write("usr/hicolor/index.theme",
                "[Icon Theme]\r\nDirectories = s \r\n[s]\r\nSize = 99999999999\r\nSize=24\r\n");
    EXPECT_EQ(find({.name = "x", .theme = "hicolor", .size = 24}), "usr/hicolor/s/x.png");
    EXPECT_EQ(find({.name = "x", .theme = "hicolor", .size = -1, .scale = -1}),
              "usr/hicolor/s/x.png");
}

} // namespace
} // namespace minnow::image
