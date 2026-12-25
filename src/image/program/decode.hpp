#pragma once

#include "base/error.hpp"
#include "image/fit.hpp"
#include "image/pixels.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

// Turns files into pixels. Runs only inside the sandbox of minnow-image.
namespace minnow::image {

enum class Format : std::uint8_t { unknown, png, jpeg, webp, svg };

// Goes by the content. File names lie, and downloads may have none.
Format detect(std::span<const std::byte> start);
// How much of the start of a file detect() wants to see.
inline constexpr std::size_t detect_bytes = 4096;

struct Decoded {
    Pixels pixels;
    int natural_width = 0, natural_height = 0;
    // Whether the color makes a difference, or would if there was one.
    bool follows_color = false;
};

// The color is 0xrrggbb and applies to drawings that follow a color scheme.
Result<Decoded> decode(std::span<const std::byte> file, const Target &target,
                       std::optional<std::uint32_t> color);

// Loads librsvg, which takes longer than drawing an icon. Do it once, before
// starting processes that need it. decode() fails for SVG files if this failed.
Result<void> load_svg();

Result<Decoded> decode_svg(std::span<const std::byte> file, const Target &target,
                           std::optional<std::uint32_t> color);
Result<Decoded> decode_png(std::span<const std::byte> file, const Target &target);
Result<Decoded> decode_jpeg(std::span<const std::byte> file, const Target &target);
Result<Decoded> decode_webp(std::span<const std::byte> file, const Target &target);

} // namespace minnow::image
