#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

// Why a config needs the GPU. Elements know it, the part that loads the driver
// says it, and nobody needs the driver to talk about it.
namespace minnow::gpu {

// Everything that needs the GPU. The rest is drawn on the CPU.
enum class Feature : std::uint8_t {
    shader,
    blur,        // inside of a window; behind it, the compositor does that
    live_window, // showing another window while it changes
};
// "a shader", "blur inside a window" ...
std::string_view describe(Feature feature) noexcept;

struct Reason {
    Feature feature;
    std::string place{}; // in the config, such as "bar.lua:12", if known
    bool operator==(const Reason &) const = default;
};
// "a shader (bar.lua:12) and blur inside a window (menu.lua:3)". Empty for none.
std::string explain(std::span<const Reason> reasons);

} // namespace minnow::gpu
