#include "shell/config.hpp"

#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace minnow::shell {

Result<ConfigFile> find_config(const std::string &given) {
    if (given.empty()) {
        const char *config = std::getenv("XDG_CONFIG_HOME");
        const char *home = std::getenv("HOME");
        if (config && *config == '/') {
            return ConfigFile{std::string(config) + "/minnow"};
        }
        if (home && *home == '/') {
            return ConfigFile{std::string(home) + "/.config/minnow"};
        }
        return failure("Could not find the config, because HOME is not set");
    }
    std::string path = given;
    if (!path.starts_with('/')) {
        const std::unique_ptr<char, void (*)(void *)> here(getcwd(nullptr, 0), std::free);
        if (!here) {
            return failure("Could not find " + given + ", because the current folder is gone");
        }
        path = std::string(here.get()) + "/" + path;
    }
    while (path.size() > 1 && path.ends_with('/')) {
        path.pop_back();
    }
    struct stat info{};
    if (stat(path.c_str(), &info) != 0) {
        return system_failure("Could not open " + given, errno);
    }
    if (S_ISDIR(info.st_mode)) {
        return ConfigFile{path};
    }
    const auto slash = path.rfind('/');
    return ConfigFile{slash == 0 ? "/" : path.substr(0, slash), path.substr(slash + 1)};
}

bool exists(const ConfigFile &file) {
    return access(file.path().c_str(), F_OK) == 0;
}

std::string missing_message(const ConfigFile &file) {
    return "There is no config at " + file.path() + ". To start with an empty one, run: minnow init";
}

Config::Config(Screen &screen, Events events)
    : events_(std::move(events)), windows_(screen, [this](const std::string &message) {
          events_.log(script::Engine::Level::warning, message);
      }) {}

Config::~Config() {
    windows_.end();
}

Result<std::unique_ptr<Config>> Config::load(Screen &screen, script::Modules &modules,
                                             const ConfigFile &file, Events events,
                                             Config *previous) {
    std::unique_ptr<Config> config(new Config(screen, std::move(events)));
    auto &self = *config;
    auto engine = script::Engine::create({
        .folder = file.folder,
        .modules = &modules,
        .elements = &screen.toolkit().elements,
        .windows = &self.windows_,
        .reading = self.events_.reading,
        .problem =
            [&self](const script::Problem &problem) {
                if (self.shown_) {
                    self.events_.problem(problem);
                } else {
                    self.problems_.push_back(problem);
                }
            },
        .log = self.events_.log,
        .reload = [&self] { self.plan("minnow.reload()", self.events_.reload); },
        .quit = [&self] { self.plan("minnow.quit()", self.events_.quit); },
    });
    if (!engine) {
        return std::unexpected(std::move(engine.error()));
    }
    self.engine_ = std::move(*engine);
    self.windows_.set_engine(*self.engine_);
    self.usable_ = self.engine_->run_file(file.name);
    if (self.usable_) {
        // The windows are added by effects.
        Reactor::run_effects();
        self.windows_.prepare(previous ? &previous->windows_ : nullptr);
        Reactor::run_effects();
    }
    return config;
}

// While it loads, this would never end, or end the old config in place of the new.
void Config::plan(const char *what, const std::function<void()> &action) const {
    if (shown_) {
        action();
    } else {
        events_.log(script::Engine::Level::warning,
                    std::string(what) + " does nothing while the config is loading");
    }
}

void Config::show(Config *previous) {
    shown_ = true;
    problems_ = {};
    windows_.show(previous ? &previous->windows_ : nullptr);
    if (previous) {
        previous->windows_.end();
        engine_->reset_settings_of(*previous->engine_);
    }
    engine_->collect_garbage();
}

} // namespace minnow::shell
