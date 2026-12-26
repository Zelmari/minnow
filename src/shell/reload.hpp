#pragma once

#include "base/files.hpp"
#include "base/process.hpp"
#include "script/problem.hpp"
#include "shell/config.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace minnow::shell {

// Runs "minnow check" on a config, in another process: it needs a few megabytes
// for a moment, and a config that hangs or crashes hurts nothing there.
class Checker {
  public:
    // Nothing if the program could not be started. A config that makes it hang or
    // crash has a problem that says so.
    using Done = std::function<void(std::optional<std::vector<script::Problem>> problems)>;

    // program: Minnow itself. Without one, every config passes.
    Checker(Loop &loop, std::string program) : commands_(loop), program_(std::move(program)) {}
    // Gives up on an earlier check that is still running.
    void check(const ConfigFile &file, Done done);
    void stop() noexcept { process_ = {}; }

    // Even a large config needs well under a second.
    static constexpr auto time_limit = std::chrono::seconds(5);

  private:
    Commands commands_;
    Process process_;
    std::string program_;
};

// Tells when a config should be loaded again.
class ConfigWatcher {
  public:
    ConfigWatcher(Loop &loop, std::function<void()> changed)
        : watcher_(loop), changed_(std::move(changed)) {}

    // Both come before the config is read, so that no change is missed in between.
    // The whole folder counts too, because a file that is missing may be a new one.
    void add_folder(const std::string &folder);
    // Returns whether the file has not been watched so far.
    bool add(const std::string &folder, const std::string &name);
    // The config works, so only the files it has loaded still count.
    void complete(const std::vector<std::string> &files);

  private:
    struct File {
        std::string name;
        FileWatcher::Watch watch;
    };
    FileWatcher watcher_;
    std::function<void()> changed_;
    std::vector<File> files_;
    FileWatcher::Watch folder_;
};

} // namespace minnow::shell
