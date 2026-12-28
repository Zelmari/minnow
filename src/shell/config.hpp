#pragma once

#include "base/error.hpp"
#include "script/engine.hpp"
#include "shell/windows.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace minnow::shell {

// The file that Minnow runs. Other files of the config are next to it.
struct ConfigFile {
    std::string folder; // a full path
    std::string name = "init.lua";
    std::string path() const { return folder + "/" + name; }
};

// Where the config is: at `given`, which is a file or a folder with an init.lua,
// or without that at $XDG_CONFIG_HOME/minnow/init.lua. It need not exist.
Result<ConfigFile> find_config(const std::string &given);
// Whether there is something at this place.
bool exists(const ConfigFile &file);
// What to tell someone who has none.
std::string missing_message(const ConfigFile &file);

// A config with its Lua state and its windows.
class Config {
  public:
    struct Events {
        // It is about to read this file, which should be watched from now on.
        std::function<void(const std::string &name)> reading;
        // Something is wrong with the config. While it is loading, its problems
        // are collected instead.
        std::function<void(const script::Problem &)> problem;
        std::function<void(script::Engine::Level, std::string_view)> log;
        std::function<void()> reload, quit;
    };

    // Runs a config and makes the content of its windows, but shows nothing yet.
    // previous: the one that it will replace.
    static Result<std::unique_ptr<Config>> load(Screen &screen, script::Modules &modules,
                                                const ConfigFile &file, Events events,
                                                Config *previous);
    ~Config();
    Config(const Config &) = delete;
    Config &operator=(const Config &) = delete;

    // The file could be read and ran to its end.
    bool usable() const noexcept { return usable_; }
    // What went wrong so far. Empty after show().
    const std::vector<script::Problem> &problems() const noexcept { return problems_; }
    // Puts its windows on the screen, and those of the previous one away.
    void show(Config *previous);

    script::Engine &engine() noexcept { return *engine_; }
    const Windows &windows() const noexcept { return windows_; }

  private:
    Config(Screen &screen, Events events);
    void plan(const char *what, const std::function<void()> &action) const;

    Events events_;
    std::vector<script::Problem> problems_;
    Windows windows_;
    std::unique_ptr<script::Engine> engine_; // goes before the windows
    bool usable_ = false;
    bool shown_ = false;
};

} // namespace minnow::shell
