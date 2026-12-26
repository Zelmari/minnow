// Generated from Unicode 18.0.0 by "tools/generate-unicode FOLDER". Do not edit.
// Unicode's licence is in tests/data/unicode/LICENSE.
// clang-format off
#pragma once

#include <bit>
#include <cstdint>

// What the rules for direction, line breaks and characters need to know about a character.
// The values are the ones in Unicode's annexes 9, 14 and 29.
namespace minnow::text::data {

enum class BidiClass : std::uint8_t {
    left, right, arabic_letter, european_number, european_separator, european_terminator,
    arabic_number, common_separator, nonspacing_mark, boundary_neutral, paragraph_separator,
    segment_separator, white_space, other_neutral, left_embedding, left_override, right_embedding,
    right_override, pop_format, left_isolate, right_isolate, first_strong_isolate, pop_isolate,
};

enum class LineClass : std::uint8_t {
    al, hl, nu, sp, cm, zwj, bk, cr, lf, nl, wj, zw, gl, cb, b2, ba, bb, hh, hy, cl, cp, ex, in, ns,
    op, qu, is, po, pr, sy, ak, ap, as, vf, vi, eb, em, id, jl, jv, jt, h2, h3, ri, dotted_circle,
    qu_initial, qu_final,
};

enum class GraphemeClass : std::uint8_t {
    other, cr, lf, control, extend, zwj, regional_indicator, prepend, spacing_mark, l, v, t, lv,
    lvt,
};

enum class WordClass : std::uint8_t {
    other, cr, lf, newline, extend, zwj, format, regional_indicator, katakana, hebrew_letter,
    a_letter, single_quote, double_quote, mid_num_let, mid_letter, mid_num, numeric, extend_num_let,
    space,
};

enum class Conjunct : std::uint8_t {
    none, linker, consonant, extend,
};

enum class Bracket : std::uint8_t {
    none, open, close,
};

extern const std::uint8_t first_stage[2176];
extern const std::uint16_t second_stage[3904];
extern const std::uint8_t last_stage[13920];
extern const std::uint32_t records[233];

// Each bracket and the closing bracket that ends its pair, sorted by the bracket.
struct BracketPair {
    std::uint16_t bracket, closing;
};
extern const BracketPair bracket_pairs[130];

class Properties {
  public:
    explicit Properties(char32_t character) noexcept
        : bits_(records[character < 0x110000 ? number(character) : 50]) {}

    BidiClass bidi() const noexcept {
        return std::bit_cast<BidiClass>(static_cast<std::uint8_t>(bits_ & 0x1f));
    }
    LineClass line() const noexcept {
        return std::bit_cast<LineClass>(static_cast<std::uint8_t>(bits_ >> 5 & 0x3f));
    }
    GraphemeClass grapheme() const noexcept {
        return std::bit_cast<GraphemeClass>(static_cast<std::uint8_t>(bits_ >> 11 & 0xf));
    }
    WordClass word() const noexcept {
        return std::bit_cast<WordClass>(static_cast<std::uint8_t>(bits_ >> 15 & 0x1f));
    }
    Conjunct conjunct() const noexcept {
        return std::bit_cast<Conjunct>(static_cast<std::uint8_t>(bits_ >> 20 & 0x3));
    }
    Bracket bracket() const noexcept {
        return std::bit_cast<Bracket>(static_cast<std::uint8_t>(bits_ >> 22 & 0x3));
    }
    bool wide() const noexcept { return bits_ >> 24 & 1; }
    bool emoji() const noexcept { return bits_ >> 25 & 1; }
    bool emoji_presentation() const noexcept { return bits_ >> 26 & 1; }
    bool pictographic() const noexcept { return bits_ >> 27 & 1; }
    bool reserved_pictograph() const noexcept { return bits_ >> 28 & 1; }
    bool ignorable() const noexcept { return bits_ >> 29 & 1; }
    bool word_character() const noexcept { return bits_ >> 30 & 1; }

  private:
    static std::uint32_t number(char32_t character) noexcept {
        const std::uint32_t block = first_stage[character >> 9];
        const std::uint32_t part = second_stage[block << 5 | (character >> 4 & 0x1f)];
        return last_stage[part << 4 | (character & 0xf)];
    }
    std::uint32_t bits_;
};

} // namespace minnow::text::data
