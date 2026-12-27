#include "script/suggest.hpp"

#include <algorithm>
#include <array>
#include <numeric>

namespace minnow::script {

namespace {

constexpr std::size_t longest = 40;

std::string simplified(std::string_view word) {
    std::string result;
    for (const char c : word.substr(0, longest)) {
        if (c >= 'A' && c <= 'Z') {
            result += static_cast<char>(c - 'A' + 'a');
        } else if (c != '_' && c != '-') {
            result += c;
        }
    }
    return result;
}

// How many letters have to be added, removed, changed or swapped.
std::size_t distance(std::string_view a, std::string_view b) {
    std::array<std::array<std::size_t, longest + 1>, 3> rows;
    std::iota(rows[0].begin(), rows[0].end(), 0U);
    for (std::size_t i = 1; i <= a.size(); ++i) {
        auto &row = rows[i % 3];
        const auto &before = rows[(i + 2) % 3];
        const auto &two_before = rows[(i + 1) % 3];
        row[0] = i;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            row[j] = std::min(
                {before[j] + 1, row[j - 1] + 1, before[j - 1] + (a[i - 1] == b[j - 1] ? 0U : 1U)});
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) {
                row[j] = std::min(row[j], two_before[j - 2] + 1);
            }
        }
    }
    return rows[a.size() % 3][b.size()];
}

} // namespace

Suggestion::Suggestion(std::string_view wrong)
    : wrong_(simplified(wrong)),
      // Short words may differ in one letter, long ones in more.
      distance_(std::max<std::size_t>(wrong_.size() / 3, 1) + 1) {}

void Suggestion::consider(std::string_view word, std::string_view meant) {
    const auto simple = simplified(word);
    // One letter in common is not enough: "x" is not like "y".
    const auto found = distance(wrong_, simple);
    if (found < distance_ && found < std::max(wrong_.size(), simple.size()) - (found ? 1 : 0)) {
        distance_ = found;
        best_ = meant;
    }
}

void Suggestion::consider_all(std::string_view words) {
    while (!words.empty()) {
        const auto end = words.find('|');
        consider(words.substr(0, end));
        words = end == std::string_view::npos ? std::string_view{} : words.substr(end + 1);
    }
}

std::string Suggestion::question() const {
    return best_.empty() ? std::string{} : " Did you mean '" + std::string(best_) + "'?";
}

bool in_list(std::string_view words, std::string_view word) noexcept {
    while (!words.empty()) {
        const auto end = std::min(words.find('|'), words.size());
        if (words.substr(0, end) == word) {
            return true;
        }
        words.remove_prefix(std::min(end + 1, words.size()));
    }
    return false;
}

} // namespace minnow::script
