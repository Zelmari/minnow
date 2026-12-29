#pragma once

#include <span>
#include <string>
#include <vector>

// Types that are more than a number or a word.
namespace minnow::api {

// What someone typed into a password entry. The config only passes it on and cannot
// read it. The bytes are only there until the function that gets them returns, so
// use them at once or put them into a Secret.
struct Password {
    std::span<const char> bytes{};
    // It was an ordinary string, so the config knows it.
    bool known = false;
};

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
