#include "script/zone.hpp"

#include "base/fd.hpp"
#include "script/suggest.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace minnow::script {
namespace {

constexpr std::size_t max_file = std::size_t{256} << 10;
constexpr std::int64_t seconds_per_day = 86400;

std::string folder() {
    const char *chosen = std::getenv("TZDIR");
    return chosen && *chosen == '/' ? chosen : "/usr/share/zoneinfo";
}

// "Asia/Tokio" gives "Asia/Tokyo".
std::string similar(std::string_view name) {
    const auto slash = name.rfind('/');
    const auto region = slash == std::string_view::npos ? "" : std::string(name.substr(0, slash));
    const std::string wanted(slash == std::string_view::npos ? name : name.substr(slash + 1));
    Suggestion suggestion(wanted);
    const std::unique_ptr<DIR, int (*)(DIR *)> entries(opendir((folder() + "/" + region).c_str()),
                                                       closedir);
    std::vector<std::string> names;
    while (const auto *entry = entries ? readdir(entries.get()) : nullptr) {
        if (std::isupper(static_cast<unsigned char>(entry->d_name[0])) != 0) {
            names.emplace_back(entry->d_name);
        }
    }
    // The folder is in no particular order.
    std::ranges::sort(names);
    for (const auto &candidate : names) {
        suggestion.consider(candidate);
    }
    if (suggestion.best().empty()) {
        return {};
    }
    return " Did you mean '" + (region.empty() ? "" : region + "/") +
           std::string(suggestion.best()) + "'?";
}

bool is_name(std::string_view name) {
    return !name.empty() && name.size() < 100 && name.front() != '/' &&
           name.find("..") == std::string_view::npos &&
           std::ranges::all_of(
               name,
               [](unsigned char letter) {
                   return std::isalnum(letter) != 0 || letter == '/' || letter == '_' ||
                          letter == '-' || letter == '+' || letter == '.';
               });
}

// Reads the big numbers of a file from front to back. Zeros after its end.
class Reader {
  public:
    explicit Reader(std::string_view bytes) : bytes_(bytes) {}
    std::int64_t number(std::size_t size) {
        const auto part = take(size);
        std::uint64_t value =
            !part.empty() && (static_cast<unsigned char>(part.front()) & 0x80U) != 0
                ? ~std::uint64_t{0}
                : 0;
        for (const char byte : part) {
            value = value << 8U | static_cast<unsigned char>(byte);
        }
        return static_cast<std::int64_t>(value);
    }
    std::string_view take(std::size_t size) {
        if (size > bytes_.size()) {
            failed_ = true;
            size = bytes_.size();
        }
        const auto part = bytes_.substr(0, size);
        bytes_.remove_prefix(size);
        return part;
    }
    std::string_view rest() const noexcept { return bytes_; }
    bool failed() const noexcept { return failed_; }

