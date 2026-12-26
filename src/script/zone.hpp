#pragma once

#include "base/error.hpp"

#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::script {

// The rules of one time zone, read from the system's files. Unlike the TZ
// variable it does not affect the rest of the program.
class Zone {
  public:
    // name: such as "Europe/Berlin". An error suggests a similar one.
    static Result<Zone> load(std::string_view name);
    // The contents of a file from /usr/share/zoneinfo.
    static Result<Zone> parse(std::string_view bytes);

    // The local date and time. Its tm_zone is valid as long as this zone.
    std::tm at(std::int64_t time) const noexcept;

  private:
    struct Kind {
        std::int32_t offset = 0;
        bool summer = false;
        std::string name;
    };
    struct Change {
        std::int64_t time;
        std::uint8_t kind;
    };
    // The day a change happens each year, as in the TZ variable.
    struct Day {
        char form =
            'M'; // 'M' month, week and weekday; 'J' 1 to 365 without 29 February; '0' 0 to 365
        int month = 0, week = 0, day = 0;
        std::int32_t time = 7200;
        std::int64_t in(std::int64_t year) const noexcept; // seconds since 1970, as if in UTC
    };
    static bool parse_rule(std::string_view text, Zone &zone);
    const Kind &kind_at(std::int64_t time) const noexcept;

    std::vector<Kind> kinds_;
    std::vector<Change> changes_;
    // What counts after the last change.
    bool has_rule_ = false, has_summer_ = false;
    Kind winter_, summer_;
    Day begin_, end_;
};

} // namespace minnow::script
