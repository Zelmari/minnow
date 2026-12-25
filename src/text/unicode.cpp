#include "text/unicode.hpp"

#include "text/unicode_data.hpp"

#include <utility>

namespace minnow::text {
namespace {

using data::Properties;

// A few values of an enum, to test for all of them at once.
template <typename T> class Set {
  public:
    template <typename... Values>
    constexpr explicit(false) Set(Values... values) noexcept
        : bits_(((std::uint64_t{1} << static_cast<unsigned>(values)) | ...)) {}
    constexpr bool has(T value) const noexcept { return bits_ >> static_cast<unsigned>(value) & 1; }

  private:
    std::uint64_t bits_;
};

} // namespace

Decoded decode(std::string_view text, std::size_t at) noexcept {
    const auto byte = [&](std::size_t index) { return static_cast<unsigned char>(text[index]); };
    const std::uint32_t first = byte(at);
    if (first < 0x80)
        return {first, 1};
    constexpr char32_t broken = 0xfffd;
    if (first < 0xc2 || first > 0xf4)
        return {broken, 1};

    const std::uint32_t length = first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
    // The second byte has a smaller range after these, or the character would be too long,
    // a surrogate, or above U+10FFFF.
    std::uint32_t lowest = 0x80, highest = 0xbf;
    if (first == 0xe0)
        lowest = 0xa0;
    else if (first == 0xed)
        highest = 0x9f;
    else if (first == 0xf0)
        lowest = 0x90;
    else if (first == 0xf4)
        highest = 0x8f;

    char32_t character = first & (0x7fU >> length);
    for (std::uint32_t i = 1; i < length; ++i) {
        if (at + i >= text.size() || byte(at + i) < lowest || byte(at + i) > highest)
            return {broken, i};
        character = character << 6 | (byte(at + i) & 0x3fU);
        lowest = 0x80;
        highest = 0xbf;
    }
    return {character, length};
}

void find_graphemes(std::span<const char32_t> text, std::span<std::uint8_t> bounds) noexcept {
    using enum data::GraphemeClass;
    using Classes = Set<data::GraphemeClass>;
    constexpr Classes breaks_always{control, cr, lf}, extends{extend, zwj, spacing_mark};
    if (text.empty())
        return;

    data::GraphemeClass last = control;
    bool odd_indicators = false; // regional indicators, which form flags in pairs
    enum { nothing, pictograph, joined } emoji = nothing;
    bool linked = false; // after a virama, which joins the next consonant
    for (std::size_t i = 0; i < text.size(); ++i) {
        const Properties properties(text[i]);
        const data::GraphemeClass now = properties.grapheme();
        bool joins;
        if (breaks_always.has(last) || breaks_always.has(now))
            joins = last == cr && now == lf;
        else
            joins = extends.has(now) || last == prepend ||
                    (last == l && Classes{l, v, lv, lvt}.has(now)) ||
                    (Classes{lv, v}.has(last) && Classes{v, t}.has(now)) ||
                    (Classes{lvt, t}.has(last) && now == t) ||
                    (linked && properties.conjunct() == data::Conjunct::consonant) ||
                    (emoji == joined && properties.pictographic()) ||
                    (odd_indicators && now == regional_indicator);
        if (!joins)
            bounds[i] |= boundary::grapheme;

        odd_indicators = now == regional_indicator && !odd_indicators;
        if (properties.pictographic())
            emoji = pictograph;
        else if (emoji == pictograph && now == zwj)
            emoji = joined;
        else if (emoji != pictograph || now != extend)
            emoji = nothing;
        linked = properties.conjunct() == data::Conjunct::linker ||
                 (linked && properties.conjunct() == data::Conjunct::extend);
        last = now;
    }
    bounds[text.size()] |= boundary::grapheme;
}

void find_words(std::span<const char32_t> text, std::span<std::uint8_t> bounds) noexcept {
    using enum data::WordClass;
    using Classes = Set<data::WordClass>;
    constexpr Classes newlines{newline, cr, lf}, ignored{extend, format, zwj},
        letters{a_letter, hebrew_letter}, in_word{mid_letter, mid_num_let, single_quote},
        in_number{mid_num, mid_num_let, single_quote};
    if (text.empty())
        return;

    // The class after a character, without the marks that belong to it.
    const auto next = [&](std::size_t i) {
        while (++i < text.size()) {
            const data::WordClass found = Properties(text[i]).word();
            if (!ignored.has(found))
                return found;
        }
        return other;
    };

    // Without ignored characters. `before` is the one before `last`.
    data::WordClass last = newline, before = newline;
    data::WordClass previous = newline; // with ignored characters
    bool odd_indicators = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const Properties properties(text[i]);
        const data::WordClass now = properties.word();
        const data::WordClass behind = std::exchange(previous, now);
        if (newlines.has(behind) || newlines.has(now)) {
            if (i == 0 || behind != cr || now != lf)
                bounds[i] |= boundary::word;
        } else if (ignored.has(now)) {
            continue;
        } else {
            const bool joins =
                (behind == zwj && properties.pictographic()) || (behind == space && now == space) ||
                (letters.has(last) && (letters.has(now) || now == numeric)) ||
                (letters.has(last) && in_word.has(now) && letters.has(next(i))) ||
                (letters.has(before) && in_word.has(last) && letters.has(now)) ||
                (last == hebrew_letter &&
                 (now == single_quote || (now == double_quote && next(i) == hebrew_letter))) ||
                (before == hebrew_letter && last == double_quote && now == hebrew_letter) ||
                (last == numeric && (now == numeric || letters.has(now))) ||
                (before == numeric && in_number.has(last) && now == numeric) ||
                (last == numeric && in_number.has(now) && next(i) == numeric) ||
                (last == katakana && now == katakana) ||
                (now == extend_num_let &&
                 Classes{a_letter, hebrew_letter, numeric, katakana, extend_num_let}.has(last)) ||
                (last == extend_num_let &&
                 Classes{a_letter, hebrew_letter, numeric, katakana}.has(now)) ||
                (odd_indicators && now == regional_indicator);
            if (!joins)
                bounds[i] |= boundary::word;
        }
        odd_indicators = now == regional_indicator && !odd_indicators;
        before = last;
        last = now;
    }
    bounds[text.size()] |= boundary::word;
}

