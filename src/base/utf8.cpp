#include "base/utf8.hpp"

#include <cstdint>

namespace minnow {

namespace {

struct Character {
    std::size_t size;
    bool valid;
};

// The character at the start of the text. What cannot be part of a valid one
// is a broken character by itself.
Character first_character(std::string_view text) noexcept {
    const auto byte = [&](std::size_t index) { return static_cast<unsigned char>(text[index]); };
    const auto lead = byte(0);
    if (lead < 0x80) {
        return {1, true};
    }
    const std::size_t size = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : 2;
    if (lead < 0xc2 || lead > 0xf4) {
        return {1, false};
    }
    for (std::size_t i = 1; i < size; ++i) {
        unsigned char low = 0x80;
        unsigned char high = 0xbf;
        if (i == 1) {
            // No overlong forms, surrogates or values above U+10FFFF.
            low = lead == 0xe0 ? 0xa0 : lead == 0xf0 ? 0x90 : low;
            high = lead == 0xed ? 0x9f : lead == 0xf4 ? 0x8f : high;
        }
        if (i >= text.size() || byte(i) < low || byte(i) > high) {
            return {i, false};
        }
    }
    return {size, true};
}

bool is_control(std::string_view character) noexcept {
    const auto lead = static_cast<unsigned char>(character[0]);
    return lead < 0x20 || lead == 0x7f ||
           (lead == 0xc2 && static_cast<unsigned char>(character[1]) < 0xa0);
}

// Embeddings, overrides and isolates: U+202A to U+202E and U+2066 to U+2069.
bool turns_text(std::string_view character) noexcept {
    return (character >= "\u202a" && character <= "\u202e") ||
           (character >= "\u2066" && character <= "\u2069");
}
bool breaks_line(std::string_view character) noexcept {
    return character == "\u2028" || character == "\u2029";
}

enum class Kind : std::uint8_t { line, honest_line, lines };

std::string clean(std::string_view text, std::size_t limit, Kind kind) {
    std::string result;
    result.reserve(text.size() < limit ? text.size() : limit);
    while (!text.empty()) {
        const auto [size, valid] = first_character(text);
        constexpr std::string_view broken = "\ufffd";
        auto character = valid ? text.substr(0, size) : broken;
        if (valid && is_control(character) && !(kind == Kind::lines && character == "\n")) {
            character = " ";
        } else if (kind == Kind::honest_line && turns_text(character)) {
            character = broken;
        } else if (kind == Kind::honest_line && breaks_line(character)) {
            character = " ";
        }
        if (character.size() > limit - result.size()) {
            break;
        }
        result += character;
        text.remove_prefix(size);
    }
    return result;
}

} // namespace

std::string clean_line(std::string_view text, std::size_t limit) {
    return clean(text, limit, Kind::line);
}

std::string clean_honest_line(std::string_view text, std::size_t limit) {
    return clean(text, limit, Kind::honest_line);
}

std::string clean_text(std::string_view text, std::size_t limit) {
    return clean(text, limit, Kind::lines);
}

} // namespace minnow
