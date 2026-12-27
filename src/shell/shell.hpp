#pragma once

#include "base/error.hpp"
#include "base/loop.hpp"
#include "desktop/backend.hpp"
#include "script/binding.hpp"
#include "script/problem.hpp"
#include "shell/config.hpp"
#include "shell/control.hpp"
#include "shell/notice.hpp"
#include "shell/reload.hpp"
#include "shell/scene.hpp"
#include "shell/view.hpp"
#include "wayland/connection.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace minnow {
class Settings;
}

namespace minnow::shell {

// Minnow while it runs: the connection to the compositor, what all windows
// share, and the config that is on screen.
class Shell {
  public:
    struct Options {
        ConfigFile config{};
        image::CacheOptions images{};
        // Minnow's own program, which checks a config before a reload.
        std::string program{};
        // Where messages go. Without it, to the standard error output.
        std::function<void(script::Engine::Level, std::string_view)> log{};
    };

    // The config runs once the compositor has told about its monitors.
    static Result<std::unique_ptr<Shell>>
    create(Loop &loop, std::unique_ptr<wayland::Connection> connection, Options options);
    ~Shell();
    Shell(const Shell &) = delete;
    Shell &operator=(const Shell &) = delete;

    // Loads the config again. If the new one has a mistake, the old one stays.
    // done: whether it was fine. While a reload is running, it starts over.
    void reload(std::function<void(bool)> done = {});
    // Answers minnowctl.
    void handle(Control::Request request);

    // Tests provide modules of their own here, before the config runs.
    script::Modules &modules() const noexcept { return *modules_; }
    // Null before the first config has worked.
    Config *config() const noexcept { return config_.get(); }
    // How many attempts to reload have ended.
    int reloads() const noexcept { return reloads_; }
    // What is wrong with the config, as far as the user has been told.
    const std::vector<script::Problem> &problems() const noexcept { return problems_; }

  private:
    Shell(Loop &loop, std::unique_ptr<wayland::Connection> connection, Options options);
    Result<void> start();
    void ready();
    void load();
    desktop::Desktop &desktop();
    // For modules that tell programs about clicks.
    std::function<std::string()> activation_tokens();
    void finish_reload(bool worked);
    void log(script::Engine::Level level, std::string_view text) const;
    void add_problem(const script::Problem &problem);
    void show_problems();
    void show_message(std::string_view title, std::string_view text);
    void describe(yyjson_mut_doc *doc, yyjson_mut_val *result) const;
    static void describe(yyjson_mut_doc *doc, yyjson_mut_val *result, const Windows::Shown &shown);
    std::string problem_text() const;

    Loop &loop_;
    Options options_;
    std::unique_ptr<wayland::Connection> connection_;
    // After the connection, so that windows change before their requests are sent.
    Reactor reactor_;
    // The open windows and the workspaces. Null until a config asks for them.
    std::unique_ptr<desktop::Desktop> desktop_;
    std::unique_ptr<desktop::WaylandBackend> desktop_backend_;
    std::unique_ptr<script::Modules> modules_;
    // What configs have saved. Null until one asks for it.
    Settings *settings_ = nullptr;
    std::unique_ptr<text::Engine> text_;
    std::unique_ptr<Toolkit> toolkit_;
    std::unique_ptr<Screen> screen_;
    std::unique_ptr<Notice> notice_;
    std::unique_ptr<Config> config_;
    std::vector<script::Problem> problems_;
    ConfigWatcher watcher_;
    Checker checker_;
    Loop::Timer reload_;
    Loop::Timer slow_; // says that a check takes long
    int reloads_ = 0;
    std::vector<std::function<void(bool)>> waiting_; // for the end of the reload
    Signal<>::Listener ready_;
    Signal<const Error &>::Listener lost_, problem_;
};

} // namespace minnow::shell