namespace {

using data::LineClass;
using LineClasses = Set<LineClass>;

namespace line {
using enum LineClass;
constexpr auto edge = static_cast<LineClass>(63); // before the start and after the end of the text
constexpr LineClasses newlines{bk, cr, lf, nl}, marks{cm, zwj},
    no_base{edge, bk, cr, lf, nl, sp, zw}, letters{al, hl, dotted_circle},
    quotes{qu, qu_initial, qu_final}, syllables{ak, as, dotted_circle}, hangul{jl, jv, jt, h2, h3},
    ideographs{id, eb, em}, hyphens{hy, hh}, signs{po, pr},
    opens_quote{edge, bk, cr, lf, nl, op, qu, qu_initial, qu_final, gl, sp, zw},
    ends_quote{edge, sp, gl, wj, cl, qu, qu_initial, qu_final, cp, ex, is, sy, bk, cr, lf, nl, zw},
    starts_word{edge, bk, cr, lf, nl, sp, zw, cb, gl};
} // namespace line

// A character together with the marks after it (rules LB9 and LB10).
struct LineUnit {
    LineClass kind = line::edge;
    bool wide = false;
    bool reserved_pictograph = false;
};

class LineBreaker {
  public:
    explicit LineBreaker(std::span<const char32_t> text) noexcept : text_(text) {}

