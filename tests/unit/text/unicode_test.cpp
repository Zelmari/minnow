#include "text/unicode.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace minnow::text {
namespace {

using Find = void (*)(std::span<const char32_t>, std::span<std::uint8_t>) noexcept;

std::vector<std::uint8_t> bounds(Find find, std::u32string_view text) {
    std::vector<std::uint8_t> result(text.size() + 1);
    find(text, result);
    return result;
}

// The text with a "|" at each place that has the flag.
std::string marked(Find find, std::uint8_t flag, std::u32string_view text) {
    const auto places = bounds(find, text);
    std::string result;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (places[i] & flag)
            result += '|';
        if (i < text.size())
            result += text[i] < 0x80 ? static_cast<char>(text[i]) : '?';
    }
    return result;
}

// Runs a file of Unicode's tests. A line is "÷ 0061 × 0308 ÷ 0062 ÷ # comment", where ÷ is a
// boundary and × is not.
void run_file(const char *name, Find find, std::uint8_t flag) {
    std::ifstream file(std::string(UNICODE_TESTS) + "/" + name);
    ASSERT_TRUE(file) << name;
    std::string line;
    int cases = 0, failed = 0;
    while (std::getline(file, line)) {
        std::u32string text;
        std::vector<bool> expected;
        const char *at = line.data(), *const end = at + std::min(line.find('#'), line.size());
        while (at < end) {
            if (*at == '\xc3') {
                expected.push_back(at[1] == '\xb7');
                at += 2;
            } else if (std::isxdigit(static_cast<unsigned char>(*at))) {
                std::uint32_t character = 0;
                at = std::from_chars(at, end, character, 16).ptr;
                text += static_cast<char32_t>(character);
            } else {
                ++at;
            }
        }
        if (text.empty())
            continue;
        ASSERT_EQ(expected.size(), text.size() + 1) << line;
        ++cases;
        const auto found = bounds(find, text);
        const bool same = std::ranges::equal(
            found, expected, {}, [&](std::uint8_t flags) { return (flags & flag) != 0; });
        if (!same && ++failed <= 10)
            ADD_FAILURE() << line;
    }
    EXPECT_EQ(failed, 0);
    EXPECT_GT(cases, 100);
    std::printf("%s: %d of %d passed\n", name, cases - failed, cases);
}

TEST(Unicode, Graphemes) {
    run_file("GraphemeBreakTest.txt", find_graphemes, boundary::grapheme);
}
TEST(Unicode, Words) {
    run_file("WordBreakTest.txt", find_words, boundary::word);
}
TEST(Unicode, Lines) {
    run_file("LineBreakTest.txt", find_lines, boundary::line);
}

TEST(Unicode, GraphemesOfEmoji) {
    const auto graphemes = [](std::u32string_view text) {
        return marked(find_graphemes, boundary::grapheme, text);
    };
    EXPECT_EQ(graphemes(U"\U0001F468\u200D\U0001F469\u200D\U0001F467\u200D\U0001F466!"),
              "|???????|!|");
    EXPECT_EQ(graphemes(U"\U0001F44D\U0001F3FD\U0001F44D"), "|??|?|");
    EXPECT_EQ(graphemes(U"\U0001F1E9\U0001F1EA\U0001F1EB\U0001F1F7\U0001F1EF"), "|??|??|?|");
    EXPECT_EQ(graphemes(U"1\uFE0F\u20E3\u2764\uFE0F"), "|1??|??|");
    // Two emoji are only joined if the first one is a pictograph.
    EXPECT_EQ(graphemes(U"a\u200D\U0001F469"), "|a?|?|");
}

TEST(Unicode, WordsOfNormalText) {
    const auto words = [](std::u32string_view text) {
        return marked(find_words, boundary::word, text);
    };
    EXPECT_EQ(words(U"It can't cost $3.50, ok?"), "|It| |can't| |cost| |$|3.50|,| |ok|?|");
    EXPECT_EQ(words(U"snake_case a.b."), "|snake_case| |a.b|.|");
    EXPECT_EQ(words(U"a\r\n\nb"), "|a|\r\n|\n|b|");
}

