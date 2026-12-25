#include "script/time.hpp"

#include "script/zone.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <clocale>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace minnow::script {
namespace {

constexpr std::size_t max_format = 1000;
constexpr std::size_t max_result = 4000;

// The names of days and months in the user's language. Loaded when a format
// first needs one.
locale_t language() {
    static const locale_t loaded = [] {
        const auto user = newlocale(LC_TIME_MASK | LC_CTYPE_MASK, "", locale_t{});
        return user ? user : newlocale(LC_ALL_MASK, "C", locale_t{});
    }();
    return loaded;
}

} // namespace

Result<Unit> finest_unit(std::string_view format) {
    if (format.size() > max_format) {
        return failure("this format is too long");
    }
    auto unit = Unit::day;
    for (std::size_t i = 0; i < format.size(); ++i) {
        if (format[i] != '%') {
            continue;
        }
        ++i;
        while (i < format.size() && std::string_view("-_^#0").contains(format[i])) {
            ++i;
        }
        const char letter = i < format.size() ? format[i] : '\0';
        if (letter != '\0' && std::string_view("ScTXrs").contains(letter)) {
            unit = std::min(unit, Unit::second);
        } else if (letter != '\0' && std::string_view("MRzZ").contains(letter)) {
            unit = std::min(unit, Unit::minute);
        } else if (letter != '\0' && std::string_view("HIklpP").contains(letter)) {
            unit = std::min(unit, Unit::hour);
        } else if (letter == '\0' ||
                   !std::string_view("aAbBCdDeFgGhjmuUVwWxyYnt%").contains(letter)) {
            return failure("the format has an unknown part '%" +
                           (letter == '\0' ? "" : std::string(1, letter)) +
                           "'. Write '%%' for a percent sign, and see `minnow doc time.format` "
                           "for all parts");
        }
    }
    return unit;
}

std::int64_t next_start(std::int64_t now, const std::tm &local, Unit unit) {
    const std::int64_t to_minute = 60 - std::min(local.tm_sec, 59);
    const std::int64_t to_hour = to_minute + 60 * (59 - local.tm_min);
    switch (unit) {
    case Unit::second:
        return now + 1;
    case Unit::minute:
        return now + to_minute;
    case Unit::hour:
        return now + to_hour;
    case Unit::day:
        break;
    }
    // When the clocks change in between, this comes an hour early, and then
    // again at the right time.
    std::tm midnight = local;
    ++midnight.tm_mday;
    midnight.tm_hour = midnight.tm_min = midnight.tm_sec = 0;
    midnight.tm_isdst = -1;
    const auto time = static_cast<std::int64_t>(mktime(&midnight));
    return time > now ? time : now + to_hour;
}

namespace {

class SharedClock final : public api::Time {
  public:
    explicit SharedClock(Loop &loop) : loop_(loop) {}

    std::int64_t year() override { return field(Unit::day).tm_year + 1900; }
    std::int64_t month() override { return field(Unit::day).tm_mon + 1; }
    std::int64_t day() override { return field(Unit::day).tm_mday; }
    std::int64_t weekday() override {
        const auto day = field(Unit::day).tm_wday;
        return day == 0 ? 7 : day;
    }
    std::int64_t hour() override { return field(Unit::hour).tm_hour; }
    std::int64_t minute() override { return field(Unit::minute).tm_min; }
    std::int64_t second() override { return std::min(field(Unit::second).tm_sec, 59); }

