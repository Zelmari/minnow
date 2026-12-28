#include "service/settings.hpp"

#include "../support/loop_fixture.hpp"
#include "base/fd.hpp"
#include "support/drives.hpp"
#include "support/slow_folder.hpp"

#include <fcntl.h>
#include <filesystem>
#include <sys/file.h>
#include <sys/stat.h>
#include <thread>

namespace minnow {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct Reader : Effect {
    explicit Reader(std::function<void()> body) : body(std::move(body)) {}
    void run() override { body(); }
    std::function<void()> body;
};

class SettingsTest : public testing::LoopFixture {
  protected:
    std::unique_ptr<Settings> open() {
        auto settings =
            std::make_unique<Settings>(*loop, *writer, watcher, path("config/settings.json"));
        settings->on_problem = [this](const Error &error) { problems.push_back(error.message); };
        return settings;
    }
    std::string file() const { return text_of(path("config/settings.json")); }
    std::string value(std::string_view name) {
        return std::string(settings->get(name).value_or("nothing"));
    }
    // Ends Minnow and starts it again.
    void restart() {
        settings.reset();
        writer = std::make_unique<FileWriter>(*loop);
        settings = open();
    }

    std::unique_ptr<FileWriter> writer = std::make_unique<FileWriter>(*loop);
    FileWatcher watcher{*loop};
    std::vector<std::string> problems;
    std::unique_ptr<Settings> settings = open();
};

TEST_F(SettingsTest, KeepsValues) {
    EXPECT_EQ(value("theme"), "nothing");
    ASSERT_TRUE(settings->set("theme", "\"dark\""));
    ASSERT_TRUE(settings->set("size", " [ 1, 2.5,\n true ] "));
    ASSERT_TRUE(settings->set("a \"name\"\n", "{\"b\": null}"));
    EXPECT_EQ(value("size"), "[1,2.5,true]");
    restart();
    EXPECT_EQ(value("theme"), "\"dark\"");
    EXPECT_EQ(value("size"), "[1,2.5,true]");
    EXPECT_EQ(value("a \"name\"\n"), "{\"b\":null}");
    EXPECT_EQ(settings->names(), (std::vector<std::string>{"theme", "size", "a \"name\"\n"}));
    ASSERT_TRUE(settings->remove("size"));
    EXPECT_EQ(value("size"), "nothing");
    restart();
    EXPECT_EQ(value("size"), "nothing");
    EXPECT_EQ(file(), "{\n  \"theme\": \"dark\",\n  \"a \\\"name\\\"\\n\": {\"b\":null}\n}\n");
    EXPECT_TRUE(problems.empty());
}

TEST_F(SettingsTest, DoesNothingUntilItIsUsed) {
    put("config/settings.json", "{ broken");
    restart();
    loop->turn(0ms);
    EXPECT_TRUE(problems.empty());
    static_cast<void>(settings->get("x"));
    EXPECT_EQ(problems.size(), 1U);
}

TEST_F(SettingsTest, GoesOnWithoutADriveThatDoesNotAnswer) {
    testing::with_drives(folder, [&](testing::Drives &drives) {
        FileWatcher own_watcher(*loop);
        const auto open_at = [&](const std::string &file) {
            settings = std::make_unique<Settings>(*loop, *writer, own_watcher, file);
            settings->on_problem = [&](const Error &error) { problems.push_back(error.message); };
        };
        const auto file = drives.live + "/settings.json";
        std::ofstream(file) << R"({"theme": "dark", "size": 1, "old": 2})";
        // It is there at once if the drive answers in time.
        drive_patience = 20s;
        open_at(file);
        EXPECT_EQ(value("theme"), "\"dark\"");

        // What is changed before the answer counts, also if it was removed.
        drive_patience = 0ms;
        open_at(file);
        ASSERT_TRUE(settings->remove("old"));
        ASSERT_TRUE(settings->set("size", "5"));
        std::string seen;
        Reactor reactor(*loop);
        std::optional<Scope> scope(std::in_place);
        scope->add<Reader>([&] { seen = value("theme"); });
        ASSERT_TRUE(until([&] { return seen == "\"dark\""; }));
        EXPECT_EQ(value("size") + value("old"), "5nothing");
        ASSERT_TRUE(until(
            [&] { return text_of(file) == "{\n  \"theme\": \"dark\",\n  \"size\": 5\n}\n"; }));

        scope.reset();
        open_at(drives.dead + "/settings.json");
        ASSERT_TRUE(settings->set("theme", "\"light\""));
        EXPECT_EQ(value("theme"), "\"light\"");
        EXPECT_TRUE(problems.empty());
        drive_patience = 100ms;
        drives.connection.reset();
        settings.reset();
        writer.reset();
    });
}

// "pins" is taken, changed and saved, as a config does it.
class LateSettingsTest : public SettingsTest {
  protected:
    void with_late_file(const std::function<void(testing::SlowFolder &)> &action) {
        testing::with_drives(folder, [&](testing::Drives &drives) {
            drive_patience = disk_patience = 50ms;
            put("real/settings.json", R"({"pins": [1,2], "other": 1})");
            {
                FileWatcher own_watcher(*loop);
                testing::SlowFolder drive(drives.connection.get(), path("real"));
                drive.hang();
                open_at = [&] {
                    settings = std::make_unique<Settings>(*loop, *writer, own_watcher,
                                                          drives.dead + "/settings.json");
                    settings->on_late = [&] { ++late; };
                    settings->on_problem = [&](const Error &error) {
                        problems.push_back(error.message);
                    };
                };
                open_at();
                action(drive);
                settings.reset();
                writer.reset();
                EXPECT_EQ(text_of(path("real/settings.json")), expected);
            }
            drives.connection.reset();
        });
    }
    std::string add_a_pin() {
        auto pins = std::string(settings->get("pins").value_or("[]"));
        pins.insert(pins.size() - 1, pins == "[]" ? "3" : ",3");
        const auto result = settings->set("pins", pins);
        return result ? "" : result.error().message;
    }
    std::function<void()> open_at;
    int late = 0;
    std::string expected = "{\n  \"pins\": [1,2,3],\n  \"other\": 1\n}\n";
};

TEST_F(LateSettingsTest, NobodySavesADefaultOverThem) {
    with_late_file([&](testing::SlowFolder &drive) {
        EXPECT_TRUE(add_a_pin().ends_with("their drive does not answer. Try again later"));
        EXPECT_FALSE(settings->set("other", "2")) << "it could depend on what is missing";
        EXPECT_FALSE(settings->remove("other"));
        drive.go_on();
        ASSERT_TRUE(until([&] { return late == 1; }));
        // The config may still have its default somewhere.
        EXPECT_TRUE(add_a_pin().contains("It has to be loaded again")) << add_a_pin();
        EXPECT_EQ(value("pins"), "[1,2]");
        // A new one did not work.
        settings->go_on(settings->start_again());
        EXPECT_FALSE(settings->set("other", "2"));
        static_cast<void>(settings->start_again());
        // Or it has read the file itself, but the old one stays.
        settings->go_on({.names = {"unknown"}});
        EXPECT_EQ(late, 1);
        settings->go_on({.names = {"unknown", "pins"}});
        EXPECT_EQ(late, 2);
        EXPECT_FALSE(settings->set("other", "2"));
        static_cast<void>(settings->start_again());
        EXPECT_EQ(add_a_pin(), "");
        EXPECT_EQ(late, 2);
    });
}

TEST_F(LateSettingsTest, EffectsAndNamesCountToo) {
    with_late_file([&](testing::SlowFolder &drive) {
        {
            Reactor reactor(*loop);
            Scope scope;
            scope.add<Reader>([&] { value("pins"); });
        }
        EXPECT_FALSE(settings->set("pins", "[3]"));
        open_at();
        EXPECT_TRUE(settings->names().empty());
        EXPECT_FALSE(settings->set("pins", "[3]"));
        // As if there was a new config each time.
        drive.go_on();
        ASSERT_TRUE(until([&] {
            static_cast<void>(settings->start_again());
            return value("pins") == "[1,2]";
        }));
        static_cast<void>(settings->start_again());
        EXPECT_EQ(add_a_pin(), "");
    });
}

TEST_F(LateSettingsTest, NothingWasMissed) {
    expected = "{\n  \"pins\": [1,2],\n  \"other\": 1,\n  \"new\": 1\n}\n";
    with_late_file([&](testing::SlowFolder &drive) {
        EXPECT_EQ(value("new"), "nothing");
        EXPECT_FALSE(settings->set("new", "1"));
        drive.go_on();
        ASSERT_TRUE(until([&] { return settings->set("new", "1").has_value(); }));
        EXPECT_EQ(late, 0);
    });
}

// Somebody else may have changed it since then.
TEST_F(LateSettingsTest, SavesOnlyOnceWhatWasSavedLate) {
    expected = R"({"pins": [1,2], "other": 3})";
    const auto patience = std::exchange(FileWriter::give_up_after, 1500ms);
    with_late_file([&](testing::SlowFolder &drive) {
        drive.go_on();
        ASSERT_TRUE(until([&] { return value("other") == "1"; }));
        static_cast<void>(settings->start_again());
        drive.hang();
        ASSERT_TRUE(settings->set("other", "2"));
        ASSERT_TRUE(until([&] { return !problems.empty(); }));
        drive.go_on();
        const auto file = folder + "/dead/settings.json";
        ASSERT_TRUE(until([&] { return text_of(path("real/settings.json")).contains("2\n}"); }));
        run_for(500ms);
        std::ofstream(file) << expected;
        EXPECT_TRUE(until([&] { return value("other") == "3"; }));
    });
    FileWriter::give_up_after = patience;
}

TEST_F(LateSettingsTest, RemembersOnlySoManyNames) {
    with_late_file([&](testing::SlowFolder &drive) {
        for (int i = 0; i < 100'000; ++i) {
            settings->get("unknown" + std::to_string(i));
        }
        EXPECT_LE(settings->start_again().names.size(), 1000U);
        settings->get("pins");
        drive.go_on();
        ASSERT_TRUE(until([&] { return late == 1; }));
        static_cast<void>(settings->start_again());
        EXPECT_EQ(add_a_pin(), "");
    });
}

// Nothing can be missed then, so nothing may keep the config from saving.
TEST_F(LateSettingsTest, AFileThatDoesNotExistCanBeWritten) {
    expected = "{\n  \"pins\": [3]\n}\n";
    with_late_file([&](testing::SlowFolder &drive) {
        fs::remove(path("real/settings.json"));
        EXPECT_NE(add_a_pin(), "");
        drive.go_on();
        ASSERT_TRUE(until([&] { return add_a_pin().empty(); }));
        EXPECT_EQ(late, 0);
    });
}

TEST_F(LateSettingsTest, AFileWithAMistakeCanBeWritten) {
    expected = "{\n  \"pins\": [3]\n}\n";
    with_late_file([&](testing::SlowFolder &drive) {
        put("real/settings.json", "{\"pins\": [1,2");
        EXPECT_NE(add_a_pin(), "");
        drive.go_on();
        ASSERT_TRUE(until([&] { return add_a_pin().empty(); }));
        EXPECT_EQ(late, 0);
        EXPECT_EQ(problems.size(), 1U);
        settings.reset();
        writer = std::make_unique<FileWriter>(*loop);
        EXPECT_EQ(text_of(path("real/settings.json.broken")), "{\"pins\": [1,2");
    });
}

TEST_F(SettingsTest, NobodySavesADefaultOverAFileThatFailsForAWhile) {
    const auto file = put("config/settings.json", R"({"pins": [1,2]})");
    chmod(file.c_str(), 0);
    int late = 0;
    settings->on_late = [&] { ++late; };
    EXPECT_EQ(value("pins"), "nothing");
    const auto refused = settings->set("pins", "[3]");
    ASSERT_FALSE(refused);
    EXPECT_TRUE(refused.error().message.contains("Permission denied. Correct that"))
        << refused.error().message;
    EXPECT_EQ(problems.size(), 1U);
    chmod(file.c_str(), 0600);
    EXPECT_FALSE(settings->set("pins", "[3]"));
    EXPECT_EQ(late, 1);
    static_cast<void>(settings->start_again());
    EXPECT_EQ(value("pins"), "[1,2]");
    EXPECT_TRUE(settings->set("pins", "[1,2,3]"));
}

// The next Minnow must not begin with what the last one was about to replace.
TEST_F(SettingsTest, WaitsForWhatAnEarlierMinnowSaves) {
    setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
    const auto file = put("config/settings.json", R"({"a": 1})");
    writer->update(
        file,
        [&](const Result<std::string> &) {
            while (!fs::exists(path("go"))) {
                std::this_thread::sleep_for(1ms);
            }
            return R"({"a": 2})";
        },
        limits::settings);
    writer = std::make_unique<FileWriter>(*loop);
    EXPECT_EQ(value("a"), "nothing");
    EXPECT_FALSE(settings->set("a", "3"));
    put("go", "");
    ASSERT_TRUE(until([&] { return value("a") == "2"; }));
    unsetenv("XDG_RUNTIME_DIR");
}

TEST_F(SettingsTest, WritesOnceSomeTimeAfterTheFirstChange) {
    const auto start = Loop::Clock::now();
    for (int i = 0; i <= 50; ++i) {
        ASSERT_TRUE(settings->set("volume", std::to_string(i)));
        loop->turn(1ms);
    }
    EXPECT_FALSE(fs::exists(path("config/settings.json")));
    ASSERT_TRUE(until([&] { return fs::exists(path("config/settings.json")); }));
    EXPECT_GE(Loop::Clock::now() - start, 1s);
    EXPECT_EQ(file(), "{\n  \"volume\": 50\n}\n");
}

TEST_F(SettingsTest, SkipsWritingWhatIsTheSame) {
    ASSERT_TRUE(settings->set("a", "1"));
    restart();
    const auto before = fs::last_write_time(path("config/settings.json"));
    ASSERT_TRUE(settings->set("a", " 1 "));
    ASSERT_TRUE(settings->remove("missing"));
    restart();
    EXPECT_EQ(fs::last_write_time(path("config/settings.json")), before);
}

TEST_F(SettingsTest, RefusesWhatItCannotSave) {
    EXPECT_EQ(settings->set("a", "nan").error().message,
              "Could not save \"a\": it is not valid JSON");
    EXPECT_FALSE(settings->set("a", ""));
    EXPECT_FALSE(settings->set("a", "1 2"));
    EXPECT_FALSE(settings->set("a", "\"\xff\""));
    EXPECT_FALSE(settings->set("\xff", "1"));
    EXPECT_FALSE(settings->set("a", '"' + std::string(limits::settings, 'x') + '"'));
    EXPECT_EQ(value("a"), "nothing");
    ASSERT_TRUE(settings->set("big", "123456789012345678901234567890"));
    EXPECT_EQ(value("big"), "123456789012345678901234567890");
    for (int i = 0; i < 999; ++i) {
        ASSERT_TRUE(settings->set(std::to_string(i), "1"));
    }
    EXPECT_FALSE(settings->set("one more", "1"));
}

TEST_F(SettingsTest, AcceptsOnlyWhatFitsIntoTheFile) {
    const std::string name = "a \"name\"";
    std::string text(limits::settings, 'x');
    while (!text.empty() && !settings->set(name, '"' + text + '"')) {
        text.pop_back();
    }
    EXPECT_GT(text.size(), limits::settings - 40);
    EXPECT_FALSE(settings->set("b", "1")) << "there is no room left";
    restart();
    EXPECT_EQ(value(name).size(), text.size() + 2);
    EXPECT_LE(fs::file_size(path("config/settings.json")), limits::settings);
    ASSERT_TRUE(settings->set(name, "1"));
    ASSERT_TRUE(settings->set("b", "2"));
    restart();
    EXPECT_EQ(value("b"), "2");
    EXPECT_TRUE(problems.empty());
}

TEST_F(SettingsTest, KeepsACopyOfABrokenFile) {
    const std::string broken = "{\n  \"a\": 1,\n  \"b\" 2\n}\n";
    put("config/settings.json", broken);
    EXPECT_EQ(value("a"), "nothing");
    ASSERT_EQ(problems.size(), 1U);
    EXPECT_TRUE(problems[0].contains("settings.json has a mistake in line 3: ")) << problems[0];
    restart();
    EXPECT_EQ(file(), broken) << "reading alone changes nothing";
    ASSERT_TRUE(settings->set("c", "3"));
    restart();
    EXPECT_EQ(value("c"), "3");
    EXPECT_EQ(text_of(path("config/settings.json.broken")), broken);

    // An older copy is not lost either.
    put("config/settings.json", "[]");
    settings = open();
    ASSERT_TRUE(settings->set("c", "4"));
    restart();
    EXPECT_EQ(value("c"), "4");
    EXPECT_EQ(text_of(path("config/settings.json.broken")), broken);
    EXPECT_EQ(text_of(path("config/settings.json.broken-2")), "[]");
}

// Editors that empty a file before they write, and full disks, leave this behind.
TEST_F(SettingsTest, KeepsItsValuesWhenTheFileIsEmpty) {
    put("config/settings.json", R"({"a": 1, "b": 2})");
    EXPECT_EQ(value("a"), "1");
    put("config/settings.json", "");
    ASSERT_TRUE(until([&] { return !problems.empty(); }));
    EXPECT_TRUE(problems[0].contains("settings.json is empty. ")) << problems[0];
    EXPECT_EQ(value("a"), "1");
    ASSERT_TRUE(settings->set("c", "3"));
    restart();
    EXPECT_EQ(file(), "{\n  \"a\": 1,\n  \"b\": 2,\n  \"c\": 3\n}\n");

    EXPECT_EQ(value("a"), "1");
    fs::remove(path("config/settings.json"));
    EXPECT_TRUE(until([&] { return value("a") == "nothing"; })) << "this is how to start again";
}

// What another program does while it saves.
class LockedSettingsTest : public SettingsTest {
  protected:
    void lock() {
        put("config/settings.json", R"({"a": 1})");
        held.reset(::open(path("config/settings.json.lock").c_str(), O_RDWR | O_CREAT, 0600));
        ASSERT_EQ(flock(held.get(), LOCK_EX | LOCK_NB), 0);
    }
    Fd held;
};

TEST_F(LockedSettingsTest, WaitsForOtherPrograms) {
    lock();
    ASSERT_TRUE(settings->set("b", "2"));
    settings.reset();
    run_for(200ms);
    EXPECT_EQ(file(), R"({"a": 1})");
    put("config/settings.json", R"({"a": 5, "c": 5})");
    held.reset();
    writer.reset();
    EXPECT_EQ(file(), "{\n  \"a\": 5,\n  \"c\": 5,\n  \"b\": 2\n}\n");
}

TEST_F(LockedSettingsTest, WaitsForTextInAnEmptyFile) {
    lock();
    ASSERT_TRUE(settings->set("b", "2"));
    settings.reset();
    put("config/settings.json", "");
    const auto start = Loop::Clock::now();
    held.reset();
    run_for(100ms);
    put("config/settings.json", R"({"a": 5})");
    const bool in_time = Loop::Clock::now() - start < 500ms;
    writer.reset();
    if (in_time) {
        EXPECT_EQ(file(), "{\n  \"a\": 5,\n  \"b\": 2\n}\n");
    }
}

TEST_F(SettingsTest, LosesNothingWhenTwoProgramsSave) {
    for (int i = 0; i < 25; ++i) {
        auto other_writer = std::make_unique<FileWriter>(*loop);
        auto other =
            std::make_unique<Settings>(*loop, *other_writer, watcher, path("config/settings.json"));
        const auto name = std::to_string(i);
        ASSERT_TRUE(settings->set("mine" + name, name));
        ASSERT_TRUE(other->set("other" + name, name));
        // Both save in a process of their own.
        settings.reset();
        other.reset();
        other_writer.reset();
        restart();
        ASSERT_EQ(value("mine" + name), name);
        ASSERT_EQ(value("other" + name), name);
    }
    EXPECT_EQ(settings->names().size(), 50U);
    EXPECT_TRUE(problems.empty());
}

TEST_F(SettingsTest, NeverWritesMoreThanItCanRead) {
    ASSERT_TRUE(settings->set("mine", '"' + std::string(limits::settings / 2, 'x') + '"'));
    const auto others = "{\"others\": \"" + std::string(limits::settings / 2, 'y') + "\"}";
    put("config/settings.json", others);
    ASSERT_TRUE(until([&] { return !problems.empty(); }));
    EXPECT_TRUE(problems[0].contains("too many settings")) << problems[0];
    EXPECT_EQ(file(), others);
}

TEST_F(SettingsTest, NeverReplacesAFileItCannotRead) {
    put("config/settings.json", std::string(limits::settings + 1, ' '));
    ASSERT_TRUE(settings->set("a", "1"));
    EXPECT_EQ(value("a"), "1");
    restart();
    EXPECT_EQ(fs::file_size(path("config/settings.json")), limits::settings + 1);
    EXPECT_FALSE(problems.empty());
}

TEST_F(SettingsTest, AcceptsAnEmptyFileCommentsAndTrailingCommas) {
    put("config/settings.json", "\n");
    EXPECT_EQ(value("a"), "nothing");
    put("config/settings.json", "{ // my settings\n \"a\": 1, \"a\": 2, }");
    settings = open();
    EXPECT_EQ(value("a"), "2") << "the last one counts";
    EXPECT_TRUE(problems.empty());
}

TEST_F(SettingsTest, ReportsAMistakeOnlyOnce) {
    int looks = 0;
    FileWatcher other(*loop);
    put("config/settings.json", "{\"a\": 1");
    EXPECT_EQ(value("a"), "nothing");
    EXPECT_EQ(problems.size(), 1U);
    // The file is read again, but it is the same.
    const auto watch = other.file(path("config/settings.json"), [&] { ++looks; });
    put("config/settings.json", "{\"a\": 1");
    ASSERT_TRUE(until([&] { return looks > 0; }));
    run_for(300ms);
    EXPECT_EQ(problems.size(), 1U);
    put("config/settings.json", "{\"b\": 1");
    EXPECT_TRUE(until([&] { return problems.size() == 2; }));
}

TEST_F(SettingsTest, FollowsChangesToTheFile) {
    Reactor reactor(*loop);
    put("config/settings.json", R"({"a": 1, "b": 1, "c": 1})");
    std::string a, b, names;
    int runs = 0;
    Scope scope;
    scope.add<Reader>([&] {
        a = value("a");
        ++runs;
    });
    scope.add<Reader>([&] { b = value("b"); });
    scope.add<Reader>([&] {
        names.clear();
        for (const auto &name : settings->names()) {
            names += name;
        }
    });
    EXPECT_EQ(a + b, "11");
    EXPECT_EQ(names, "abc");
    put("config/settings.json", R"({"a": 1, "b": 2, "d": 1})");
    ASSERT_TRUE(until([&] { return b == "2"; }));
    EXPECT_EQ(names, "abd");
    EXPECT_EQ(runs, 1) << "nothing changed for this one";
    put("config/settings.json", "oops");
    ASSERT_TRUE(until([&] { return !problems.empty(); }));
    EXPECT_EQ(value("b"), "2") << "a mistake does not take the old values away";
    ASSERT_TRUE(settings->set("a", "5"));
    loop->turn(0ms);
    EXPECT_EQ(a, "5");
}

TEST_F(SettingsTest, MergesWhatChangedOnBothSides) {
    put("config/settings.json", R"({"a": 1, "b": 1, "gone": 1})");
    ASSERT_TRUE(settings->set("a", "2"));
    ASSERT_TRUE(settings->remove("gone"));
    put("config/settings.json", R"({"a": 3, "b": 3, "gone": 3, "new": 3})");
    restart();
    EXPECT_EQ(file(), "{\n  \"a\": 2,\n  \"b\": 3,\n  \"new\": 3\n}\n");
}

TEST_F(SettingsTest, NeverReturnsToAnOlderValueWhileSaving) {
    // Reading the file while a newer text is on its way must not bring back the old one.
    ASSERT_TRUE(settings->set("a", "0"));
    std::string seen;
    for (int i = 1; i <= 4; ++i) {
        ASSERT_TRUE(settings->set("a", std::to_string(i)));
        const auto end = Loop::Clock::now() + 700ms;
        while (Loop::Clock::now() < end) {
            loop->turn(10ms);
            ASSERT_EQ(value("a"), std::to_string(i));
        }
    }
    restart();
    EXPECT_EQ(value("a"), "4");
}

TEST_F(SettingsTest, TriesAgainAfterAFailedWrite) {
    ASSERT_TRUE(settings->set("a", "1"));
    put("config", ""); // a file where the folder should be
    ASSERT_TRUE(until([&] { return !problems.empty(); }));
    fs::remove(path("config"));
    EXPECT_EQ(value("a"), "1");
    restart();
    EXPECT_EQ(value("a"), "1");
}

} // namespace
} // namespace minnow