TEST(Unicode, LinesOfNormalText) {
    const auto lines = [](std::u32string_view text) {
        return marked(find_lines, boundary::line, text);
    };
    EXPECT_EQ(lines(U"See https://example.org/a-b (or not), -5 and 1,000.50 $"),
              "See |https://|example.org/|a-|b |(or |not), |-5 |and |1,000.50 |$|");
    EXPECT_EQ(lines(U"a\u00A0b well-known"), "a?b |well-|known|");
    // Japanese, where the full stop may not start a line.
    EXPECT_EQ(lines(U"\u65E5\u672C\u8A9E\u3002\u65E5"), "?|?|??|?|");
    // Flags are counted in pairs again after a space.
    EXPECT_EQ(lines(U"\U0001F1E9 \U0001F1EA\U0001F1EB\U0001F1F7"), "? |??|?|");
    // Korean breaks between syllables.
    EXPECT_EQ(lines(U"\uD55C\uAD6D"), "?|?|");
    // Thai needs a dictionary, so it only breaks at the space.
    EXPECT_EQ(lines(U"\u0E20\u0E32\u0E29\u0E32 \u0E44\u0E17\u0E22"), "???? |???|");
}

TEST(Unicode, NewlinesMustBreak) {
    const auto must = [](std::u32string_view text) {
        return marked(find_lines, boundary::must_break, text);
    };
    EXPECT_EQ(must(U"a\nb"), "a\n|b");
    EXPECT_EQ(must(U"a\r\nb\r"), "a\r\n|b\r|");
    EXPECT_EQ(must(U"a \n \nb"), "a \n| \n|b");
    EXPECT_EQ(must(U"a\u2028b\u2029\u0085"), "a?|b?|?|");
    EXPECT_EQ(must(U"\n\u0308"), "\n|?");
    EXPECT_EQ(must(U"a\n b"), "a\n| b");
    EXPECT_EQ(must(U"a\n "), "a\n| ");
    EXPECT_EQ(must(U"a b"), "a b");
}

TEST(Unicode, EmptyTextHasNoBoundaries) {
    EXPECT_EQ(bounds(find_graphemes, U""), std::vector<std::uint8_t>{0});
    EXPECT_EQ(bounds(find_words, U""), std::vector<std::uint8_t>{0});
    EXPECT_EQ(bounds(find_lines, U""), std::vector<std::uint8_t>{0});
}

TEST(Unicode, KeepsOtherFlags) {
    std::vector<std::uint8_t> places(4, 0x80);
    const std::u32string_view text = U"a b";
    find_graphemes(text, places);
    find_words(text, places);
    find_lines(text, places);
    using namespace boundary;
    EXPECT_EQ(places, (std::vector<std::uint8_t>{0x80 | grapheme | word, 0x80 | grapheme | word,
                                                 0x80 | grapheme | word | line,
                                                 0x80 | grapheme | word | line}));
}

TEST(Unicode, CharacterProperties) {
    EXPECT_TRUE(is_word_character(U'a'));
    EXPECT_TRUE(is_word_character(U'7'));
    EXPECT_TRUE(is_word_character(U'\u65E5'));
    EXPECT_TRUE(is_word_character(U'\u0E01'));
    EXPECT_FALSE(is_word_character(U' '));
    EXPECT_FALSE(is_word_character(U'-'));
    EXPECT_FALSE(is_word_character(U'\U0001F600'));

    EXPECT_TRUE(is_emoji(U'\U0001F600') && has_emoji_presentation(U'\U0001F600'));
    EXPECT_TRUE(is_emoji(U'\u2764') && !has_emoji_presentation(U'\u2764'));
    EXPECT_TRUE(is_emoji(U'#') && !is_pictographic(U'#'));
    EXPECT_TRUE(!is_emoji(U'\U0001FC00') && is_pictographic(U'\U0001FC00'));
    EXPECT_FALSE(is_emoji(U'a'));

    EXPECT_TRUE(is_ignorable(U'\u200B'));
    EXPECT_TRUE(is_ignorable(U'\uFE0F'));
    EXPECT_TRUE(is_ignorable(U'\U000E0100'));
    EXPECT_FALSE(is_ignorable(U' '));
}

struct Decoding {
    std::string_view text;
    std::vector<std::pair<char32_t, std::uint32_t>> expected;
};

