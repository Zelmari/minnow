#pragma once

#include "base/loop.hpp"
#include "script/binding.hpp"
#include "script/problem.hpp"

#include <string>
#include <vector>

// Finds mistakes in a config without showing anything: "minnow check".
//
// The config runs with the sample values from api/. Every window is filled, open
// or not, both sides of each ui.when are made, and handlers and timers run once.
// Then it runs again without a battery, without open windows and so on, which
// finds places that forget that something can be nil.
namespace minnow::script {

struct Check {
    std::vector<Problem> problems; // sorted by their place, errors and warnings
    std::string output;            // what the config printed
    int windows = 0, elements = 0;

    bool failed() const noexcept;
    // One paragraph for each problem, and a last line that sums it up.
    std::string text() const;
    // {"ok": false, "problems": [{"severity", "file", "line", "column", "message",
    // "suggestion", "trace"}], "output": "..."}
    std::string json() const;
};

// A config from a folder, and the file in it that Minnow would run. extra: modules
// besides those in api/, for tests.
Check check_file(Loop &loop, const std::string &folder, const std::string &file,
                 std::span<const Type *const> extra = {});
// A config from a text. files: more files that require() finds, with their names.
struct SourceFile {
    std::string name, text;
};
Check check_text(Loop &loop, const std::string &text, std::span<const SourceFile> files = {},
                 std::span<const Type *const> extra = {});

} // namespace minnow::script