    // The flags for the place before character i. Must be called for each one in order.
    std::uint8_t flags(std::size_t i) noexcept {
        const Properties properties(text_[i]);
        const bool after_joiner = std::exchange(after_joiner_, properties.line() == line::zwj);
        LineUnit now{properties.line(), properties.wide(), properties.reserved_pictograph()};
        if (line::marks.has(now.kind)) {
            if (!spaces_ && !line::no_base.has(last_.kind))
                return 0;
            now = {line::al};
        }
        const std::uint8_t result = i > 0 && breaks(now, i, after_joiner) ? flags_at_end() : 0;
        push(now);
        return result;
    }

    std::uint8_t flags_at_end() const noexcept {
        const bool newline = !spaces_ && line::newlines.has(last_.kind);
        return newline ? boundary::line | boundary::must_break : boundary::line;
    }

  private:
    struct Next {
        LineUnit unit;
        std::size_t index;
    };

    // The unit after the one that starts at i.
    Next next(std::size_t i) const noexcept {
        while (++i < text_.size()) {
            const Properties properties(text_[i]);
            if (!line::marks.has(properties.line()))
                return {{properties.line(), properties.wide()}, i};
        }
        return {{}, i};
    }

    void push(const LineUnit &now) noexcept {
        if (now.kind == line::sp) {
            spaces_ = true;
            number_ = Number::none;
            return;
        }
        if (now.kind == line::nu)
            number_ = Number::digits;
        else if (number_ == Number::digits && LineClasses{line::cl, line::cp}.has(now.kind))
            number_ = Number::closed;
        else if (number_ != Number::digits || !LineClasses{line::sy, line::is}.has(now.kind))
            number_ = Number::none;
        odd_indicators_ = now.kind == line::ri && (spaces_ || !odd_indicators_);
        before_ = spaces_ ? LineUnit{line::sp} : last_;
        last_ = now;
        spaces_ = false;
    }

    bool breaks(const LineUnit &now, std::size_t i, bool after_joiner) const noexcept;
    bool quote_joins(const LineUnit &now, std::size_t i) const noexcept;
    bool number_joins(const LineUnit &now, std::size_t i) const noexcept;

