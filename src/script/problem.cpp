#include "script/problem.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <utility>

namespace minnow::script {

std::string Problem::text() const {
    std::string result = file;
    if (line > 0) {
        result += ':' + std::to_string(line);
        if (column > 0) {
            result += ':' + std::to_string(column);
        }
    }
    result += result.empty() ? "" : ": ";
    result += severity == Severity::error ? "error: " : "warning: ";
    result += message;
    for (const auto &entry : trace) {
        result += "\n    " + entry;
    }
    return result;
}

namespace {

bool in_word(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

struct Token {
    std::string_view text; // a word, a string or one other character; empty at the end
    int line, column;
    bool string = false; // the text is without the quotes
};

// Reads words, strings and punctuation, but not comments and long strings.
class Scanner {
  public:
    explicit Scanner(std::string_view source) : source_(source) {}

    Token next() {
        for (;;) {
            skip_space();
            if (at_ >= source_.size()) {
                return {{}, line_, 0};
            }
            const auto rest = source_.substr(at_);
            if (rest.starts_with("--")) {
                advance(2);
                if (!skip_long_bracket()) {
                    advance(std::min(source_.find('\n', at_), source_.size()) - at_);
                }
            } else if (rest.front() == '"' || rest.front() == '\'') {
                Token token{{}, line_, static_cast<int>(at_ - line_start_) + 2, true};
                const auto start = at_ + 1;
                skip_string(rest.front());
                token.text = source_.substr(start, at_ - start - (at_ - start > 0 ? 1 : 0));
                if (!token.text.empty()) {
                    return token;
                }
            } else if (!skip_long_bracket()) {
                std::size_t size = 0;
                while (size < rest.size() && in_word(rest[size])) {
                    ++size;
                }
                size = std::max<std::size_t>(size, 1);
                const Token token{rest.substr(0, size), line_,
                                  static_cast<int>(at_ - line_start_) + 1};
                advance(size);
                return token;
            }
        }
    }

  private:
    void advance(std::size_t count) {
        for (; count > 0 && at_ < source_.size(); --count, ++at_) {
            if (source_[at_] == '\n') {
                ++line_;
                line_start_ = at_ + 1;
            }
        }
    }
    void skip_space() {
        while (at_ < source_.size() &&
               std::isspace(static_cast<unsigned char>(source_[at_])) != 0) {
            advance(1);
        }
    }
    void skip_string(char quote) {
        advance(1);
        while (at_ < source_.size() && source_[at_] != quote && source_[at_] != '\n') {
            advance(source_[at_] == '\\' ? 2 : 1);
        }
        advance(1);
    }
    // [[...]] and [==[...]==]
    bool skip_long_bracket() {
        auto end = at_ + 1;
        while (end < source_.size() && source_[end] == '=') {
            ++end;
        }
        if (at_ >= source_.size() || source_[at_] != '[' || end >= source_.size() ||
            source_[end] != '[') {
            return false;
        }
        const auto close = "]" + std::string(end - at_ - 1, '=') + "]";
        const auto found = source_.find(close, end);
        advance((found == std::string_view::npos ? source_.size() : found + close.size()) - at_);
        return true;
    }

    std::string_view source_;
    std::size_t at_ = 0, line_start_ = 0;
    int line_ = 1;
};

} // namespace

void locate(Problem &problem, std::string_view source, std::string_view word) {
    Scanner scanner(source);
    Token best{{}, 0, 0};
    for (auto token = scanner.next(); !token.text.empty() && token.line <= problem.line;
         token = scanner.next()) {
        if (!token.string && token.text == word) {
            best = token;
        }
    }
    if (best.line > 0) {
        problem.line = best.line;
        problem.column = best.column;
    }
}

void locate_option(Problem &problem, std::string_view source, std::string_view call,
                   std::string_view word) {
    if (word.empty() || problem.line <= 0) {
        return;
    }
    Scanner scanner(source);
    auto token = scanner.next();
    while (!token.text.empty() && token.line < problem.line) {
        token = scanner.next();
    }
    if (call.empty()) {
        // Lua gives the last line of a statement, and the word may come before.
        auto found = problem;
        locate(found, source, word);
        if (found.column > 0 && found.line + 3 >= problem.line) {
            problem = std::move(found);
            return;
        }
    }
    // For each open bracket: whether it is the table of the call.
    std::vector<bool> open;
    bool after_call = false;
    Token deeper{{}, 0, 0}; // in a table inside of the table
    for (; !token.text.empty(); token = scanner.next()) {
        if (open.empty() && token.line > problem.line) {
            break; // the statement has ended
        }
        const char c = token.string ? 'a' : token.text.front();
        if (c == '(') {
            open.push_back(false); // text({ ... }) is the same as text { ... }
        } else if (c == '{') {
            open.push_back(std::exchange(after_call, false));
        } else if (c == '}' || c == ')') {
            if (!open.empty()) {
                open.pop_back();
            }
            after_call = false;
        } else if (token.text == word && (call.empty() || (!open.empty() && open.back()))) {
            problem.line = token.line;
            problem.column = token.column;
            return;
        } else {
            if (token.text == word && deeper.line == 0 && std::ranges::contains(open, true)) {
                deeper = token;
            }
            after_call = !token.string && token.text == call;
        }
    }
    if (deeper.line > 0) {
        problem.line = deeper.line;
        problem.column = deeper.column;
    }
}

} // namespace minnow::script
