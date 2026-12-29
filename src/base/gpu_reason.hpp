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

// Begins the name of a live picture of a window in a config. The rest is its
// identifier in ext_foreign_toplevel_list_v1.
inline constexpr std::string_view live_prefix = "window:";

// What a config says about the GPU with ui.defaults. Minnow's own values are in
// src/ui/defaults.toml.
struct Settings {
    bool enabled;               // false: draw everything on the CPU
    float unload_after;         // seconds after the last use
    float unload_after_at_most; // if it is needed again and again soon after that
    float rest_after;           // seconds without a change, until a window lets go of it
    float resets;               // of the GPU, until Minnow does not use it any more
    float texture_memory;       // the most for letters and pictures, in MiB
    float shader_size;          // the most words and signs, once macros are expanded
    bool operator==(const Settings &) const = default;
};

struct Reason {
    Feature feature;
    std::string place{}; // in the config, such as "bar.lua:12", if known
    bool operator==(const Reason &) const = default;
};
// "a shader (bar.lua:12) and blur inside a window (menu.lua:3)". Empty for none.
std::string explain(std::span<const Reason> reasons);

} // namespace minnow::gpu
