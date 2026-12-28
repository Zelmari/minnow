#include "fixture.hpp"

#include "script/time.hpp"
#include "script/zone.hpp"

#include <algorithm>
#include <cstdlib>
#include <random>
#include <thread>

namespace minnow::script {
namespace {

// Uses the C library's own rules for a zone.
class LocalZone {
  public:
    explicit LocalZone(const char *name) {
        setenv("TZ", (std::string(":") + name).c_str(), 1);
        tzset();
    }
    ~LocalZone() {
        unsetenv("TZ");
        tzset();
    }
    LocalZone(const LocalZone &) = delete;
    LocalZone &operator=(const LocalZone &) = delete;
    static std::tm at(std::int64_t time) {
        const auto seconds = static_cast<std::time_t>(time);
        std::tm result{};
        localtime_r(&seconds, &result);
        return result;
    }
};

std::string text(const std::tm &time) {
    std::array<char, 100> result;
    return {result.data(), std::strftime(result.data(), result.size(), "%F %T %z %Z %u %j", &time)};
}

constexpr auto zones = {
    "Europe/Berlin", "America/New_York",    "Asia/Tokyo",        "Asia/Kolkata",
    "Pacific/Apia",  "Australia/Lord_Howe", "America/Sao_Paulo", "Asia/Kathmandu",
    "Europe/Dublin", "Africa/Casablanca",   "America/Nuuk",      "Etc/GMT+5",
    "UTC",           "Antarctica/Troll"};

TEST(ZoneTest, AgreesWithTheLibrary) {
    std::mt19937_64 random(7);
    std::uniform_int_distribution<std::int64_t> any(-3'000'000'000, 6'000'000'000);
    for (const auto *name : zones) {
        const auto zone = Zone::load(name);
        ASSERT_TRUE(zone) << zone.error().message;
        const LocalZone local(name);
        for (int i = 0; i < 20000; ++i) {
            const auto time = any(random);
            ASSERT_EQ(text(zone->at(time)), text(LocalZone::at(time))) << name << " " << time;
        }
        // Every second around the changes of some years.
        for (const std::int64_t year : {2026, 2045}) {
            const auto start = (year - 1970) * 31'556'952;
            auto before = LocalZone::at(start).tm_gmtoff;
            for (auto time = start; time < start + 31'556'952; time += 900) {
                const auto offset = LocalZone::at(time).tm_gmtoff;
                if (offset != std::exchange(before, offset)) {
                    for (auto close = time - 901; close < time + 2; ++close) {
                        ASSERT_EQ(text(zone->at(close)), text(LocalZone::at(close))) << name;
                    }
                }
            }
        }
    }
}

TEST(ZoneTest, SuggestsNames) {
    EXPECT_EQ(Zone::load("Asia/Tokio").error().message,
              "There is no time zone 'Asia/Tokio'. Did you mean 'Asia/Tokyo'?");
    EXPECT_EQ(Zone::load("asia/tokyo").error().message, "There is no time zone 'asia/tokyo'.");
    for (const auto *name : {"", "/etc/localtime", "../../etc/passwd", "Europe", "a\nb",
                             "tzdata.zi", "Europe/", "zone.tab"}) {
        EXPECT_FALSE(Zone::load(name)) << name;
    }
}

TEST(ZoneTest, BrokenFiles) {
    std::string file = "TZif2";
    file.append(15, '\0');
    file += std::string("\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\1\0\0\0\4", 24);
    file += std::string("\0\0\0\0\0\0UTC\0", 10);
    const auto good = file + file + "\nEST5EDT,M3.2.0,M11.1.0\n";
    const auto zone = Zone::parse(good);
    ASSERT_TRUE(zone);
    EXPECT_EQ(text(zone->at(1'782'864'000)), "2026-06-30 20:00:00 -0400 EDT 2 181");
    std::mt19937 random(3);
    for (std::size_t size = 0; size < good.size(); ++size) {
        const auto cut = Zone::parse(std::string_view(good).substr(0, size));
        if (cut) {
            cut->at(1'782'864'000);
        }
    }
    for (int i = 0; i < 100000; ++i) {
        auto broken = good;
        for (int j = 0; j < 3; ++j) {
            broken[random() % broken.size()] = static_cast<char>(random());
        }
        const auto result = Zone::parse(broken);
        if (result) {
            for (const std::int64_t time : {INT64_MIN, std::int64_t{0}, INT64_MAX}) {
                text(result->at(time));
            }
        }
    }
}

TEST(TimeTest, KnowsHowOftenAFormatChanges) {
    EXPECT_EQ(finest_unit("%H:%M:%S"), Unit::second);
    EXPECT_EQ(finest_unit("%H:%M"), Unit::minute);
    EXPECT_EQ(finest_unit("%-I %p"), Unit::hour);
    EXPECT_EQ(finest_unit("%A, %-d %B"), Unit::day);
    EXPECT_EQ(finest_unit("100%% sure"), Unit::day);
    EXPECT_FALSE(finest_unit("%"));
    EXPECT_FALSE(finest_unit("%Q"));
    EXPECT_FALSE(finest_unit(std::string(5000, 'x')));
}

TEST(TimeTest, WakesWhenTheNextUnitBegins) {
    for (const auto *name : zones) {
        const LocalZone local(name);
        for (std::int64_t now = 1'767'225'600; now < 1'767'225'600 + 31'536'000; now += 9973) {
            const auto before = LocalZone::at(now);
            EXPECT_EQ(next_start(now, before, Unit::second), now + 1);
            const auto minute = next_start(now, before, Unit::minute);
            EXPECT_EQ(LocalZone::at(minute).tm_sec, 0);
            EXPECT_LE(minute, now + 60);
            for (const auto unit : {Unit::hour, Unit::day}) {
                const auto next = next_start(now, before, unit);
                ASSERT_GT(next, now);
                ASSERT_LE(next, now + (unit == Unit::hour ? 3600 : 25 * 3600));
                // The value is still the same just before, unless the clocks changed.
                const auto last = LocalZone::at(next - 1);
                if (last.tm_gmtoff == before.tm_gmtoff) {
                    EXPECT_EQ(unit == Unit::hour ? last.tm_hour : last.tm_mday,
                              unit == Unit::hour ? before.tm_hour : before.tm_mday)
                        << name << " " << now;
                }
            }
        }
    }
}

using ClockTest = ScriptTest;

TEST_F(ClockTest, Formats) {
    ASSERT_TRUE(run("local time = require('minnow.time')\n"
                    "assert(time.format('%Y-%m-%d') == os.date('%Y-%m-%d'))\n"
                    "assert(time.format('') == '')\n"
                    "assert(time.format('%%') == '%')\n"
                    "assert(time.format('%H', 'UTC') == os.date('!%H'))\n"
                    "assert(math.abs(time.now() - os.time()) < 2)\n"
                    "assert(time.year >= 2025 and time.month <= 12 and time.weekday >= 1)\n"
                    "assert(time.hour == tonumber(os.date('%H')))\n"))
        << all_problems();
    EXPECT_EQ(message("require('minnow.time').format('%H:%N')"),
              "the format has an unknown part '%N'. Write '%%' for a percent sign, and see `minnow "
              "doc time.format` for all parts");
    EXPECT_EQ(message("require('minnow.time').format('%H', 'Europe/Berln')"),
              "There is no time zone 'Europe/Berln'. Did you mean 'Europe/Berlin'?");
    EXPECT_EQ(message("require('minnow.time').hour = 5"), "time.hour can only be read");
}

TEST_F(ClockTest, WakesOnlyAsOftenAsNeeded) {
    ASSERT_TRUE(run("local minnow = require('minnow')\n"
                    "local time = require('minnow.time')\n"
                    "local shown = minnow.state { seconds = false }\n"
                    "minnow.watch(function()\n"
                    "  print(time.format(shown.seconds and '%S' or '%H:%M'))\n"
                    "end)\n"
                    "minnow.command('seconds', function() shown.seconds = not shown.seconds end)"))
        << all_problems();
    const auto lines = [&] { return std::ranges::count(printed, '\n'); };
    // Nothing happens for two seconds, except when a new minute begins.
    const auto wakeups = [&](std::chrono::milliseconds duration) {
        int count = 0;
        const auto end = Loop::Clock::now() + duration;
        while (Loop::Clock::now() < end) {
            loop->turn(end - Loop::Clock::now());
            ++count;
        }
        return count;
    };
    EXPECT_LE(wakeups(std::chrono::seconds(2)), 3);
    EXPECT_LE(lines(), 2);
    ASSERT_TRUE(engine->run_command("seconds", {}));
    wait_for([&] { return lines() >= 5; });
    ASSERT_TRUE(engine->run_command("seconds", {}));
    loop->turn(std::chrono::milliseconds(0));
    // One last second may come.
    EXPECT_LE(wakeups(std::chrono::seconds(3)), 5);
}

TEST_F(ClockTest, OsDateIsRightAtAFullSecond) {
    using std::chrono::system_clock;
    const auto next = std::chrono::ceil<std::chrono::seconds>(system_clock::now());
    std::this_thread::sleep_until(next - std::chrono::milliseconds(20));
    ASSERT_TRUE(run("local time = require('minnow.time')\n"
                    "local next = math.floor(time.now() + 0.5)\n"
                    "repeat until time.now() >= next\n"
                    "print(os.time() >= next, os.time(nil) >= next, "
                    "os.date('%S') == os.date('%S', next), #os.date() > 0)"));
    EXPECT_EQ(printed, "true\ttrue\ttrue\ttrue\n");
}

TEST_F(ClockTest, OsDateSaysThatItDoesNotUpdate) {
    ASSERT_TRUE(run("print(#os.date('%H:%M'), os.time() > 0)"));
    EXPECT_EQ(printed, "5\ttrue\n");
    const std::string in_watch = "require('minnow').watch(function() return ";
    EXPECT_EQ(message(in_watch + "os.date('%H:%M') end)"),
              "os.date does not update what is shown. Use time.format from "
              "require(\"minnow.time\")");
    EXPECT_EQ(message(in_watch + "os.time() end)"),
              "os.time does not update what is shown. Use the fields of require(\"minnow.time\")");
    problems.clear();
    EXPECT_TRUE(
        run(in_watch + "os.date('%H', 0), os.time { year = 2026, month = 1, day = 1 } end)"));
    EXPECT_EQ(all_problems(), "");
}

} // namespace
} // namespace minnow::script
