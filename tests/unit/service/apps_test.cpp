#include "service/apps.hpp"

#include "../support/loop_fixture.hpp"
#include "service/app_search.hpp"
#include "support/drives.hpp"
#include "support/slow_folder.hpp"

#include <algorithm>
#include <ctime>
#include <format>
#include <sys/stat.h>

namespace minnow {
namespace {

using namespace std::chrono_literals;
using Lines = std::vector<std::string>;

TEST(AppSearchTest, MakesPlainLetters) {
    EXPECT_EQ(plain_letters("Éditeur ŁÓDŹ Straße Œuvre ÆØÅ"), "editeur lodz strasse oeuvre aeoa");
    EXPECT_EQ(plain_letters("e\u0301A\u0308"), "ea");
    EXPECT_EQ(plain_letters("ΑΘΉΝΑΣ ς ΐ"), "αθηνασ σ ι");
    EXPECT_EQ(plain_letters("Ёлка ЖУК Їжак Ґава"), "елка жук їжак ґава");
    EXPECT_EQ(plain_letters("ファイル 文件 😀"), "ファイル 文件 😀");
    EXPECT_EQ(plain_letters("a\xffz"), "a\xef\xbf\xbdz");
    EXPECT_EQ(plain_letters(""), "");
}

TEST(AppSearchTest, RanksMatches) {
    const auto score = [](std::string_view typed, std::string_view name,
                          std::string_view other = "") {
        return match_app(typed, name, other).value_or(-1);
    };
    // Each is better than the next.
    const std::vector<double> order = {
        score("code", "code"),
        score("code", "code blocks"),
        score("code", "visual studio code"),
        score("vsc", "visual studio code"),
        score("editor", "kate", "text editor\nkate"),
        score("ode", "code"),
        score("dito", "kate", "text editor"),
        score("vscode", "visual studio code"),
        score("nothing", "code"),
    };
    for (std::size_t i = 1; i < order.size(); ++i) {
        EXPECT_GT(order[i - 1], order[i]) << i;
    }
    EXPECT_EQ(order.back(), -1);
    // All words count, in any order.
    EXPECT_GT(score("studio vis", "visual studio code"), 0);
    EXPECT_GT(score(" web   fire ", "firefox", "web browser"), 0);
    EXPECT_EQ(score("fire x", "firefox"), -1);
    EXPECT_GE(score("visual st", "visual studio code"), 90);
    EXPECT_EQ(score("", "code"), 0);
    EXPECT_EQ(score("   ", "code"), 0);
    EXPECT_EQ(score("code", ""), -1);
    // Letters that are far apart are chance.
    EXPECT_EQ(score("abc", "a long name with b and then c"), -1);
}

class Reader : public Effect {
  public:
    explicit Reader(std::function<void()> read) : read_(std::move(read)) {}

  private:
    void run() override { read_(); }
    std::function<void()> read_;
};

class AppsTest : public testing::LoopFixture {
  protected:
    AppsTest() {
        setenv("XDG_RUNTIME_DIR", path("run").c_str(), 1); // without the systemd of the user
        options.folders = {path("user"), path("system")};
        options.history = path("state/apps.json");
        options.desktops = {"Seaside"};
        create();
    }
    void create() {
        apps.reset();
        apps = std::make_unique<Apps>(*loop, commands, options);
        apps->on_problem = [this](const Error &error) { problems.push_back(error.message); };
    }
    void add(const std::string &file, const std::string &name, const std::string &more = "") const {
        put(file, "[Desktop Entry]\nType=Application\nName=" + name + "\n" + more);
    }
    Lines ids() const {
        Lines result;
        for (const auto &app : apps->all()) {
            result.push_back(app.id);
        }
        return result;
    }
    Lines found(std::string_view typed) const {
        Lines result;
        for (const auto *app : apps->search(typed)) {
            result.push_back(app->name);
        }
        return result;
    }
    // A program that writes down how it was started.
    std::string program(const std::string &name = "program") const {
        auto file =
            put(name, "#!/bin/sh\n{ printf '%s\\n' \"$@\"; pwd; echo \"$XDG_ACTIVATION_TOKEN "
                      "$DESKTOP_STARTUP_ID\"; } > '" +
                          path("written") + "'\nmv '" + path("written") + "' '" + path("output") +
                          "'\n");
        chmod(file.c_str(), 0755);
        return file;
    }
    std::string output() {
        EXPECT_TRUE(until([&] { return std::filesystem::exists(path("output")); }));
        auto text = text_of(path("output"));
        std::filesystem::remove(path("output"));
        return text;
    }

