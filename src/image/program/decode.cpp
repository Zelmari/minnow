#include "image/program/decode.hpp"

#include <algorithm>
#include <string_view>

namespace minnow::image {

Format detect(std::span<const std::byte> start) {
    const std::string_view text(reinterpret_cast<const char *>(start.data()),
                                std::min(start.size(), detect_bytes));
    if (text.starts_with("\x89PNG\r\n\x1a\n")) {
        return Format::png;
    }
    if (text.starts_with("\xff\xd8\xff")) {
        return Format::jpeg;
    }
    if (text.starts_with("RIFF") &&
        text.substr(std::min<std::size_t>(text.size(), 8), 4) == "WEBP") {
        return Format::webp;
    }
    // Compressed files are nothing else among the known formats, and a comment
    // before the first element may be long.
    if (text.starts_with("\x1f\x8b") || text.contains("<svg") || text.contains(":svg") ||
        text.starts_with("<?xml") || text.starts_with("<!--")) {
        return Format::svg;
    }
    return Format::unknown;
}

Result<Decoded> decode(std::span<const std::byte> file, const Target &target,
                       std::optional<std::uint32_t> color) {
    switch (detect(file)) {
    case Format::png:
        return decode_png(file, target);
    case Format::jpeg:
        return decode_jpeg(file, target);
    case Format::webp:
        return decode_webp(file, target);
    case Format::svg:
        return decode_svg(file, target, color);
    case Format::unknown:
        break;
    }
    return failure("Minnow can only read PNG, JPEG, WebP and SVG files");
}

} // namespace minnow::image
