#pragma once

#include <string>
#include <vector>

// Types for window options that are more than a number or a word.
namespace minnow::api {

// Clockwise from the top, in logical pixels.
struct Edges {
    double top = 0, right = 0, bottom = 0, left = 0;
    bool operator==(const Edges &) const = default;
};

struct Length {
    double pixels = 0;
    bool fill = false; // as large as the monitor allows
    bool operator==(const Length &) const = default;
};

struct MonitorChoice {
    enum Kind { all, focused, named } kind = all;
    std::vector<std::string> names{};
    bool operator==(const MonitorChoice &) const = default;
};

} // namespace minnow::api
