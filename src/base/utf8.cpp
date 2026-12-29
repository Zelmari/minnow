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

char32_t code_point(std::string_view character) noexcept {
    const auto byte = [&](std::size_t index) {
        return static_cast<char32_t>(static_cast<unsigned char>(character[index]));
    };
    if (character.size() == 1) {
        return byte(0);
    }
    char32_t value = byte(0) & (0x7fU >> character.size());
    for (std::size_t i = 1; i < character.size(); ++i) {
        value = (value << 6U) | (byte(i) & 0x3fU);
    }
    return value;
}

// Unicode's format characters (category Cf, Unicode 16): invisible, or they change
// the direction of what follows, like U+200F and U+202E.
bool is_format(std::string_view character) noexcept {
    struct Range {
        char32_t first, last;
    };
    static constexpr Range ranges[] = {
        {0xad, 0xad},       {0x600, 0x605},     {0x61c, 0x61c},     {0x6dd, 0x6dd},
        {0x70f, 0x70f},     {0x890, 0x891},     {0x8e2, 0x8e2},     {0x180e, 0x180e},
        {0x200b, 0x200f},   {0x202a, 0x202e},   {0x2060, 0x2064},   {0x2066, 0x206f},
        {0xfeff, 0xfeff},   {0xfff9, 0xfffb},   {0x110bd, 0x110bd}, {0x110cd, 0x110cd},
        {0x13430, 0x1343f}, {0x1bca0, 0x1bca3}, {0x1d173, 0x1d17a}, {0xe0001, 0xe0001},
        {0xe0020, 0xe007f},
    };
    if (static_cast<unsigned char>(character[0]) < 0xc2) {
        return false;
    }
    const auto value = code_point(character);
    for (const auto &range : ranges) {
        if (value <= range.last) {
            return value >= range.first;
        }
    }
    return false;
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
        } else if (kind == Kind::honest_line && is_format(character)) {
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