  private:
    std::string_view bytes_;
    bool failed_ = false;
};

struct Header {
    std::size_t utc_marks, wall_marks, leaps, changes, kinds, letters;
};

bool read_header(Reader &reader, Header &header) {
    if (reader.take(4) != "TZif") {
        return false;
    }
    const auto version = reader.take(1);
    reader.take(15);
    for (auto *count : {&header.utc_marks, &header.wall_marks, &header.leaps, &header.changes,
                        &header.kinds, &header.letters}) {
        *count = static_cast<std::size_t>(reader.number(4));
        if (*count > max_file) {
            return false;
        }
    }
    return !reader.failed() && !version.empty() && version.front() >= '2';
}

std::int64_t days_until_year(std::int64_t year) {
    return std::chrono::sys_days(std::chrono::year(static_cast<int>(year)) / 1 / 1)
        .time_since_epoch()
        .count();
}

bool is_leap(std::int64_t year) {
    return std::chrono::year(static_cast<int>(year)).is_leap();
}

std::int64_t year_of(std::int64_t time) {
    const std::chrono::sys_days day(
        std::chrono::days(time / seconds_per_day - (time % seconds_per_day < 0 ? 1 : 0)));
    return static_cast<int>(std::chrono::year_month_day(day).year());
}

int read_int(std::string_view &text) {
    int value = 0;
    while (!text.empty() && std::isdigit(static_cast<unsigned char>(text.front())) != 0 &&
           value < 10000) {
        value = value * 10 + (text.front() - '0');
        text.remove_prefix(1);
    }
    return value;
}

bool skip(std::string_view &text, char letter) {
    if (text.empty() || text.front() != letter) {
        return false;
    }
    text.remove_prefix(1);
    return true;
}

// "-3:30" in seconds
std::int32_t read_time(std::string_view &text) {
    const bool negative = skip(text, '-');
    if (!negative) {
        skip(text, '+');
    }
    std::int32_t seconds = read_int(text) * 3600;
    if (skip(text, ':')) {
        seconds += read_int(text) * 60;
        if (skip(text, ':')) {
            seconds += read_int(text);
        }
    }
    return negative ? -seconds : seconds;
}

std::string read_name(std::string_view &text) {
    std::string name;
    const bool quoted = skip(text, '<');
    while (!text.empty() &&
           (quoted ? text.front() != '>'
                   : std::isalpha(static_cast<unsigned char>(text.front())) != 0)) {
        name += text.front();
        text.remove_prefix(1);
    }
    if (quoted) {
        skip(text, '>');
    }
    return name;
}

} // namespace

std::int64_t Zone::Day::in(std::int64_t year) const noexcept {
    const auto start = days_until_year(year);
    std::int64_t result = 0;
    if (form == 'M') {
        const auto weekday = std::chrono::weekday(static_cast<unsigned>(day));
        const auto in_month = std::chrono::year(static_cast<int>(year)) /
                              std::chrono::month(static_cast<unsigned>(month));
        const auto found =
            week == 5 ? std::chrono::sys_days(in_month / weekday[std::chrono::last])
                      : std::chrono::sys_days(in_month / weekday[static_cast<unsigned>(week)]);
        result = found.time_since_epoch().count();
    } else if (form == 'J') {
        result = start + day - 1 + (is_leap(year) && day >= 60 ? 1 : 0);
    } else {
        result = start + day;
    }
    return result * seconds_per_day + time;
}

bool Zone::parse_rule(std::string_view text, Zone &zone) {
    const auto read_day = [&text](Day &day) {
        if (!skip(text, ',')) {
            return false;
        }
        if (skip(text, 'M')) {
            day.month = read_int(text);
            skip(text, '.');
            day.week = read_int(text);
            skip(text, '.');
            day.day = read_int(text);
            if (day.month < 1 || day.month > 12 || day.week < 1 || day.week > 5 || day.day > 6) {
                return false;
            }
        } else {
            day.form = skip(text, 'J') ? 'J' : '0';
            day.day = read_int(text);
            if (day.day > 366) {
                return false;
            }
        }
        if (skip(text, '/')) {
            day.time = read_time(text);
        }
        return true;
    };
    zone.winter_.name = read_name(text);
    zone.winter_.offset = -read_time(text);
    if (zone.winter_.name.empty()) {
        return false;
    }
    if (!text.empty()) {
        zone.summer_.summer = true;
        zone.summer_.name = read_name(text);
        zone.summer_.offset = zone.winter_.offset + 3600;
        if (!text.empty() && text.front() != ',') {
            zone.summer_.offset = -read_time(text);
        }
        if (!read_day(zone.begin_) || !read_day(zone.end_)) {
            return false;
        }
        zone.has_summer_ = true;
    }
    return text.empty();
}