    Reactor reactor{*loop};
    Commands commands{*loop};
    Apps::Options options;
    Lines problems;
    std::unique_ptr<Apps> apps;
};

TEST_F(AppsTest, ListsAppsForMenus) {
    add("system/b.desktop", "Beta", "GenericName=Second\nIcon=b\n");
    add("system/a.desktop", "alpha", "Comment=First\nActions=x;\n[Desktop Action x]\nName=X\n");
    add("system/kde/c.desktop", "Gamma");
    add("system/hidden.desktop", "Hidden", "NoDisplay=true\n");
    add("system/other.desktop", "Other", "OnlyShowIn=GNOME;\n");
    add("system/gone.desktop", "Gone", "TryExec=/does/not/exist\n");
    add("system/there.desktop", "There", "TryExec=sh\n");
    add("system/deleted.desktop", "Deleted");
    add("system/changed.desktop", "Original");
    add("user/deleted.desktop", "Deleted", "Hidden=true\n");
    add("user/changed.desktop", "Zeta");
    put("system/readme.txt", "[Desktop Entry]\nType=Application\nName=No\n");
    put("system/broken.desktop", "\xff\0\x01");
    EXPECT_EQ(ids(), (Lines{"a.desktop", "b.desktop", "kde-c.desktop", "there.desktop",
                            "changed.desktop"}));
    const auto &all = apps->all();
    EXPECT_EQ(all[0].description, "First");
    ASSERT_EQ(all[0].actions.size(), 1U);
    EXPECT_EQ(all[1].description, "Second");
    EXPECT_EQ(all[1].icon, "b");
    EXPECT_EQ(all[4].name, "Zeta");
    EXPECT_TRUE(problems.empty());
}

TEST_F(AppsTest, SurvivesLinksInACircle) {
    add("system/editor.desktop", "Editor");
    add("system/kde/player.desktop", "Player");
    std::filesystem::create_directory_symlink(".", path("system/again"));
    std::filesystem::create_directory_symlink("..", path("system/kde/up"));
    std::filesystem::create_directory_symlink("system", path("user"));
    std::vector<std::string> ids;
    for (const auto &app : apps->all()) {
        ids.push_back(app.id);
    }
    EXPECT_EQ(ids, (std::vector<std::string>{"editor.desktop", "kde-player.desktop"}));
}

TEST_F(AppsTest, SearchesNamesAndMore) {
    add("system/firefox.desktop", "Firefox", "GenericName=Web Browser\nExec=/usr/lib/firefox %u\n");
    add("system/files.desktop", "Files", "Keywords=folder;manager;\nExec=nautilus\n");
    add("system/editor.desktop", "Éditeur", "Exec=gedit\n");
    EXPECT_EQ(found("fi"), (Lines{"Files", "Firefox"}));
    EXPECT_EQ(found("browser"), Lines{"Firefox"});
    EXPECT_EQ(found("FOLD"), Lines{"Files"});
    EXPECT_EQ(found("naut"), Lines{"Files"});
    EXPECT_EQ(found("edit"), Lines{"Éditeur"});
    EXPECT_EQ(found("édi"), Lines{"Éditeur"});
    EXPECT_EQ(found("frfx"), Lines{"Firefox"});
    EXPECT_EQ(found("usr"), Lines{});
    EXPECT_EQ(found("").size(), 3U);
    EXPECT_EQ(apps->search("", 2).size(), 2U);
    EXPECT_EQ(found(std::string(100000, 'f')), Lines{});
}

TEST_F(AppsTest, RemembersWhatIsUsed) {
    const auto exec = "Exec=" + program() + "\n";
    add("system/files.desktop", "Files", exec);
    add("system/firefox.desktop", "Firefox", exec);
    add("system/zed.desktop", "Zed", exec);
    EXPECT_EQ(found("fi"), (Lines{"Files", "Firefox"}));
    ASSERT_TRUE(apps->launch("firefox.desktop"));
    EXPECT_EQ(found("fi"), (Lines{"Firefox", "Files"}));
    EXPECT_EQ(ids()[0], "firefox.desktop");
    ASSERT_TRUE(until([&] { return text_of(options.history).contains("firefox.desktop"); }));

    // Another one, later, without a list.
    create();
    ASSERT_TRUE(apps->launch("zed"));
    ASSERT_TRUE(apps->launch("zed"));
    ASSERT_TRUE(until([&] { return text_of(options.history).contains("zed.desktop"); }));
    create();
    EXPECT_EQ(ids(), (Lines{"zed.desktop", "firefox.desktop", "files.desktop"}));

    // What was popular long ago is not any more.
    const auto now = static_cast<long long>(std::time(nullptr));
    put("state/apps.json", std::format(R"({{"files.desktop": {{"score": 2, "time": {}}},
                                            "zed.desktop": {{"score": 50, "time": {}}}}})",
                                       now, now - 100LL * 24 * 60 * 60));
    create();
    EXPECT_EQ(ids(), (Lines{"files.desktop", "zed.desktop", "firefox.desktop"}));
}

