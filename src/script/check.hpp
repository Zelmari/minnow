#pragma once

#include "base/gpu_reason.hpp"
#include "base/loop.hpp"
#include "script/binding.hpp"
#include "script/problem.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

// Finds mistakes in a config without showing anything: "minnow check".
//
// The config runs with the sample values from api/. Every window is filled, both
// sides of each ui.when are made, and handlers and timers run once. A window that
// is closed waits until a handler opens it. If none does, it is tried at the end,
// and what can fail only because a value is not there yet is a warning.
// Then it runs again without a battery, without open windows and so on, which
// finds places that forget that something can be nil. A config that needs too much
// processor time is not tried to the end, and the result says so.
namespace minnow::script {

struct Check {
    std::vector<Problem> problems; // sorted by their place, errors and warnings
    std::string output;            // what the config printed
    int windows = 0, elements = 0;
    // What needs the graphics card, in the order in which it was found. Empty if the
    // config forbids to use it.
    std::vector<gpu::Reason> gpu;
    bool lock_screen = false; // which never uses it

    bool failed() const noexcept;
    // One paragraph for each problem, and a last line that sums it up.
    std::string text() const;
    // {"ok": false, "problems": [{"severity", "file", "line", "column", "message",
    // "suggestion", "trace"}], "gpu": [{"file", "line", "need"}], "output": "..."}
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

// Runs a check in a process of its own. If a config manages to crash Minnow, to
// keep it busy forever or to take all memory, the result is a problem that names
// the place where that happened. print gets the result, in that process if all
// went well. Returns whether the config has no errors.
struct ApartLimits {
    std::chrono::seconds processor_time{8}, time{15};
    std::size_t memory = std::size_t{1} << 30;
};
bool check_apart(const std::function<Check()> &check,
                 const std::function<void(const Check &)> &print, ApartLimits limits = {});

} // namespace minnow::script