Result<Zone> Zone::parse(std::string_view bytes) {
    const auto broken = [] { return failure("The file of this time zone is broken"); };
    Reader reader(bytes);
    Header header{};
    // The first part repeats everything with small numbers, for old programs.
    if (!read_header(reader, header)) {
        return broken();
    }
    reader.take(header.changes * 5 + header.kinds * 6 + header.letters + header.leaps * 8 +
                header.wall_marks + header.utc_marks);
    if (!read_header(reader, header) || header.kinds == 0 || header.kinds > 255) {
        return broken();
    }
    Zone zone;
    zone.changes_.reserve(std::min(header.changes, bytes.size() / 9));
    for (std::size_t i = 0; i < header.changes && !reader.failed(); ++i) {
        zone.changes_.push_back({reader.number(8), 0});
    }
    for (auto &change : zone.changes_) {
        change.kind = static_cast<std::uint8_t>(reader.number(1));
        if (change.kind >= header.kinds) {
            return broken();
        }
    }
    std::vector<std::size_t> names;
    for (std::size_t i = 0; i < header.kinds; ++i) {
        const auto offset = reader.number(4);
        const bool summer = reader.number(1) != 0;
        names.push_back(static_cast<std::uint8_t>(reader.number(1)));
        if (std::abs(offset) > 2 * seconds_per_day) {
            return broken();
        }
        zone.kinds_.push_back({static_cast<std::int32_t>(offset), summer, {}});
    }
    const auto letters = reader.take(header.letters);
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (names[i] < letters.size()) {
            const auto name = letters.substr(names[i]);
            zone.kinds_[i].name = name.substr(0, name.find('\0'));
        }
    }
    reader.take(header.leaps * 12 + header.wall_marks + header.utc_marks);
    if (reader.failed() ||
        !std::ranges::is_sorted(zone.changes_, {}, [](const Change &c) { return c.time; })) {
        return broken();
    }
    auto rule = reader.rest();
    if (skip(rule, '\n')) {
        rule = rule.substr(0, rule.find('\n'));
        if (!rule.empty()) {
            if (!parse_rule(rule, zone)) {
                return broken();
            }
            zone.has_rule_ = true;
        }
    }
    return zone;
}

Result<Zone> Zone::load(std::string_view name) {
    const auto unknown = [&] {
        return failure("There is no time zone '" + std::string(name.substr(0, 100)) + "'." +
                       (is_name(name) ? similar(name) : ""));
    };
    if (!is_name(name)) {
        return unknown();
    }
    const Fd file(
        open((folder() + "/" + std::string(name)).c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    struct stat info{};
    if (!file || fstat(file.get(), &info) != 0 || !S_ISREG(info.st_mode) ||
        static_cast<std::size_t>(info.st_size) > max_file) {
        return unknown();
    }
    std::string bytes(static_cast<std::size_t>(info.st_size), '\0');
    const auto size = read(file.get(), bytes.data(), bytes.size());
    if (size != info.st_size || !bytes.starts_with("TZif")) {
        return unknown();
    }
    return parse(bytes);
}

const Zone::Kind &Zone::kind_at(std::int64_t time) const noexcept {
    if (has_rule_ && (changes_.empty() || time >= changes_.back().time)) {
        if (!has_summer_) {
            return winter_;
        }
        const auto year = year_of(time + winter_.offset);
        const auto begin = begin_.in(year) - winter_.offset;
        const auto end = end_.in(year) - summer_.offset;
        const bool summer = begin < end ? time >= begin && time < end : time >= begin || time < end;
        return summer ? summer_ : winter_;
    }
    const auto next = std::ranges::upper_bound(changes_, time, {}, &Change::time);
    if (next == changes_.begin()) {
        const auto first = std::ranges::find(kinds_, false, &Kind::summer);
        return first == kinds_.end() ? kinds_.front() : *first;
    }
    return kinds_[(next - 1)->kind];
}

std::tm Zone::at(std::int64_t time) const noexcept {
    // Far enough for any clock, and safe for the calculations.
    time = std::clamp(time, std::int64_t{-62'000'000'000}, std::int64_t{250'000'000'000});
    const auto &kind = kind_at(time);
    const auto local = static_cast<std::time_t>(time + kind.offset);
    std::tm result{};
    gmtime_r(&local, &result);
    result.tm_isdst = kind.summer ? 1 : 0;
    result.tm_gmtoff = kind.offset;
    result.tm_zone = kind.name.c_str();
    return result;
}

} // namespace minnow::script