TEST_F(AppsTest, SurvivesABrokenHistory) {
    add("system/a.desktop", "A", "Exec=" + program() + "\n");
    add("system/b.desktop", "B", "Exec=" + program() + "\n");
    for (const std::string &text : std::initializer_list<std::string>{
             "", " ", "null", "5", "\"text\"", "[1]", "{}", "{\"a.desktop\": 5}",
             "{\"a.desktop\": {\"score\": -5, \"time\": \"x\"}}",
             "{\"a.desktop\": {\"score\": 1e999}}", "{\"a.desktop\": {\"score\": 1",
             "{\"a\xff.desktop\": {\"score\": 1}}", std::string(100'000, '['),
             // Too large to read.
             std::format(R"({{"b.desktop": {{"score": 9, "time": {}}}, "x": "{}"}})",
                         std::time(nullptr), std::string(std::size_t{2} << 20, 'x'))}) {
        put("state/apps.json", text);
        create();
        EXPECT_EQ(ids(), (Lines{"a.desktop", "b.desktop"})) << text.substr(0, 40);
    }
    // Times as far in the past as a number can go are long ago, not now.
    for (const auto *time : {"-9223372036854775808", "9223372036854775808"}) {
        put("state/apps.json", std::format(R"({{"a.desktop": {{"score": 9, "time": {}}},
                            "b.desktop": {{"score": 1, "time": {}}}}})",
                                           time, std::time(nullptr)));
        create();
        EXPECT_EQ(ids(), (Lines{"b.desktop", "a.desktop"})) << time;
    }
    std::filesystem::remove(options.history);
    create();
    ASSERT_TRUE(apps->launch("b.desktop"));
    EXPECT_EQ(ids(), (Lines{"b.desktop", "a.desktop"}));
    ASSERT_TRUE(until([&] { return text_of(options.history).contains("b.desktop"); }));

    // It does not grow without end.
    std::string many = "{";
    for (int i = 0; i < 2000; ++i) {
        many += std::format("\"{}.desktop\": {{\"score\": 1, \"time\": 5}},\n", i);
    }
    many.back() = ' ';
    many[many.size() - 2] = '}';
    put("state/apps.json", many);
    create();
    ASSERT_TRUE(apps->launch("b.desktop"));
    ASSERT_TRUE(until([&] { return text_of(options.history).contains("\"b.desktop\""); }));
    EXPECT_LE(std::ranges::count(text_of(options.history), '{'), 501);
}

