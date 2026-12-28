#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace minnow::script {

// Something wrong with a config, in words its author can act on.
struct Problem {
    // A warning is about something that can go wrong, but has not yet.
    enum class Severity : unsigned char { error, warning };
    Severity severity = Severity::error;
    std::string file = {}; // relative to the config folder; may be empty
    int line = 0;          // from 1; 0: unknown
    int column = 0;        // from 1, in bytes; 0: unknown
    std::string message = {};
    std::string suggestion = {}; // the word to use instead, or nothing
    // Where it happened, innermost first: "in on_click of ui.button (bar.lua:12)".
    std::vector<std::string> trace = {};
    // Lua or the config itself gave up while code ran, so this can depend on values.
    bool raised = false;

    // "bar.lua:12:5: error: Unknown option ...", then the trace, indented.
    std::string text() const;
};

// Finds a word in the source text and sets the line and column to it. It starts
// at the line of the problem and looks further up.
void locate(Problem &problem, std::string_view source, std::string_view word);
// Finds an option: a word in the table that belongs to a call, such as color in
// text { color = "red" }. Without a call, any place on or below the line will do.
void locate_option(Problem &problem, std::string_view source, std::string_view call,
                   std::string_view word);

} // namespace minnow::script
