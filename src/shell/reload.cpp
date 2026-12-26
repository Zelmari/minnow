#include "shell/reload.hpp"

#include "ctl/protocol.hpp"

#include <algorithm>
#include <utility>

namespace minnow::shell {
namespace {

std::optional<std::vector<script::Problem>> read_problems(std::string_view json) {
    const auto doc = ctl::parse(json);
    auto *list = yyjson_obj_get(yyjson_doc_get_root(doc.get()), "problems");
    if (!yyjson_is_arr(list)) {
        return std::nullopt;
    }
    using Severity = script::Problem::Severity;
    std::vector<script::Problem> problems;
    std::size_t index = 0, count = 0;
    yyjson_val *entry = nullptr;
    yyjson_arr_foreach(list, index, count, entry) {
        const auto text = [&](const char *key) {
            return std::string(ctl::text_of(yyjson_obj_get(entry, key)));
        };
        script::Problem problem{
            .severity = text("severity") == "warning" ? Severity::warning : Severity::error,
            .file = text("file"),
            .line = yyjson_get_int(yyjson_obj_get(entry, "line")),
            .column = yyjson_get_int(yyjson_obj_get(entry, "column")),
            .message = text("message"),
            .suggestion = text("suggestion"),
        };
        auto *trace = yyjson_obj_get(entry, "trace");
        std::size_t place = 0, places = 0;
        yyjson_val *line = nullptr;
        yyjson_arr_foreach(trace, place, places, line) {
            problem.trace.emplace_back(ctl::text_of(line));
        }
        problems.push_back(std::move(problem));
    }
    return problems;
}

script::Problem failed_check(const std::string &file, const Exit &exit) {
    script::Problem problem{.severity = script::Problem::Severity::error, .file = file};
    if (exit.timed_out) {
        problem.message = "Checking the config took too long, so it was not loaded. "
                          "Look for something that never ends";
    } else if (exit.signal != 0) {
        problem.message = "Checking the config crashed, so it was not loaded";
    } else {
        // It has a line break at the end.
        problem.message = "The config could not be checked, so it was not loaded: " +
                          exit.errors.substr(0, exit.errors.find('\n'));
    }
    return problem;
}

} // namespace

void Checker::check(const ConfigFile &file, Done done) {
    if (program_.empty()) {
        done(std::vector<script::Problem>{});
        return;
    }
    // The result may destroy or restart the process, so it is kept until then.
    auto finished = std::make_shared<Done>(std::move(done));
    auto started =
        commands_.start({.arguments = {program_, "check", "--json", file.path()}},
                        {.on_exit =
                             [finished, name = file.name](const Exit &exit) {
                                 const bool ended =
                                     exit.signal == 0 && !exit.timed_out && !exit.too_much_output;
                                 auto problems = ended ? read_problems(exit.output) : std::nullopt;
                                 (*finished)(problems ? std::move(*problems)
                                                      : std::vector{failed_check(name, exit)});
                             },
                         .collect = true,
                         .time_limit = time_limit});
    if (!started) {
        (*finished)(std::nullopt);
        return;
    }
    process_ = std::move(*started);
}

void ConfigWatcher::add_folder(const std::string &folder) {
    if (!folder_) {
        folder_ = watcher_.folder(folder, changed_).value_or(FileWatcher::Watch{});
    }
}

bool ConfigWatcher::add(const std::string &folder, const std::string &name) {
    if (std::ranges::contains(files_, name, &File::name)) {
        return false;
    }
    auto watch = watcher_.file(folder + "/" + name, changed_);
    if (watch) {
        files_.push_back({name, std::move(*watch)});
    }
    return watch.has_value();
}

void ConfigWatcher::complete(const std::vector<std::string> &files) {
    std::erase_if(files_,
                  [&](const File &file) { return !std::ranges::contains(files, file.name); });
    folder_ = {};
}

} // namespace minnow::shell