TEST_F(AppsTest, StartsApps) {
    const auto exec = program("my program");
    add("system/app.desktop", "App",
        "Exec=\"" + exec + "\" %U --name %c\nPath=" + path("system") +
            "\nActions=new\n[Desktop Action new]\nName=New\nExec=\"" + exec + "\" --new\n");
    ASSERT_TRUE(apps->launch("app.desktop", {.targets = {"/a", "b c"}, .token = "token-1"}));
    EXPECT_EQ(output(), "/a\nb c\n--name\nApp\n" + path("system") + "\ntoken-1 token-1\n");
    ASSERT_TRUE(apps->launch("app.desktop", {.action = "new"}));
    EXPECT_EQ(output(), "--new\n" + path("system") + "\n \n");

    // With a terminal around it.
    add("system/top.desktop", "Top", "Exec=top -d 1\nTerminal=true\nNoDisplay=true\n");
    options.terminal = {exec, "-e"};
    create();
    ASSERT_TRUE(apps->launch("top"));
    const auto text = output();
    EXPECT_TRUE(text.starts_with("-e\ntop\n-d\n1\n")) << text;
}

TEST_F(AppsTest, SaysWhyAnAppDoesNotStart) {
    add("system/app.desktop", "App", "Exec=/does/not/exist\n");
    add("system/empty.desktop", "Empty");
    add("system/deleted.desktop", "Deleted", "Exec=true\nHidden=true\n");
    const auto message = [&](std::string_view id, const LaunchOptions &how = {}) {
        const auto result = apps->launch(id, how);
        return result ? std::string("it started") : result.error().message;
    };
    EXPECT_EQ(message("none"), "There is no app called none");
    EXPECT_EQ(message("deleted"), "There is no app called deleted");
    EXPECT_EQ(message("../system/app"), "There is no app called ../system/app");
    EXPECT_TRUE(message("app").starts_with("Could not start App: ")) << message("app");
    EXPECT_EQ(message("app", {.action = "x"}), "Could not start App: It has no action called x");
    EXPECT_EQ(message("empty"), "Could not start Empty: It does not say which program to start");
    EXPECT_FALSE(std::filesystem::exists(options.history));
}

TEST_F(AppsTest, FindsTheAppOfAWindow) {
    add("system/org.gnome.Nautilus.desktop", "Files", "Icon=files\n");
    add("system/kde/konsole.desktop", "Konsole", "NoDisplay=true\n");
    add("system/code.desktop", "Code", "StartupWMClass=code-url-handler\n");
    add("system/steam.desktop", "Steam");
    const auto name = [&](std::string_view id) {
        const auto app = apps->find(id);
        return app ? app->name : "none";
    };
    EXPECT_EQ(name("org.gnome.Nautilus"), "Files");
    EXPECT_EQ(name("org.gnome.Nautilus.desktop"), "Files");
    EXPECT_EQ(name("kde-konsole.desktop"), "Konsole");
    EXPECT_EQ(name("Steam"), "Steam");
    EXPECT_EQ(name("code-url-handler"), "Code");
    EXPECT_EQ(name("unknown"), "none");
    EXPECT_EQ(name(""), "none");
    EXPECT_EQ(name(std::string(5000, '-')), "none");
    EXPECT_EQ(name(std::string("a\0b", 3)), "none");
}

TEST_F(AppsTest, NoticesChanges) {
    add("system/a.desktop", "A");
    int runs = 0;
    Lines seen;
    Scope readers;
    auto &watch = readers.add<Reader>([&] {
        ++runs;
        seen = ids();
    });
    EXPECT_EQ(seen, Lines{"a.desktop"});
    // Also in a folder that did not exist, and in one inside it.
    add("user/b.desktop", "B");
    ASSERT_TRUE(until([&] { return seen.size() == 2; }));
    std::filesystem::create_directory(path("user/inner"));
    run_for(300ms);
    add("user/inner/c.desktop", "C");
    ASSERT_TRUE(until([&] { return seen.size() == 3; }));
    std::filesystem::remove(path("system/a.desktop"));
    ASSERT_TRUE(until([&] { return seen == Lines{"b.desktop", "inner-c.desktop"}; }));

    // Without a reader there is no list, and nothing wakes up.
    readers.remove(watch);
    Reactor::stop_unused_services();
    runs = 0;
    add("user/d.desktop", "D");
    int turns = 0;
    const auto end = Loop::Clock::now() + 300ms;
    while (Loop::Clock::now() < end) {
        loop->turn(end - Loop::Clock::now());
        ++turns;
    }
    EXPECT_EQ(turns, 1);
    EXPECT_EQ(runs, 0);
    EXPECT_EQ(ids().size(), 3U);
}

