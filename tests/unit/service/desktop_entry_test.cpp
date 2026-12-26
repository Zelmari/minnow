#include "service/desktop_entry.hpp"

#include <cstdlib>
#include <gtest/gtest.h>

namespace minnow {
namespace {

using Lines = std::vector<std::string>;

std::optional<DesktopEntry> parse(std::string_view text, const Lines &languages = {},
                                  const Lines &desktops = {}) {
    return DesktopEntry::parse(text, languages, desktops);
}

std::vector<Lines> expand(std::string_view exec, const Lines &targets = {},
                          const std::string &icon = "") {
    DesktopEntry entry;
    entry.name = "My App";
    entry.icon = icon;
    auto result = expand_exec(exec, entry, "/apps/my.desktop", targets);
    return result ? *result : std::vector<Lines>{{"error", result.error().message}};
}

TEST(DesktopEntryTest, ReadsEverything) {
    const auto entry = parse(R"(# a comment
[Other Group]
Name=Wrong

[Desktop Entry]
Type=Application
Name = Fire\sfox
GenericName=Web Browser
Comment=Browse the web\nand more
Keywords=web;inter\;net;;www
Icon=firefox
Exec=firefox %u
TryExec=firefox
Path=/tmp
StartupWMClass=Navigator
Terminal=true
Actions=new;missing;private;
[Desktop Action private]
Name=Private Window
Icon=private
Exec=firefox --private
[Desktop Action new]
Name=New Window
Exec=firefox --new
)");
    ASSERT_TRUE(entry);
    EXPECT_EQ(entry->name, "Fire fox");
    EXPECT_EQ(entry->generic_name, "Web Browser");
    EXPECT_EQ(entry->comment, "Browse the web and more");
    EXPECT_EQ(entry->keywords, (Lines{"web", "inter;net", "www"}));
    EXPECT_EQ(entry->icon, "firefox");
    EXPECT_EQ(entry->exec, "firefox %u");
    EXPECT_EQ(entry->try_exec, "firefox");
    EXPECT_EQ(entry->folder, "/tmp");
    EXPECT_EQ(entry->window_class, "Navigator");
    EXPECT_TRUE(entry->terminal);
    EXPECT_FALSE(entry->hidden);
    EXPECT_FALSE(entry->no_display);
    // In the order the app asks for.
    ASSERT_EQ(entry->actions.size(), 2U);
    EXPECT_EQ(entry->actions[0].id, "new");
    EXPECT_EQ(entry->actions[0].exec, "firefox --new");
    EXPECT_EQ(entry->actions[1].name, "Private Window");
    EXPECT_EQ(entry->actions[1].icon, "private");
}

TEST(DesktopEntryTest, PicksTheBestLanguage) {
    const std::string text = "[Desktop Entry]\nType=Application\nName[de]=Dateien\nName=Files\n"
                             "Name[de_AT]=Ordner\nName[fr]=Fichiers\nComment[fr]=Salut\n"
                             "Name[broken=x\n";
    EXPECT_EQ(parse(text)->name, "Files");
    EXPECT_EQ(parse(text, {"de_DE", "de"})->name, "Dateien");
    EXPECT_EQ(parse(text, {"de_AT", "de"})->name, "Ordner");
    EXPECT_EQ(parse(text, {"es", "fr"})->name, "Fichiers");
    EXPECT_EQ(parse(text, {"es"})->comment, "");
}

TEST(DesktopEntryTest, KnowsWhereToShow) {
    const std::string start = "[Desktop Entry]\nType=Application\nName=App\n";
    const Lines desktops{"Seaside", "wlroots"};
    EXPECT_FALSE(parse(start, {}, desktops)->no_display);
    EXPECT_TRUE(parse(start + "NoDisplay=true\n", {}, desktops)->no_display);
    EXPECT_TRUE(parse(start + "OnlyShowIn=GNOME;KDE;\n", {}, desktops)->no_display);
    EXPECT_FALSE(parse(start + "OnlyShowIn=GNOME;wlroots;\n", {}, desktops)->no_display);
    EXPECT_TRUE(parse(start + "NotShowIn=Seaside\n", {}, desktops)->no_display);
    EXPECT_FALSE(parse(start + "NotShowIn=GNOME;\n", {}, desktops)->no_display);
    EXPECT_TRUE(parse(start + "Hidden=true\n", {}, desktops)->hidden);
}

TEST(DesktopEntryTest, RefusesWhatIsNoApp) {
    EXPECT_FALSE(parse(""));
    EXPECT_FALSE(parse("Type=Application\nName=App\n"));
    EXPECT_FALSE(parse("[Desktop Entry]\nType=Link\nName=App\n"));
    EXPECT_FALSE(parse("[Desktop Entry\nType=Application\n"));
    EXPECT_FALSE(parse("[]\n[=\n=\n[Desktop Entry]\n=\n[a]=b\n"));
    const auto broken = parse(std::string("[Desktop Entry]\nType=Application\nName=a\xff\x01z") +
                              '\0' + "\nExec=\\\nKeywords=\\;\\");
    ASSERT_TRUE(broken);
    EXPECT_TRUE(broken->name.starts_with("a\xef\xbf\xbd z"));
}

TEST(DesktopEntryTest, ReadsTheLanguageOfTheUser) {
    const auto with = [](const char *language, const char *all, const char *messages,
                         const char *lang) {
        setenv("LANGUAGE", language, 1);
        setenv("LC_ALL", all, 1);
        setenv("LC_MESSAGES", messages, 1);
        setenv("LANG", lang, 1);
        auto result = languages_from_environment();
        for (const char *name : {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"}) {
            unsetenv(name);
        }
        return result;
    };
    EXPECT_EQ(with("", "", "", "de_AT.UTF-8"), (Lines{"de_AT", "de"}));
    EXPECT_EQ(with("", "", "fr", "de_AT.UTF-8"), (Lines{"fr"}));
    EXPECT_EQ(with("", "sr_RS.UTF-8@latin", "fr", "de"),
              (Lines{"sr_RS@latin", "sr_RS", "sr@latin", "sr"}));
    EXPECT_EQ(with("pt_BR:es", "", "", "de"), (Lines{"pt_BR", "pt", "es", "de"}));
    EXPECT_EQ(with("pt_BR:es", "C", "", "de"), Lines{});
    EXPECT_EQ(with("", "", "", "C.UTF-8"), Lines{});
}

TEST(DesktopEntryTest, SplitsCommands) {
    EXPECT_EQ(expand("app --flag  value"), (std::vector<Lines>{{"app", "--flag", "value"}}));
    EXPECT_EQ(expand(R"("/opt/My App/run" "a \"b\" \$HOME \\ \` c" d""e "")"),
              (std::vector<Lines>{{"/opt/My App/run", "a \"b\" $HOME \\ ` c", "de", ""}}));
    EXPECT_EQ(expand(R"(app a\ b)"), (std::vector<Lines>{{"app", "a b"}}));
    EXPECT_EQ(expand("app \"open")[0][0], "error");
    EXPECT_EQ(expand("")[0][0], "error");
    EXPECT_EQ(expand("   ")[0][0], "error");
    EXPECT_EQ(expand("%f")[0][0], "error");
}

TEST(DesktopEntryTest, FillsInFieldCodes) {
    EXPECT_EQ(
        expand("app %i %c %k %d %m 100%% %", {}, "pic"),
        (std::vector<Lines>{{"app", "--icon", "pic", "My App", "/apps/my.desktop", "100%", "%"}}));
    EXPECT_EQ(expand("app %i %U %F %u %f"), (std::vector<Lines>{{"app"}}));
    const Lines targets{"file:///a%20b/%C3%A4", "https://x.org/a%20b"};
    EXPECT_EQ(expand("app %U -- end", targets),
              (std::vector<Lines>{{"app", targets[0], targets[1], "--", "end"}}));
    EXPECT_EQ(expand("app %F", targets), (std::vector<Lines>{{"app", "/a b/ä", targets[1]}}));
    // One program for each, if it can only open one.
    EXPECT_EQ(expand("app --open=%f", targets),
              (std::vector<Lines>{{"app", "--open=/a b/ä"}, {"app", "--open=" + targets[1]}}));
    EXPECT_EQ(expand("app %u", {"x"}), (std::vector<Lines>{{"app", "x"}}));
    // It does not say, so they come last.
    EXPECT_EQ(expand("app -a", {"file://host/x%", "%f"}),
              (std::vector<Lines>{{"app", "-a", "/x%", "%f"}}));
}

} // namespace
} // namespace minnow
