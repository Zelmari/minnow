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
constexpr double endless = std::numeric_limits<double>::infinity();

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
std::size_t closing(Words words, std::size_t begin, std::string_view from, std::string_view to) {
    int open = 0;
    for (std::size_t i = begin; i < words.size(); i++) {
        open += words[i] == from ? 1 : words[i] == to ? -1 : 0;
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
            const std::size_t end = closing(words, 1, "(", ")");
            macro.parameters.assign(words.begin() + 2,
                                    words.begin() +
                                        static_cast<std::ptrdiff_t>(std::max<std::size_t>(end, 2)));
            body = std::min(end + 1, words.size());
        }
        macro.body.assign(words.begin() + static_cast<std::ptrdiff_t>(body), words.end());
        macros_.emplace(words[0], std::move(macro));
    }

    // From then on, the body of a function counts wherever it is called, because that is
    // where drivers put it. `words` is what is outside of macros.
    void find_functions(Words words) {
        for (auto &[name, macro] : macros_) {
            macro.size.reset();
        }
        int open = 0;
        for (std::size_t i = 0; i < words.size(); i++) {
            open += words[i] == "{" ? 1 : words[i] == "}" ? -1 : 0;
            if (open > 0 || i + 1 >= words.size() || words[i + 1] != "(") {
                continue;
            }
            const std::size_t body = closing(words, i + 1, "(", ")") + 1;
            if (body < words.size() && words[body] == "{") {
                const std::size_t end = closing(words, body, "{", "}");
                functions_.push_back({words[i], words.subspan(body, end - body)});
                i = end;
            }
        }
        // Most of them only call those before.
        for (; measured_ < functions_.size(); measured_++) {
            size_of(functions_[measured_], 0);
        }
    }

    // The largest one with this name. Those that come later only count if there is none
    // before, because a function has to be known before it is used.
    double size_of_function(std::string_view name, int depth) {
        double largest = 0;
        bool found = false;
        for (std::size_t i = 0; i < functions_.size() && (i < measured_ || !found); i++) {
            if (functions_[i].name == name && !functions_[i].busy) {
                largest = std::max(largest, size_of(functions_[i], depth + 1));
                found = true;
            }
        }
        return largest;
    }

    // `nested` for what is inside of a macro or of its arguments.
    Size measure(Words words, Words parameters, int depth, bool nested = false) {
        if (depth > most_depth) {
            return {.own = endless};
        }
        Size total;
        for (std::size_t i = 0; i < words.size(); i++) {
            if (std::ranges::contains(parameters, words[i])) {
                total.arguments++;
                continue;
            }
            const bool called = i + 1 < words.size() && words[i + 1] == "(";
            const auto [first, last] = macros_.equal_range(words[i]);
            Size largest{.own = 1};
            bool takes_arguments = false;
            for (auto found = first; found != last; ++found) {
                const Size size = measure(found->second, depth + 1);
                largest = {std::max(largest.own, size.own),
                           std::max(largest.arguments, size.arguments)};
                takes_arguments = takes_arguments || found->second.takes_arguments;
            }
            if (first == last && (called || nested)) {
                largest.own += size_of_function(words[i], depth);
            }
            if (takes_arguments && nested && !called) {
                // Whoever gets its name can use it in ways that are not counted here.
                largest.own = endless;
            }
            total.own += largest.own;
            if (takes_arguments && called) {
                const std::size_t end = closing(words, i + 1, "(", ")");
                const Size inside = measure(words.subspan(i + 2, std::max(end, i + 2) - (i + 2)),
                                            parameters, depth + 1, true);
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
    struct Function {
        std::string_view name;
        Words body;
        bool busy = false;
        std::optional<double> size{};
    };

    struct Macro {
        std::vector<std::string_view> parameters, body;
        bool takes_arguments = false;
        bool busy = false;
        int depth = 0; // where it is being measured
        std::optional<Size> size;
    };

    double size_of(Function &function, int depth) {
        if (!function.size) {
            function.busy = true;
            const double size = measure(function.body, {}, depth).own;
            function.busy = false;
            function.size = size;
        }
        return *function.size;
    }

    Size measure(Macro &macro, int depth) {
        if (macro.busy) {
            // A macro is not expanded inside of itself. Those that contain each other are
            // of no use, and hard to measure.
            return {.own = macro.depth == depth - 1 ? 1 : endless};
        }
        if (!macro.size) {
            macro.busy = true;
            macro.depth = depth;
            macro.size = measure(macro.body, macro.parameters, depth, true);
            macro.busy = false;
        }
        return *macro.size;
    }

    std::unordered_multimap<std::string_view, Macro> macros_;
    std::vector<Function> functions_;
    std::size_t measured_ = 0; // functions from the start on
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
    const double written = macros.measure(words, {}, 0).own;
    macros.find_functions(words);
    // The driver reads and checks a function only once, so more of them are as quick.
    constexpr double advantage = 4;
    return std::max(written, macros.size_of_function("color", 0) / advantage);
}

} // namespace minnow::gpu
