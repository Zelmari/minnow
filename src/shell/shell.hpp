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
#include <span>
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
        gpu::Gpu::Options gpu{};
        // Minnow's own program, which checks a config before a reload.
        std::string program{};
        // minnow-lock.
        std::string lock_program{};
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
    const Screen &screen() const noexcept { return *screen_; }
    // Null before the first config has worked.
    Config *config() const noexcept { return config_.get(); }
    // The compositor is gone or has thrown Minnow out, which has ended the loop.
    bool lost() const noexcept { return !connection_->display(); }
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
    void check();
    // The config wants a reload.
    void plan_reload();
    void finish_reload(bool worked);
    void log(script::Engine::Level level, std::string_view text) const;
    // Returns false if it is known already, or if there are too many.
    bool add_problem(const script::Problem &problem);
    // For the result of a reload. Returns false if the user need not be told.
    bool replace_problems(std::span<const script::Problem> problems);
    void show_problems();
    api::MistakesOptions message_options();
    void show_message(script::Message message);
    void close_message();
    // Shows it on every monitor that the config wants. Returns false if something
    // went wrong with the content that the config has for it.
    bool fill_message(const script::Message &message, const api::MistakesOptions &options,
                      bool own_content);
    script::Message mistakes() const;
    void describe(yyjson_mut_doc *doc, yyjson_mut_val *result) const;
    void describe_gpu(yyjson_mut_doc *doc, yyjson_mut_val *result) const;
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
    Signal<const std::string &>::Listener picture_wanted_;
    std::unique_ptr<script::Modules> modules_;
    // What configs have saved. Null until one asks for it.
    Settings *settings_ = nullptr;
    std::unique_ptr<text::Engine> text_;
    std::unique_ptr<Toolkit> toolkit_;
    std::unique_ptr<Screen> screen_;
    std::vector<std::unique_ptr<Notice>> notices_; // one for each monitor
    std::unique_ptr<Config> config_;
    std::vector<script::Problem> problems_;
    std::size_t problem_count_ = 0; // of all time
    ConfigWatcher watcher_;
    Checker checker_;
    Loop::Timer reload_;        // asked for by a handler or a command of the config
    Loop::Timer config_reload_; // asked for by the config in any other way
    Loop::Timer slow_;          // says that a check takes long
    Loop::Timer tell_;          // shows mistakes, once the code that made one has ended
    Loop::Timer end_;           // takes the message away
    bool telling_ = false;
    bool message_shown_ = false;   // about mistakes, and not about to go
    bool asked_by_user_ = true;    // the reload that is running
    bool checking_ = false;        // the config, before a reload
    bool asked_again_ = false;     // by the config, during the check
    bool running_command_ = false; // of the config, for minnowctl
    bool own_message_ = true;      // false once the content of the config has failed
    int reloads_ = 0;
    int retries_ = 0;     // reloads the config asked for while something was wrong
    std::string failure_; // what was wrong at the last reload, empty if it worked
    std::vector<std::function<void(bool)>> waiting_; // for the end of the reload
    Signal<>::Listener ready_;
    Signal<const Error &>::Listener lost_, problem_;
};

} // namespace minnow::shell
