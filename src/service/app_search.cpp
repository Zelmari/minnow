#include "service/app_search.hpp"

#include "base/utf8.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

namespace minnow {
namespace {

// U+00C0 to U+017F without accents.
constexpr std::string_view latin =
    "aaaaaaaceeeeiiiidnoooooxouuuuytsaaaaaaaceeeeiiiidnooooo/ouuuuyty"
    "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkklllllll"
    "lllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
static_assert(latin.size() == 0x180 - 0xc0);
// Those that become two letters: Æ, ß and so on. This is the second one.
constexpr std::array<std::pair<char32_t, char>, 9> doubles{{{0xc6, 'e'},
                                                            {0xe6, 'e'},
                                                            {0xdf, 's'},
                                                            {0xde, 'h'},
                                                            {0xfe, 'h'},
                                                            {0x132, 'j'},
                                                            {0x133, 'j'},
                                                            {0x152, 'e'},
                                                            {0x153, 'e'}}};
// Greek letters with accents, and the sigma at the end of words.
constexpr std::array<std::pair<char32_t, char32_t>, 19> greek{{{0x386, 0x3b1},
                                                               {0x388, 0x3b5},
                                                               {0x389, 0x3b7},
                                                               {0x38a, 0x3b9},
                                                               {0x38c, 0x3bf},
                                                               {0x38e, 0x3c5},
                                                               {0x38f, 0x3c9},
                                                               {0x390, 0x3b9},
                                                               {0x3aa, 0x3b9},
                                                               {0x3ab, 0x3c5},
                                                               {0x3ac, 0x3b1},
                                                               {0x3ad, 0x3b5},
                                                               {0x3ae, 0x3b7},
                                                               {0x3af, 0x3b9},
                                                               {0x3b0, 0x3c5},
                                                               {0x3c2, 0x3c3},
                                                               {0x3cc, 0x3bf},
                                                               {0x3cd, 0x3c5},
                                                               {0x3ce, 0x3c9}}};

char32_t plain(char32_t letter) {
    if (const auto found = std::ranges::find(greek, letter, &std::pair<char32_t, char32_t>::first);
        found != greek.end()) {
        return found->second;
    }
    if (letter >= 0x391 && letter <= 0x3a9) {
        return letter + 0x20;
    }
    if (letter == 0x401 || letter == 0x451) { // Ё, which is often written Е
        return 0x435;
    }
    if (letter >= 0x400 && letter <= 0x40f) {
        return letter + 0x50;
    }
    if (letter >= 0x410 && letter <= 0x42f) {
        return letter + 0x20;
    }
    // Small letters follow the capitals.
    if ((letter >= 0x460 && letter <= 0x481) || (letter >= 0x48a && letter <= 0x4bf) ||
        (letter >= 0x4d0 && letter <= 0x52f) || (letter >= 0x1e00 && letter <= 0x1eff)) {
        return letter | 1U;
    }
    return letter;
}

void append(std::string &text, char32_t letter) {
    if (letter < 0x80) {
        text += static_cast<char>(letter);
        return;
    }
    const int more = letter < 0x800 ? 1 : letter < 0x10000 ? 2 : 3;
    constexpr std::array<unsigned, 4> marks{0, 0xc0, 0xe0, 0xf0};
    text += static_cast<char>(marks[static_cast<std::size_t>(more)] | letter >> (6 * more));
    for (int i = more - 1; i >= 0; --i) {
        text += static_cast<char>(0x80U | (letter >> (6 * i) & 0x3fU));
    }
}

bool is_separator(char c) {
    const auto byte = static_cast<unsigned char>(c);
    return byte < 0x80 && !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9');
}

bool starts_word(std::string_view text, std::size_t at) {
    return at == 0 || (is_separator(text[at - 1]) && !is_separator(text[at]));
}

std::size_t find_word_start(std::string_view text, std::string_view word) {
    auto at = text.find(word);
    while (at != std::string_view::npos && !starts_word(text, at)) {
        at = text.find(word, at + 1);
    }
    return at;
}

// Whether the letters begin the words of the text, as "gimp" does with "GNU
// Image Manipulation Program".
bool has_initials(std::string_view text, std::string_view letters) {
    std::size_t found = 0;
    for (std::size_t i = 0; i < text.size() && found < letters.size(); ++i) {
        if (starts_word(text, i) && !is_separator(text[i])) {
            if (text[i] != letters[found]) {
                return false;
            }
            ++found;
        }
    }
    return found == letters.size();
}

// The shortest part of the text that begins with a word and has all letters in
// order. Zero if there is none.
std::size_t spread(std::string_view text, std::string_view letters) {
    std::size_t best = 0;
    for (std::size_t begin = 0; begin < text.size(); ++begin) {
        if (text[begin] != letters[0] || !starts_word(text, begin)) {
            continue;
        }
        std::size_t found = 1;
        std::size_t at = begin + 1;
        for (; at < text.size() && found < letters.size(); ++at) {
            found += text[at] == letters[found];
        }
        if (found == letters.size() && (best == 0 || at - begin < best)) {
            best = at - begin;
        }
    }
    return best;
}

double match_word(std::string_view word, std::string_view name, std::string_view other) {
    if (name.starts_with(word)) {
        return name.size() == word.size() ? 100 : 90;
    }
    if (find_word_start(name, word) != std::string_view::npos) {
        return 80;
    }
    if (word.size() >= 2 && has_initials(name, word)) {
        return 70;
    }
    if (find_word_start(other, word) != std::string_view::npos) {
        return 60;
    }
    if (word.size() >= 2 && name.contains(word)) {
        return 50;
    }
    if (word.size() >= 3) {
        if (other.contains(word)) {
            return 30;
        }
        const auto length = spread(name, word);
        if (length != 0 && length <= 3 * word.size()) {
            return 10 + 10 * static_cast<double>(word.size()) / static_cast<double>(length);
        }
    }
    return -1;
}

} // namespace

std::string plain_letters(std::string_view text) {
    const auto clean = clean_line(text, text.size() * 3);
    std::string result;
    result.reserve(clean.size());
    for (std::size_t i = 0; i < clean.size();) {
        const auto lead = static_cast<unsigned char>(clean[i]);
        const std::size_t size = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        char32_t letter = size == 1 ? lead : lead & (0x7fU >> size);
        for (std::size_t j = 1; j < size; ++j) {
            letter = letter << 6 | (static_cast<unsigned char>(clean[i + j]) & 0x3fU);
        }
        i += size;
        if (letter >= 'A' && letter <= 'Z') {
            result += static_cast<char>(letter + ('a' - 'A'));
        } else if (letter >= 0xc0 && letter < 0x180) {
            result += latin[letter - 0xc0];
            const auto second =
                std::ranges::find(doubles, letter, &std::pair<char32_t, char>::first);
            if (second != doubles.end()) {
                result += second->second;
            }
        } else if (letter < 0x300 || letter > 0x36f) { // these are accents alone
            append(result, plain(letter));
        }
    }
    return result;
}

std::optional<double> match_app(std::string_view typed, std::string_view name,
                                std::string_view other) {
    const auto strip = [&] {
        typed.remove_prefix(std::min(typed.find_first_not_of(' '), typed.size()));
    };
    strip();
    typed.remove_suffix(typed.size() - (typed.find_last_not_of(' ') + 1));
    if (typed.empty()) {
        return 0;
    }
    if (name.starts_with(typed)) {
        return match_word(typed, name, other);
    }
    double worst = 100;
    while (!typed.empty()) {
        const auto end = std::min(typed.find(' '), typed.size());
        const auto score = match_word(typed.substr(0, end), name, other);
        if (score < 0) {
            return std::nullopt;
        }
        worst = std::min(worst, score);
        typed.remove_prefix(end);
        strip();
    }
    return worst;
}

} // namespace minnow
