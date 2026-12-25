#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

// What Unicode says about characters: where a cursor may stop, where words begin and where lines
// may break. Follows UAX #29 and UAX #14 exactly, and accepts any number as a character. All of it
// takes time in proportion to the length of the text and uses no memory of its own.
namespace minnow::text {

struct Decoded {
    char32_t character;
    std::uint32_t length; // in bytes, at least 1
};

// The character at a byte of a UTF-8 text, which must be before its end. Broken bytes give U+FFFD,
// one for each part that could not be the start of a character, as browsers do.
Decoded decode(std::string_view text, std::size_t at) noexcept;

// Flags for the place before a character.
namespace boundary {
inline constexpr std::uint8_t grapheme = 1; // between what a reader sees as two characters
inline constexpr std::uint8_t word = 2;     // also around spaces and punctuation
inline constexpr std::uint8_t line = 4;     // a new line may start here
inline constexpr std::uint8_t must_break = 8;
} // namespace boundary

// These add their flags to bounds, which has one more entry than the text. The last entry is the
// end of the text. A text has a grapheme and word boundary at its start and end. A line may end at
// the end but not at the start, and must_break is only set at the end after a newline.
void find_graphemes(std::span<const char32_t> text, std::span<std::uint8_t> bounds) noexcept;
void find_words(std::span<const char32_t> text, std::span<std::uint8_t> bounds) noexcept;
// Thai, Lao, Khmer and Myanmar need a dictionary to find words, so they only break at spaces.
void find_lines(std::span<const char32_t> text, std::span<std::uint8_t> bounds) noexcept;

// A letter, number or ideograph. The part between two word boundaries is a word if it has one.
bool is_word_character(char32_t character) noexcept;

bool is_emoji(char32_t character) noexcept; // includes digits, which become emoji with U+FE0F
bool has_emoji_presentation(char32_t character) noexcept; // is an emoji without U+FE0F
bool is_pictographic(char32_t character) noexcept;        // includes future emoji
bool is_ignorable(char32_t character) noexcept;           // shows nothing if a font lacks it

} // namespace minnow::text
