#include "text/bidi.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::text {
namespace {

using namespace std::literals;

constexpr Direction directions[] = {Direction::left_to_right, Direction::right_to_left,
                                    Direction::automatic};

struct Shown {
    std::uint8_t paragraph = 0;
    std::vector<std::uint8_t> levels;
    std::vector<std::uint32_t> order; // of the characters
};

// As if every character were a run and all of the text one line.
Shown show(Bidi &bidi, std::u32string_view text, Direction direction, std::uint8_t neutral = 0) {
    Shown result;
    result.levels.resize(text.size(), 200);
    result.order.resize(text.size());
    result.paragraph = bidi.levels(text, direction, neutral, result.levels);
    reset_trailing_levels(text, result.paragraph, result.levels);
    visual_order(result.levels, result.order);
    return result;
}

std::vector<std::string_view> split(std::string_view text, std::string_view separators) {
    std::vector<std::string_view> parts;
    while (true) {
        const std::size_t begin = text.find_first_not_of(separators);
        if (begin == text.npos)
            return parts;
        const std::size_t end = std::min(text.find_first_of(separators, begin), text.size());
        parts.push_back(text.substr(begin, end - begin));
        text.remove_prefix(end);
    }
}

std::uint32_t number(std::string_view text, int base = 10) {
    std::uint32_t value = 0;
    std::from_chars(text.data(), text.data() + text.size(), value, base);
    return value;
}

// Nothing for characters that have no level.
std::vector<std::optional<std::uint8_t>> read_levels(std::string_view text) {
    std::vector<std::optional<std::uint8_t>> levels;
    for (const std::string_view part : split(text, " \t"))
        levels.push_back(part == "x" ? std::nullopt
                                     : std::optional(static_cast<std::uint8_t>(number(part))));
    return levels;
}

std::vector<std::uint32_t> read_order(std::string_view text) {
    std::vector<std::uint32_t> order;
    for (const std::string_view part : split(text, " \t"))
        order.push_back(number(part));
    return order;
}

bool matches(const Shown &shown, const std::vector<std::optional<std::uint8_t>> &levels,
             const std::vector<std::uint32_t> &order) {
    if (shown.levels.size() != levels.size())
        return false;
    for (std::size_t i = 0; i < levels.size(); ++i)
        if (levels[i] && *levels[i] != shown.levels[i])
            return false;
    std::size_t place = 0;
    for (const std::uint32_t i : shown.order)
        if (levels[i] && (place == order.size() || order[place++] != i))
            return false;
    return place == order.size();
}

// The format is described at the top of the file.
TEST(Bidi, CharacterTestFile) {
    std::ifstream file(UNICODE_TESTS "/BidiCharacterTest.txt");
    ASSERT_TRUE(file);
    Bidi bidi;
    std::string line;
    int cases = 0, failed = 0;
    while (std::getline(file, line)) {
        const auto fields = split(line, ";");
        if (line.starts_with('#') || fields.size() < 4)
            continue;
        std::u32string text;
        for (const std::string_view part : split(fields[0], " "))
            text += static_cast<char32_t>(number(part, 16));
        const Shown shown = show(bidi, text, directions[number(fields[1])]);
        ++cases;
        if ((shown.paragraph != number(fields[2]) ||
             !matches(shown, read_levels(fields[3]),
                      read_order(fields.size() > 4 ? fields[4] : ""))) &&
            ++failed <= 10)
            ADD_FAILURE() << line << "\ngot " << testing::PrintToString(shown.levels);
    }
    EXPECT_EQ(failed, 0);
    EXPECT_GT(cases, 90'000);
    std::printf("BidiCharacterTest.txt: %d of %d passed\n", cases - failed, cases);
}

TEST(Bidi, ClassTestFile) {
    const std::map<std::string_view, char32_t> characters = {
        {"L", U'a'},        {"R", U'\u05D0'},   {"AL", U'\u0627'},  {"EN", U'1'},
        {"ES", U'+'},       {"ET", U'$'},       {"AN", U'\u0661'},  {"CS", U','},
        {"NSM", U'\u0300'}, {"BN", U'\u00AD'},  {"B", U'\u2029'},   {"S", U'\t'},
        {"WS", U' '},       {"ON", U'!'},       {"LRE", U'\u202A'}, {"RLE", U'\u202B'},
        {"PDF", U'\u202C'}, {"LRO", U'\u202D'}, {"RLO", U'\u202E'}, {"LRI", U'\u2066'},
        {"RLI", U'\u2067'}, {"FSI", U'\u2068'}, {"PDI", U'\u2069'},
    };
    std::ifstream file(UNICODE_TESTS "/BidiTest.txt");
    ASSERT_TRUE(file);
    Bidi bidi;
    std::string line;
    std::vector<std::optional<std::uint8_t>> levels;
    std::vector<std::uint32_t> order;
    std::u32string text;
    int cases = 0, failed = 0;
    while (std::getline(file, line)) {
        if (line.starts_with("@Levels:")) {
            levels = read_levels(std::string_view(line).substr(8));
        } else if (line.starts_with("@Reorder:")) {
            order = read_order(std::string_view(line).substr(9));
        } else if (const std::size_t semicolon = line.find(';');
                   !line.starts_with('#') && semicolon != line.npos) {
            text.clear();
            for (const std::string_view part :
                 split(std::string_view(line).substr(0, semicolon), " \t"))
                text += characters.at(part);
            const std::uint32_t set = number(split(line.substr(semicolon + 1), " \t")[0], 16);
            for (const auto &[bit, direction] : {std::pair{1U, Direction::automatic},
                                                 {2U, Direction::left_to_right},
                                                 {4U, Direction::right_to_left}}) {
                if (!(set & bit))
                    continue;
                ++cases;
                const Shown shown = show(bidi, text, direction);
                const bool needed = shown.paragraph == 1 || needs_bidi(text);
                const bool flat = std::ranges::all_of(
                    shown.levels, [](std::uint8_t level) { return level == 0; });
                if ((!matches(shown, levels, order) || (!needed && !flat)) && ++failed <= 10)
                    ADD_FAILURE() << line << " direction " << bit << "\ngot "
                                  << testing::PrintToString(shown.levels);
            }
        }
    }
    EXPECT_EQ(failed, 0);
    EXPECT_GT(cases, 700'000);
    std::printf("BidiTest.txt: %d of %d passed\n", cases - failed, cases);
}

TEST(Bidi, NeutralDirectionDecidesWithoutLetters) {
    Bidi bidi;
    EXPECT_EQ(show(bidi, U"12:30", Direction::automatic, 0).paragraph, 0);
    const Shown shown = show(bidi, U"12:30!", Direction::automatic, 1);
    EXPECT_EQ(shown.paragraph, 1);
    EXPECT_EQ(shown.levels, (std::vector<std::uint8_t>{2, 2, 2, 2, 2, 1}));
    EXPECT_EQ(show(bidi, U"a!", Direction::automatic, 1).paragraph, 0);
    EXPECT_EQ(show(bidi, U"", Direction::automatic, 1).paragraph, 1);
    // Letters inside an isolate do not count.
    EXPECT_EQ(show(bidi, U"\u2068\u05D0\u2069 a", Direction::automatic).paragraph, 0);
    EXPECT_EQ(show(bidi, U"\u2068\u05D0", Direction::automatic).paragraph, 0);
}

TEST(Bidi, OnlyNeedsLevelsForRightToLeftText) {
    EXPECT_FALSE(needs_bidi(U""sv));
    EXPECT_FALSE(needs_bidi(U"Hello 12, \u00e9\u65E5\U0001F600"sv));
    EXPECT_TRUE(needs_bidi(U"a \u05D0"sv));
    EXPECT_TRUE(needs_bidi(U"a \u0627"sv));
    EXPECT_TRUE(needs_bidi(U"a \u0661"sv));
    EXPECT_TRUE(needs_bidi(U"\u2066"
                           U"a"sv));
    EXPECT_TRUE(needs_bidi(U"\u202D"
                           U"a"sv));
}

TEST(Bidi, LinesOfOneParagraph) {
    const std::u32string_view text = U"\u05D0\u05D1 a\u05D0";
    Bidi bidi;
    std::vector<std::uint8_t> levels(text.size());
    const std::uint8_t paragraph = bidi.levels(text, Direction::left_to_right, 0, levels);
    EXPECT_EQ(levels, (std::vector<std::uint8_t>{1, 1, 0, 0, 1}));
    // The same space goes to the end of the paragraph if a line ends there.
    const std::u32string_view hebrew = U"\u05D0 \u05D1";
    levels.resize(hebrew.size());
    bidi.levels(hebrew, Direction::left_to_right, 0, levels);
    EXPECT_EQ(levels, (std::vector<std::uint8_t>{1, 1, 1}));
    reset_trailing_levels(hebrew.substr(0, 2), paragraph, std::span(levels).first(2));
    EXPECT_EQ(levels, (std::vector<std::uint8_t>{1, 0, 1}));
    // Also before a tab.
    std::vector<std::uint8_t> tabs{1, 1, 1, 1, 1};
    reset_trailing_levels(U"\u05D0 \t\u05D0 "sv, 0, tabs);
    EXPECT_EQ(tabs, (std::vector<std::uint8_t>{1, 0, 0, 1, 0}));
}

TEST(Bidi, OrderOfRuns) {
    const auto order = [](std::vector<std::uint8_t> levels) {
        std::vector<std::uint32_t> result(levels.size());
        visual_order(levels, result);
        return result;
    };
    using Order = std::vector<std::uint32_t>;
    EXPECT_EQ(order({}), Order{});
    EXPECT_EQ(order({0, 0, 0}), (Order{0, 1, 2}));
    EXPECT_EQ(order({0, 1, 0}), (Order{0, 1, 2}));
    EXPECT_EQ(order({1, 2, 1}), (Order{2, 1, 0}));
    EXPECT_EQ(order({0, 1, 2, 1, 0}), (Order{0, 3, 2, 1, 4}));
    EXPECT_EQ(order({2, 3, 4}), (Order{0, 2, 1}));
}

TEST(Bidi, InvisibleCharactersFollowTheTextBeforeThem) {
    Bidi bidi;
    EXPECT_EQ(show(bidi, U"\u05D0\u200C\u05D1", Direction::left_to_right).levels,
              (std::vector<std::uint8_t>{1, 1, 1}));
    EXPECT_EQ(show(bidi, U"\u200C\u05D0", Direction::left_to_right).levels,
              (std::vector<std::uint8_t>{0, 1}));
}

// Definition BD16 gives up on all brackets if they are nested too deeply.
TEST(Bidi, TooManyNestedBrackets) {
    Bidi bidi;
    const auto level_of_closing = [&](std::size_t more) {
        const std::u32string text = U"\u05D0(\u05D1)" + std::u32string(more, U'(');
        return show(bidi, text, Direction::left_to_right).levels[3];
    };
    EXPECT_EQ(level_of_closing(63), 1);
    EXPECT_EQ(level_of_closing(64), 0);
}

// Text is meant to be split into paragraphs, but a newline in the middle must do no harm.
TEST(Bidi, NewlineInTheMiddleEndsEverything) {
    Bidi bidi;
    std::u32string text = U"\u202E.\u2067.\u2029.\u2069.\u202C.";
    std::ranges::replace(text, U'.', U'a');
    EXPECT_EQ(show(bidi, text, Direction::left_to_right).levels,
              (std::vector<std::uint8_t>{0, 1, 1, 4, 0, 0, 0, 0, 0, 0}));
    // The isolate before the newline has nothing to do with the end of one after it.
    text = U"\u202E.\u2067.\u2029\u202B.\u202C\u2069.";
    std::ranges::replace(text, U'.', U'a');
    const Shown shown = show(bidi, text, Direction::left_to_right);
    EXPECT_EQ(shown.levels[8], 0);
    EXPECT_EQ(shown.levels[9], 0);
}

TEST(Bidi, WorksAfterRelease) {
    Bidi bidi;
    const Shown first = show(bidi, U"a \u2067\u05D0(1)\u2069", Direction::automatic);
    bidi.release();
    EXPECT_EQ(show(bidi, U"a \u2067\u05D0(1)\u2069", Direction::automatic).levels, first.levels);
}

TEST(Bidi, AcceptsAnyNumberAsCharacter) {
    std::mt19937 random(1);
    Bidi bidi;
    constexpr std::array<char32_t, 14> special = {
        U'\u202A', U'\u202B', U'\u202C', U'\u202D', U'\u202E', U'\u2066', U'\u2067',
        U'\u2068', U'\u2069', U'\u2029', U'(',      U')',      U'\u0627', U'1'};
    for (int round = 0; round < 2000; ++round) {
        std::u32string text(random() % 200, U' ');
        for (char32_t &character : text)
            character = random() % 4   ? special[random() % special.size()]
                        : random() % 2 ? static_cast<char32_t>(random() % 0x120000)
                                       : static_cast<char32_t>(random());
        const Shown shown = show(bidi, text, directions[random() % 3], random() % 2);
        std::vector<bool> seen(text.size());
        for (const std::uint32_t i : shown.order)
            seen.at(i) = true;
        EXPECT_EQ(std::ranges::count(seen, true), static_cast<std::ptrdiff_t>(text.size()));
        for (const std::uint8_t level : shown.levels)
            EXPECT_LE(level, 126);
    }
}

// If any of these took quadratic time, this would run for minutes and hit the time limit for
// tests.
TEST(Bidi, LongTextTakesLinearTime) {
    const std::u32string_view patterns[] = {
        U"\u202A",
        U"\u202E",
        U"\u202B\u202A",
        U"\u2067",
        U"\u2068",
        U"(",
        U")",
        U"(\u05D0",
        U"()",
        U"([{",
        U"$",
        U"\u0300",
        U"(\u0300",
        U"\u2068!",
        U"\u2068\u2069",
        U"a\u05D0",
        U"\u2069",
        U"!",
        U"\u2067\u00AD",
        U"\u05D0 1,\u0661",
    };
    Bidi bidi;
    for (const std::u32string_view pattern : patterns) {
        std::u32string text = U"\u05D0";
        while (text.size() < 100'000)
            text += pattern;
        EXPECT_EQ(show(bidi, text, Direction::automatic).order.size(), text.size());
        // Then as many characters that close something.
        text += std::u32string(text.size(), pattern[0] == U'(' ? U')' : U'\u2069');
        EXPECT_EQ(show(bidi, text, Direction::automatic).order.size(), text.size());
    }
}

} // namespace
} // namespace minnow::text
