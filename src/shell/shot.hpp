#pragma once

#include "base/error.hpp"
#include "shell/config.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace minnow::shell {

struct ShotOptions {
    ConfigFile config{};
    image::CacheOptions images{};
    // Draws only the window with this id, also if it is closed. Otherwise all
    // that are open, where they are on the monitor.
    std::string window{};
    wayland::Size monitor{1280, 720};
    double scale = 1;
    // Behind the windows. Without it there are two shades of gray in squares.
    std::optional<paint::Color> background{};
};

struct Shot {
    int width = 0, height = 0;         // in real pixels
    std::vector<std::uint32_t> pixels; // 0xffRRGGBB
    std::vector<script::Problem> problems;
    // Windows that are not in the picture, because they are closed.
    std::vector<std::string> closed;
};

// Draws a config with sample values, without a compositor: "minnow shot".
Result<Shot> take_shot(Loop &loop, const ShotOptions &options);

// The bytes of a PNG file.
std::string to_png(int width, int height, std::span<const std::uint32_t> pixels);

} // namespace minnow::shell
