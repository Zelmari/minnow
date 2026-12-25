#pragma once

#include "base/files.hpp"
#include "base/process.hpp"
#include "script/problem.hpp"
#include "shell/config.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace minnow::shell {

// Runs "minnow check" on a config, in another process: it needs a few megabytes
// for a moment, and a config that hangs or crashes hurts nothing there.
class Checker {
  public:
    // Nothing if the check itself did not work.
    using Done = std::function<void(std::optional<std::vector<script::Problem>> problems)>;

    // program: Minnow itself. Without one, every config passes.
    Checker(Loop &loop, std::string program) : commands_(loop), program_(std::move(program)) {}
    // Gives up on an earlier check that is still running.
    void check(const ConfigFile &file, Done done);
    void stop() noexcept { process_ = {}; }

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

    // files: the names of those that the config has loaded. complete: it worked.
    // If not, the missing file may be a new one, so its whole folder counts.
    void watch(const std::string &folder, const std::vector<std::string> &files, bool complete);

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
