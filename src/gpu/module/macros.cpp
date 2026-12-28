#include "gpu/module/macros.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace minnow::gpu {
namespace {

using Words = std::span<const std::string_view>;

constexpr int most_depth = 100;

bool is_letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// Without comments and line breaks that do not count.
std::string without_comments(std::string_view source) {
    std::string joined, result;
    for (std::size_t i = 0; i < source.size(); i++) {
        if (source.substr(i).starts_with("\\\n")) {
            i++;
        } else {
            joined += source[i];
        }
    }
    for (std::size_t i = 0; i < joined.size(); i++) {
        const auto rest = std::string_view(joined).substr(i);
        if (rest.starts_with("//")) {
            i = std::min(joined.find('\n', i), joined.size()) - 1;
        } else if (rest.starts_with("/*")) {
            i = std::min(joined.find("*/", i + 2), joined.size() - 2) + 1;
            result += ' ';
        } else {
            result += joined[i];
        }
    }
    return result;
}

void split(std::string_view text, std::vector<std::string_view> &words) {
    for (std::size_t i = 0; i < text.size();) {
        std::size_t end = i + 1;
        if (is_letter(text[i])) {
            while (end < text.size() && is_letter(text[end])) {
                end++;
            }
        }
        if (static_cast<unsigned char>(text[i]) > ' ') {
            words.push_back(text.substr(i, end - i));
        }
        i = end;
    }
}

// The end of what is in the brackets that open at `begin`.
std::size_t closing(Words words, std::size_t begin) {
    int open = 0;
    for (std::size_t i = begin; i < words.size(); i++) {
        open += words[i] == "(" ? 1 : words[i] == ")" ? -1 : 0;
        if (open == 0) {
            return i;
        }
    }
    return words.size();
}

class Macros {
  public:
    struct Size {
        double own = 0;       // words that are always there
        double arguments = 0; // how often each argument appears
    };

    void define(std::string_view line) {
        std::vector<std::string_view> words;
        split(line, words);
        if (words.empty()) {
            return;
        }
        Macro macro;
        std::size_t body = 1;
        // Only a bracket right after the name begins a list of parameters.
        macro.takes_arguments =
            line.substr(line.find(words[0])).substr(words[0].size()).starts_with('(');
        if (macro.takes_arguments) {
            const std::size_t end = closing(words, 1);
            macro.parameters.assign(words.begin() + 2,
                                    words.begin() +
                                        static_cast<std::ptrdiff_t>(std::max<std::size_t>(end, 2)));
            body = std::min(end + 1, words.size());
        }
        macro.body.assign(words.begin() + static_cast<std::ptrdiff_t>(body), words.end());
        macros_.emplace(words[0], std::move(macro));
    }

    Size measure(Words words, Words parameters, int depth) {
        if (depth > most_depth) {
            return {.own = std::numeric_limits<double>::infinity()};
        }
        Size total;
        for (std::size_t i = 0; i < words.size(); i++) {
            if (std::ranges::contains(parameters, words[i])) {
                total.arguments++;
                continue;
            }
            const auto [first, last] = macros_.equal_range(words[i]);
            Size largest{.own = 1};
            bool takes_arguments = false;
            for (auto found = first; found != last; ++found) {
                const Size size = measure(found->second, depth + 1);
                largest = {std::max(largest.own, size.own),
                           std::max(largest.arguments, size.arguments)};
                takes_arguments = takes_arguments || found->second.takes_arguments;
            }
            total.own += largest.own;
            if (takes_arguments && i + 1 < words.size() && words[i + 1] == "(") {
                const std::size_t end = closing(words, i + 1);
                const Size inside = measure(words.subspan(i + 2, std::max(end, i + 2) - (i + 2)),
                                            parameters, depth + 1);
                if (largest.arguments > 0) {
                    total.own += largest.arguments * inside.own;
                    total.arguments += largest.arguments * inside.arguments;
                }
                i = end;
            }
        }
        return total;
    }

  private:
    struct Macro {
        std::vector<std::string_view> parameters, body;
        bool takes_arguments = false;
        bool busy = false;
        std::optional<Size> size;
    };

    Size measure(Macro &macro, int depth) {
        if (macro.busy) {
            return {.own = 1}; // A macro is not expanded inside of itself.
        }
        if (!macro.size) {
            macro.busy = true;
            macro.size = measure(macro.body, macro.parameters, depth);
            macro.busy = false;
        }
        return *macro.size;
    }

    std::unordered_multimap<std::string_view, Macro> macros_;
};

} // namespace

double expanded_size(std::string_view source) {
    const std::string text = without_comments(source);
    std::vector<std::string_view> words;
    Macros macros;
    for (std::size_t begin = 0; begin < text.size();) {
        const std::size_t end = std::min(text.find('\n', begin), text.size());
        std::string_view line = std::string_view(text).substr(begin, end - begin);
        begin = end + 1;
        const auto skip = [&line](std::string_view what) {
            line.remove_prefix(std::min(line.find_first_not_of(" \t"), line.size()));
            const bool found = line.starts_with(what);
            line.remove_prefix(found ? what.size() : 0);
            return found;
        };
        if (!skip("#")) {
            split(line, words);
        } else if (skip("define")) {
            macros.define(line);
        }
    }
    return macros.measure(words, {}, 0).own;
}

} // namespace minnow::gpu