    double now() override {
        return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

    Result<std::string> format(std::string_view format,
                               std::optional<std::string_view> zone) override {
        auto unit = finest_unit(format);
        if (!unit) {
            return std::unexpected(unit.error());
        }
        const auto time = current();
        std::tm parts{};
        if (zone) {
            const auto rules = find_zone(*zone);
            if (!rules) {
                return std::unexpected(rules.error());
            }
            parts = (*rules)->at(time);
            // Another zone may be half an hour apart, and its day begins at
            // another time.
            unit = std::min(*unit, Unit::minute);
        } else {
            parts = local(time);
        }
        read(field_of(*unit));
        arm(*unit);
        // A space, because an empty result looks like an error to strftime.
        const auto pattern = std::string(format) + " ";
        std::array<char, max_result> result;
        const auto size =
            strftime_l(result.data(), result.size(), pattern.c_str(), &parts, language());
        if (size == 0) {
            return failure("this format is too long");
        }
        return std::string(result.data(), size - 1);
    }

  protected:
    void start() override {
        auto timer = WallTimer::create(loop_, [this](bool) { tick(); });
        if (timer) {
            timer_ = std::move(*timer);
        }
        shown_ = local(current());
        armed_.reset();
    }
    void stop() noexcept override {
        timer_.reset();
        zones_.clear();
        armed_.reset();
    }

  private:
    static std::int64_t current() {
        return std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now())
            .time_since_epoch()
            .count();
    }
    static std::tm local(std::int64_t time) {
        // Notices when the zone of the computer changes.
        tzset();
        std::tm result{};
        const auto seconds = static_cast<std::time_t>(time);
        localtime_r(&seconds, &result);
        return result;
    }
    static Field field_of(Unit unit) {
        constexpr std::array fields{second_field, minute_field, hour_field, day_field};
        return fields[static_cast<std::size_t>(unit)];
    }

    // The generated code has called read() for the field.
    std::tm field(Unit unit) {
        arm(unit);
        return local(current());
    }

    // Makes sure that the timer comes at least as often as somebody needs.
    void arm(Unit unit) {
        if (!timer_ || (armed_ && *armed_ <= unit)) {
            return;
        }
        const auto now = current();
        const auto next = next_start(now, local(now), unit);
        if (timer_->start(WallTimer::Time(std::chrono::seconds(next)))) {
            armed_ = unit;
        }
    }

    void tick() {
        const auto before = std::exchange(shown_, local(current()));
        const bool new_day = before.tm_mday != shown_.tm_mday || before.tm_mon != shown_.tm_mon ||
                             before.tm_year != shown_.tm_year;
        const bool new_zone = before.tm_gmtoff != shown_.tm_gmtoff;
        const bool new_hour = new_day || new_zone || before.tm_hour != shown_.tm_hour;
        const bool new_minute = new_hour || before.tm_min != shown_.tm_min;
        if (new_day) {
            for (const auto changed_field : {year_field, month_field, day_field, weekday_field}) {
                changed(changed_field);
            }
        }
        if (new_hour) {
            changed(hour_field);
        }
        if (new_minute) {
            changed(minute_field);
        }
        changed(second_field);
        armed_.reset();
        // Readers that run now ask again, but those whose field is the same do not.
        if (used(second_field)) {
            arm(Unit::second);
        } else if (used(minute_field)) {
            arm(Unit::minute);
        } else if (used(hour_field)) {
            arm(Unit::hour);
        } else if (used()) {
            arm(Unit::day);
        }
    }

    Result<const Zone *> find_zone(std::string_view name) {
        const auto known = std::ranges::find(zones_, name, &Named::name);
        if (known != zones_.end()) {
            return known->zone.get();
        }
        auto zone = Zone::load(name);
        if (!zone) {
            return std::unexpected(zone.error());
        }
        if (zones_.size() == max_zones) {
            zones_.erase(zones_.begin());
        }
        zones_.push_back({std::string(name), std::make_unique<Zone>(std::move(*zone))});
        return zones_.back().zone.get();
    }

    struct Named {
        std::string name;
        std::unique_ptr<Zone> zone;
    };
    static constexpr std::size_t max_zones = 32;

    Loop &loop_;
    std::unique_ptr<WallTimer> timer_;
    std::optional<Unit> armed_;
    std::tm shown_{};
    std::vector<Named> zones_;
};

} // namespace
} // namespace minnow::script

std::unique_ptr<minnow::api::Time> minnow::api::Time::create(Loop &loop) {
    return std::make_unique<script::SharedClock>(loop);
}
