#pragma once

#include <algorithm>
#include <string>
#include <string_view>

namespace minnow::script {

// The word most like a misspelled one, or nothing if none is close. It ignores
// case, underscores and hyphens, so "onClick" finds "on_click".
class Suggestion {
  public:
    explicit Suggestion(std::string_view wrong);
    // Views must stay valid until the result has been used.
    void consider(std::string_view word) { consider(word, word); }
    // Suggests meant when wrong is like word, for well-known other names.
    void consider(std::string_view word, std::string_view meant);
    // Words separated by "|".
    void consider_all(std::string_view words);
    // Other names for words, such as "border_radius=radius|". counts: whether the
    // word can be used here.
    template <typename Counts> void consider_synonyms(std::string_view synonyms, Counts counts) {
        while (!synonyms.empty()) {
            const auto entry = synonyms.substr(0, synonyms.find('|'));
            synonyms.remove_prefix(std::min(entry.size() + 1, synonyms.size()));
            const auto equals = entry.find('=');
            if (counts(entry.substr(equals + 1))) {
                consider(entry.substr(0, equals), entry.substr(equals + 1));
            }
        }
    }
    std::string_view best() const noexcept { return best_; }
    // " Did you mean 'color'?", or nothing.
    std::string question() const;

  private:
    std::string wrong_;
    std::string_view best_;
    std::size_t distance_;
};

// Whether a word is in a list such as "x|y".
bool in_list(std::string_view words, std::string_view word) noexcept;

} // namespace minnow::script