TEST_F(AppsTest, NoDriveHoldsUpTheList) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        add("system/a.desktop", "Alpha", "TryExec=sh\n");
        add("system/hidden.desktop", "Hidden");
        add("live/b.desktop", "Beta", "Comment=Text\nActions=x;\n[Desktop Action x]\nName=X\n");
        add("live/kde/c.desktop", "Gamma", "TryExec=/does/not/exist\n");
        add("live/kde/d.desktop", "Delta");
        add("live/hidden.desktop", "Hidden", "Hidden=true\n");
        // What is only on the dead drive is not there.
        add("system/e.desktop", "Epsilon", "TryExec=no-such-program\n");
        const std::string before = std::getenv("PATH");
        setenv("PATH", (drives.dead + "/bin:" + before).c_str(), 1);
        options.folders = {drives.dead + "/apps", drives.live, path("system")};
        const Lines expected = {"a.desktop", "b.desktop", "kde-d.desktop"};
        for (const auto patience : {20000ms, 0ms}) {
            create();
            // The dead one may take all the time there is, but only once.
            drive_patience = 50ms;
            EXPECT_FALSE(Errand::ask(drives.dead, [&] {
                static_cast<void>(access(drives.dead.c_str(), F_OK));
                return "";
            }));
            drive_patience = patience;
            Lines seen;
            Scope readers;
            readers.add<Reader>([&] { seen = ids(); });
            if (patience > 0ms) {
                EXPECT_EQ(seen, expected);
            }
            ASSERT_TRUE(until([&] { return seen == expected; }));
            EXPECT_EQ(apps->search("beta")[0]->description, "Text");
            EXPECT_EQ(apps->search("beta")[0]->actions[0].name, "X");

            // Changes there show up, also in a folder inside.
            add("live/kde/f.desktop", "Zeta");
            ASSERT_TRUE(until([&] { return seen.size() == 4; }));
            std::filesystem::remove(path("live/kde/f.desktop"));
            ASSERT_TRUE(until([&] { return seen == expected; }));
            // It comes to rest, although one drive never answers.
            run_for(500ms);
            int turns = 0;
            for (const auto end = Loop::Clock::now() + 300ms; Loop::Clock::now() < end; ++turns) {
                loop->turn(end - Loop::Clock::now());
            }
            EXPECT_EQ(turns, 1);
        }
        EXPECT_EQ(problems, Lines{});
    });
}

TEST_F(AppsTest, WaitsForSlowProgramsThatAppsNeed) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        chmod(put("real/there", "#!/bin/sh\n").c_str(), 0755);
        add("system/a.desktop", "Alpha", "TryExec=there\n");
        add("system/b.desktop", "Beta", "TryExec=" + drives.dead + "/there\n");
        add("system/c.desktop", "Gamma", "TryExec=not-there\n");
        add("live/d.desktop", "Delta", "TryExec=there\n");
        add("live/e.desktop", "Epsilon");
        setenv("PATH", (drives.dead + ":" + std::getenv("PATH")).c_str(), 1);
        options.folders = {path("system"), drives.live};
        {
            testing::SlowFolder drive(drives.connection.get(), path("real"));
            drive.hang();
            drive_patience = disk_patience = 50ms;
            create();
            Lines seen;
            Scope readers;
            readers.add<Reader>([&] { seen = ids(); });
            ASSERT_TRUE(until([&] { return seen == Lines{"e.desktop"}; }));
            drive.delay = 20ms;
            drive.go_on();
            ASSERT_TRUE(until([&] { return seen.size() == 4; }));
            EXPECT_EQ(seen, (Lines{"a.desktop", "b.desktop", "d.desktop", "e.desktop"}));
        }
        drives.connection.reset();
    });
}

