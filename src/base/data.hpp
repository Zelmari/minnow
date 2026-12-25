#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace minnow {

// Any plain value a config can write down, for settings and other people's
// data: nothing, true, 5, 0.5, "text", a list, or a table with names.
struct Data {
    using List = std::vector<Data>;
    using Table = std::vector<std::pair<std::string, Data>>;
    std::variant<std::monostate, bool, std::int64_t, double, std::string, List, Table> value;

    bool operator==(const Data &) const = default;
};

} // namespace minnow