TEST(Unicode, Decode) {
    constexpr char32_t bad = 0xfffd;
    const Decoding cases[] = {
        {"a\x7f", {{U'a', 1}, {0x7f, 1}}},
        {{"\0", 1}, {{0, 1}}},
        {"\u00e9\u20ac\U0001F600", {{0xe9, 2}, {0x20ac, 3}, {0x1f600, 4}}},
        {"\xc2\x80\xdf\xbf\xe0\xa0\x80\xef\xbf\xbf",
         {{0x80, 2}, {0x7ff, 2}, {0x800, 3}, {0xffff, 3}}},
        {"\xf0\x90\x80\x80\xf4\x8f\xbf\xbf", {{0x10000, 4}, {0x10ffff, 4}}},
        // Lone continuation bytes and bytes that never occur.
        {"\x80\xbf", {{bad, 1}, {bad, 1}}},
        {"\xfe\xff\xf5\xc0\xc1", {{bad, 1}, {bad, 1}, {bad, 1}, {bad, 1}, {bad, 1}}},
        // Longer than needed.
        {"\xc0\xaf", {{bad, 1}, {bad, 1}}},
        {"\xe0\x9f\xbf", {{bad, 1}, {bad, 1}, {bad, 1}}},
        {"\xf0\x8f\xbf\xbf", {{bad, 1}, {bad, 1}, {bad, 1}, {bad, 1}}},
        // Surrogates, and above U+10FFFF.
        {"\xed\xa0\x80", {{bad, 1}, {bad, 1}, {bad, 1}}},
        {"\xed\x9f\xbf", {{0xd7ff, 3}}},
        {"\xf4\x90\x80\x80", {{bad, 1}, {bad, 1}, {bad, 1}, {bad, 1}}},
        // Cut short, by the end or by another character.
        {"\xe2\x82", {{bad, 2}}},
        {"\xf0\x9f\x98", {{bad, 3}}},
        {"\xf0\x9f\x98"
         "a",
         {{bad, 3}, {U'a', 1}}},
        {"\xe2\xe2\x82\xac", {{bad, 1}, {0x20ac, 3}}},
        {"\xc3", {{bad, 1}}},
        // The example from the Unicode Standard, table 3-8.
        {"\x61\xf1\x80\x80\xe1\x80\xc2\x62\x80\x63\x80\xbf\x64",
         {{0x61, 1},
          {bad, 3},
          {bad, 2},
          {bad, 1},
          {0x62, 1},
          {bad, 1},
          {0x63, 1},
          {bad, 1},
          {bad, 1},
          {0x64, 1}}},
    };
    for (const auto &[text, expected] : cases) {
        std::vector<std::pair<char32_t, std::uint32_t>> found;
        // A copy of the exact size lets the memory checker see reads past the end.
        const std::vector<char> bytes(text.begin(), text.end());
        for (std::size_t at = 0; at < bytes.size(); at += found.back().second) {
            const Decoded decoded = decode({bytes.data(), bytes.size()}, at);
            found.emplace_back(decoded.character, decoded.length);
        }
        EXPECT_EQ(found, expected) << testing::PrintToString(std::string(text));
    }
}

constexpr Find all[] = {find_graphemes, find_words, find_lines};

TEST(Unicode, AcceptsAnyNumberAsCharacter) {
    std::mt19937 random(1);
    std::u32string text(100'000, U' ');
    for (char32_t &character : text)
        character = random() % 2 ? static_cast<char32_t>(random() % 0x120000)
                                 : static_cast<char32_t>(random());
    for (const char32_t edge : {0xd800U, 0xdfffU, 0xffffU, 0x10ffffU, 0x110000U, 0xffffffffU}) {
        text += static_cast<char32_t>(edge);
        EXPECT_FALSE(is_emoji(static_cast<char32_t>(edge)));
        EXPECT_FALSE(is_word_character(static_cast<char32_t>(edge)));
    }
    for (const Find find : all)
        EXPECT_EQ(bounds(find, text).size(), text.size() + 1);
}

// Each of these makes a rule look ahead or remember something. If that took quadratic time, this
// would run for minutes and hit the time limit for tests.
TEST(Unicode, LongTextTakesLinearTime) {
    const std::u32string_view patterns[] = {
        U"\u0308",   U"\U0001F1E9", U"(",      U"\u201C", U"\u201D", U"a\u0308'",
        U"$(",       U"$(\u0308.",  U"\u094D", U" ",      U"1.",     U"\U0001F468\u200D",
        U"\u05D0\"", U"\u200B ",    U"\u1B05", U"a.",     U"\u00AD", U"1,",
    };
    for (const std::u32string_view pattern : patterns) {
        std::u32string text = U"a";
        while (text.size() < 300'000)
            text += pattern;
        for (const Find find : all)
            EXPECT_NE(bounds(find, text).back(), 0);
    }
}

} // namespace
} // namespace minnow::text