TEST_F(AppsTest, WaitsForProgramsOnADriveThatIsGoneForLong) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        chmod(put("real/there", "#!/bin/sh\n").c_str(), 0755);
        add("system/a.desktop", "Alpha", "TryExec=there\n");
        add("system/b.desktop", "Beta");
        setenv("PATH", (std::getenv("PATH") + (":" + drives.dead)).c_str(), 1);
        {
            testing::SlowFolder drive(drives.connection.get(), path("real"));
            drive.hang();
            drive_patience = disk_patience = errand_patience = 50ms;
            create();
            Lines seen;
            Scope readers;
            readers.add<Reader>([&] { seen = ids(); });
            run_for(1s);
            EXPECT_EQ(seen, Lines{"b.desktop"});
            drive.go_on();
            EXPECT_TRUE(until([&] { return seen.size() == 2; }));
        }
        drives.connection.reset();
    });
}

TEST_F(AppsTest, OrderFollowsWhenTheHistoryComesLate) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        put("real/apps.json", R"({"b.desktop": {"score": 5, "time": 4000000000}})");
        add("system/a.desktop", "Alpha");
        add("system/b.desktop", "Beta");
        options.history = drives.dead + "/apps.json";
        {
            testing::SlowFolder drive(drives.connection.get(), path("real"));
            drive.hang();
            drive_patience = disk_patience = 50ms;
            create();
            Lines seen;
            Scope readers;
            readers.add<Reader>([&] { seen = ids(); });
            ASSERT_TRUE(until([&] { return seen.size() == 2; }));
            EXPECT_EQ(seen[0], "a.desktop");
            drive.go_on();
            EXPECT_TRUE(until([&] { return seen[0] == "b.desktop"; }));
            apps.reset();
        }
        drives.connection.reset();
    });
}

TEST_F(AppsTest, NeverStartsAnotherVersionThanTheUsersOwn) {
    testing::with_drives(folder, [&](testing::Drives &) {
        // The kernel does not remember where these lead, like after a new start.
        const auto asleep = "/proc/self/root" + folder;
        add("user/x.desktop", "Mine", "Exec=true\n");
        add("system/x.desktop", "Theirs", "Exec=true\n");
        options.folders = {asleep + "/user", path("system")};
        create();
        drive_patience = disk_patience = 0ms;
        const auto result = apps->launch("x");
        ASSERT_FALSE(result);
        EXPECT_TRUE(result.error().message.contains("Try again in a moment"))
            << result.error().message;
        drive_patience = disk_patience = 20s;
        // As soon as the disk has said something.
        ASSERT_TRUE(until([&] {
            const auto app = apps->find("x");
            return app && app->name == "Mine";
        }));
    });
}

TEST_F(AppsTest, StartsAppsAlthoughADriveIsGone) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        const auto exec = "Exec=" + program() + "\n";
        add("system/near.desktop", "Near", exec + "StartupWMClass=other-name\n");
        add("live/kde/far.desktop", "Far", exec);
        options.folders = {drives.dead + "/apps", drives.live, path("system")};
        create();
        drive_patience = 100ms;
        EXPECT_EQ(apps->launch("none").error().message,
                  "There is no app called none. The drive with " + drives.dead +
                      "/apps does not answer");
        drive_patience = 20s;
        for (const std::string name : {"near", "kde-far"}) {
            const auto started = apps->launch(name);
            ASSERT_TRUE(started) << started.error().message;
            output();
        }
        EXPECT_EQ(apps->find("other-name")->name, "Near");
        EXPECT_FALSE(apps->find("unknown"));
        ASSERT_TRUE(until([&] { return text_of(options.history).contains("kde-far.desktop"); }));

        // What cannot be read is not written over.
        options.history = drives.dead + "/apps.json";
        create();
        ASSERT_TRUE(apps->launch("near"));
        EXPECT_EQ(problems, Lines{"The drive with " + options.history + " does not answer"});
        EXPECT_EQ(ids(), (Lines{"kde-far.desktop", "near.desktop"}));
    });
}

// Whatever is installed here.
TEST_F(AppsTest, ReadsTheRealFolders) {
    auto real = Apps::Options::from_environment();
    real.history = path("history");
    options = real;
    create();
    for (const auto &app : apps->all()) {
        EXPECT_FALSE(app.name.empty());
        EXPECT_TRUE(apps->find(app.id)) << app.id;
    }
}

} // namespace
} // namespace minnow