    std::span<const char32_t> text_;
    LineUnit last_, before_; // the last unit that is not a space, and what was right before it
    bool spaces_ = false;    // after last_
    bool after_joiner_ = false;
    bool odd_indicators_ = false;
    enum class Number : std::uint8_t { none, digits, closed } number_ = Number::none;
};

// Rules LB19 and LB19a.
bool LineBreaker::quote_joins(const LineUnit &now, std::size_t i) const noexcept {
    if (line::quotes.has(last_.kind) &&
        (last_.kind != line::qu_final || !now.wide || !before_.wide))
        return true;
    return line::quotes.has(now.kind) &&
           (now.kind != line::qu_initial || !last_.wide || !next(i).unit.wide);
}

// Rule LB25.
bool LineBreaker::number_joins(const LineUnit &now, std::size_t i) const noexcept {
    using namespace line;
    if (signs.has(now.kind) && number_ != Number::none)
        return true;
    if (now.kind == nu)
        return number_ == Number::digits || LineClasses{po, pr, hy, is}.has(last_.kind);
    if (now.kind != op || !signs.has(last_.kind))
        return false;
    const auto [after, index] = next(i);
    return after.kind == nu || (after.kind == is && next(index).unit.kind == nu);
}

// The rules of UAX #14 in their order, where the first that applies decides.
bool LineBreaker::breaks(const LineUnit &now, std::size_t i, bool after_joiner) const noexcept {
    using namespace line;
    const LineClass kind = now.kind, last = last_.kind, before = before_.kind;
    // Most text is letters.
    if (!spaces_ && letters.has(last) && letters.has(kind))
        return false;

    // LB4, LB5
    if (!spaces_ && newlines.has(last))
        return last != cr || kind != lf;
    // LB6, LB7
    if (LineClasses{bk, cr, lf, nl, sp, zw}.has(kind))
        return false;
    // LB8
    if (last == zw)
        return true;
    // LB8a, LB11
    if (after_joiner || kind == wj)
        return false;
    // LB11, LB12, LB12a
    if (!spaces_ && (LineClasses{wj, gl}.has(last) || (kind == gl && !hyphens.has(last))))
        return false;
    // LB13, LB14
    if (LineClasses{cl, cp, ex, sy}.has(kind) || last == op)
        return false;
    // LB15a
    if (last == qu_initial && opens_quote.has(before))
        return false;
    // LB15b
    if (kind == qu_final && ends_quote.has(next(i).unit.kind))
        return false;
    // LB15c, LB15d
    if (kind == is)
        return spaces_ && next(i).unit.kind == nu;
    // LB16, LB17
    if ((LineClasses{cl, cp}.has(last) && kind == ns) || (last == b2 && kind == b2))
        return false;
    // LB18
    if (spaces_)
        return true;

    // LB19, LB19a
    if (quote_joins(now, i))
        return false;
    // LB20
    if (kind == cb || last == cb)
        return true;
    // LB20a
    if (starts_word.has(before) && hyphens.has(last) && letters.has(kind))
        return false;
    // LB21
    if (LineClasses{ba, hh, hy, ns}.has(kind) || last == bb)
        return false;
    // LB21a
    if (before == hl && hyphens.has(last) && kind != hl)
        return false;
    // LB21b, LB22
    if ((last == sy && kind == hl) || kind == in)
        return false;
    // LB23
    if ((letters.has(last) && kind == nu) || (last == nu && letters.has(kind)))
        return false;
    // LB23a
    if ((last == pr && ideographs.has(kind)) || (ideographs.has(last) && kind == po))
        return false;
    // LB24
    if ((signs.has(last) && letters.has(kind)) || (letters.has(last) && signs.has(kind)))
        return false;
    // LB25
    if (number_joins(now, i))
        return false;
    // LB26
    if ((last == jl && LineClasses{jl, jv, h2, h3}.has(kind)) ||
        (LineClasses{jv, h2}.has(last) && LineClasses{jv, jt}.has(kind)) ||
        (LineClasses{jt, h3}.has(last) && kind == jt))
        return false;
    // LB27
    if ((hangul.has(last) && kind == po) || (last == pr && hangul.has(kind)))
        return false;
    // LB28a
    if ((last == ap && syllables.has(kind)) ||
        (syllables.has(last) && LineClasses{vf, vi}.has(kind)) ||
        (syllables.has(before) && last == vi && LineClasses{ak, dotted_circle}.has(kind)) ||
        (syllables.has(last) && syllables.has(kind) && next(i).unit.kind == vf))
        return false;
    // LB29
    if (last == is && letters.has(kind))
        return false;
    // LB30
    if (((letters.has(last) || last == nu) && kind == op && !now.wide) ||
        (last == cp && !last_.wide && (letters.has(kind) || kind == nu)))
        return false;
    // LB30a
    if (odd_indicators_ && kind == ri)
        return false;
    // LB30b, LB31
    return kind != em || (last != eb && !last_.reserved_pictograph);
}

} // namespace

void find_lines(std::span<const char32_t> text, std::span<std::uint8_t> bounds) noexcept {
    if (text.empty())
        return;
    LineBreaker breaker(text);
    for (std::size_t i = 0; i < text.size(); ++i)
        bounds[i] |= breaker.flags(i);
    bounds[text.size()] |= breaker.flags_at_end();
}

bool is_word_character(char32_t character) noexcept {
    return Properties(character).word_character();
}
bool is_emoji(char32_t character) noexcept {
    return Properties(character).emoji();
}
bool has_emoji_presentation(char32_t character) noexcept {
    return Properties(character).emoji_presentation();
}
bool is_pictographic(char32_t character) noexcept {
    return Properties(character).pictographic();
}
bool is_ignorable(char32_t character) noexcept {
    return Properties(character).ignorable();
}

} // namespace minnow::text
