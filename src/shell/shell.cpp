#include "shell/shell.hpp"

#include "base/errand.hpp"
#include "desktop/clipboard.hpp"
#include "desktop/idle.hpp"
#include "desktop/modules.hpp"
#include "desktop/monitors.hpp"
#include "service/apps_module.hpp"
#include "service/lock_module.hpp"
#include "service/notifications.hpp"
#include "service/process_module.hpp"
#include "service/settings_module.hpp"
#include "service/tray.hpp"

#include <algorithm>
#include <cstdio>
#include <span>
#include <unistd.h>
#include <utility>

namespace minnow::shell {

using Level = script::Engine::Level;
using Severity = script::Problem::Severity;

namespace {

bool broken(std::span<const script::Problem> problems) {
    return std::ranges::contains(problems, Severity::error, &script::Problem::severity);
}

const char *name(script::WindowKind kind) {
    switch (kind) {
    case script::WindowKind::bar:
        return "bar";
    case script::WindowKind::panel:
        return "panel";
    case script::WindowKind::popup:
        return "popup";
    case script::WindowKind::lock_screen:
        return "lock screen";
    case script::WindowKind::window:
    case script::WindowKind::mistakes:
        break;
    }
    return "window";
}

Loop::Clock::duration seconds(double time) {
    return std::chrono::duration_cast<Loop::Clock::duration>(std::chrono::duration<double>(time));
}

void add_text(yyjson_mut_doc *doc, yyjson_mut_val *object, const char *key, std::string_view text) {
    yyjson_mut_obj_add_strncpy(doc, object, key, text.data(), text.size());
}

} // namespace

Shell::Shell(Loop &loop, std::unique_ptr<wayland::Connection> connection, Options options)
    : loop_(loop), options_(std::move(options)), connection_(std::move(connection)), reactor_(loop),
      watcher_(loop, [this] { reload(); }), checker_(loop, options_.program),
      reload_(loop, [this] { reload(); }), config_reload_(loop, [this] { check(); }),
      slow_(loop,
            [this] {
                log(Level::warning, "Checking the config takes longer than usual");
                show_message({.kind = script::Message::Kind::slow,
                              .title = "Checking the config",
                              .text =
                                  "This takes longer than usual. Until it is done, Minnow goes on "
                                  "with the old one."});
            }),
      tell_(loop, [this] { show_problems(); }), end_(loop, [this] { close_message(); }) {}

Result<std::unique_ptr<Shell>>
Shell::create(Loop &loop, std::unique_ptr<wayland::Connection> connection, Options options) {
    std::unique_ptr<Shell> shell(new Shell(loop, std::move(connection), std::move(options)));
    if (auto started = shell->start(); !started) {
        return std::unexpected(std::move(started.error()));
    }
    return shell;
}

Shell::~Shell() {
    notices_.clear(); // their content belongs to the config
    config_.reset();
    Reactor::stop_unused_services();
}

Result<void> Shell::start() {
    auto text = text::Engine::create();
    if (!text) {
        return std::unexpected(std::move(text.error()));
    }
    text_ = std::move(*text);
    // Modules that need more than the loop. They are created when a config
    // requires them for the first time, and stay for the next one.
    modules_ = std::make_unique<script::Modules>(loop_);
    modules_->provide(script::Windows_type, [this] { return desktop::make_windows(desktop()); });
    modules_->provide(script::Workspaces_type,
                      [this] { return desktop::make_workspaces(desktop()); });
    modules_->provide(script::Clipboard_type,
                      [this] { return std::make_unique<desktop::ClipboardHistory>(*connection_); });
    modules_->provide(script::Idle_type,
                      [this] { return std::make_unique<desktop::IdleModule>(*connection_); });
    modules_->provide(script::Monitors_type, [this] {
        return std::make_unique<desktop::MonitorsModule>(
            *connection_, [this](const Error &error) { log(Level::warning, error.message); });
    });
    modules_->provide(script::Lock_type, [this] {
        // Next to the config that is running, which need not be the usual one.
        const auto usual = find_config("");
        const auto &folder = options_.config.folder;
        return make_lock_module(
            loop_,
            {.program = options_.lock_program,
             .config = usual && usual->folder == folder ? "" : folder + "/lock.lua",
             .supported = [this] { return connection_->supports(wayland::Protocol::session_lock); },
             .problem = [this](std::string_view text) { log(Level::error, text); }});
    });
    // These tell programs about clicks. The token has to be asked for with the
    // click, which may be what uses such a module for the first time.
    const auto prepare_tokens = [this] { screen_->activation().enable(); };
    const auto token = [this] { return screen_->activation().take(); };
    modules_->provide(
        script::Tray_type,
        [this, token] {
            auto tray = api::Tray::create(loop_);
            static_cast<Tray &>(*tray).activation_token = token;
            return tray;
        },
        prepare_tokens);
    modules_->provide(
        script::Notifications_type,
        [this, token] {
            auto notifications = api::Notifications::create(loop_);
            static_cast<Notifications &>(*notifications).activation_token = token;
            return notifications;
        },
        prepare_tokens);
    modules_->provide(
        script::Apps_type,
        [this, token] {
            auto apps = api::Apps::create(loop_);
            static_cast<AppsModule &>(*apps).activation_token = token;
            return apps;
        },
        prepare_tokens);
    modules_->provide(
        script::Process_type, [this, token] { return make_process_module(loop_, token); },
        prepare_tokens);
    modules_->provide(script::Settings_type, [this] {
        auto module = std::make_unique<SettingsModule>(loop_);
        settings_ = &module->file();
        // The config may have taken a default for something that is there.
        settings_->on_late = [this] { reload_.start({}); };
        return module;
    });
    toolkit_ = std::make_unique<Toolkit>(
        loop_, *text_, options_.images,
        [this](const std::string &message) { log(Level::warning, message); });
    toolkit_->pictures.cache().set_icon_theme(icon_theme());
    toolkit_->pictures.set_folder(options_.config.folder);
    screen_ = std::make_unique<Screen>(*toolkit_, *connection_, options_.gpu);
    text_->on_outdated(loop_, [this] {
        toolkit_->elements.fonts_changed();
        screen_->tidy_later();
    });
    problem_ = connection_->on_problem.listen(
        [this](const Error &error) { log(Level::warning, error.message); });
    lost_ = connection_->on_lost.listen([this](const Error &error) {
        log(Level::error, error.message);
        loop_.quit(1);
    });
    if (connection_->ready()) {
        ready();
    } else {
        ready_ = connection_->on_ready.listen([this] { ready(); });
    }
    return {};
}

desktop::Desktop &Shell::desktop() {
    if (!desktop_) {
        desktop_ = std::make_unique<desktop::Desktop>(loop_);
        desktop_backend_ = std::make_unique<desktop::WaylandBackend>(*desktop_, *connection_);
        picture_wanted_ = desktop_->on_picture_wanted.listen(
            [this](const std::string &window) { toolkit_->pictures.take_window(window); });
    }
    return *desktop_;
}

void Shell::ready() {
    toolkit_->elements.set_live_windows(desktop::can_show_windows(*connection_));
    toolkit_->pictures.set_connection(*connection_);
    if (!connection_->supports(wayland::Protocol::layer_shell)) {
        log(Level::warning, "This compositor has no support for bars and panels "
                            "(wlr-layer-shell). Only normal windows can be shown");
    }
    desktop::MonitorsModule::wake_after_crash(*connection_);
    // Nothing can break yet, so it need not be checked first.
    load();
}

void Shell::reload(std::function<void(bool)> done) {
    if (done) {
        waiting_.push_back(std::move(done));
    }
    asked_by_user_ = true;
    retries_ = 0;
    if (const double time = message_options().check_time; time > 0) {
        slow_.start(seconds(time));
    } else {
        slow_.stop();
    }
    check();
}

void Shell::check() {
    watcher_.add_folder(options_.config.folder);
    checking_ = true;
    checker_.check(options_.config, [this](const auto &problems) {
        checking_ = false;
        slow_.stop();
        if (!problems) {
            log(Level::warning, "The config could not be checked before the reload");
        }
        if (!problems || !broken(*problems)) {
            load();
            return;
        }
        // A mistake may be in a file that the config has not loaded so far. That one
        // may have changed since it was checked.
        bool added = false;
        for (const auto &problem : *problems) {
            added |= !problem.file.empty() && watcher_.add(options_.config.folder, problem.file);
        }
        if (added) {
            check();
            return;
        }
        if (replace_problems(*problems)) {
            show_problems();
        }
        finish_reload(false);
        if (std::exchange(asked_again_, false)) {
            plan_reload();
        }
    });
}

void Shell::load() {
    config_reload_.stop(); // this is what it was for
    asked_again_ = false;
    watcher_.add_folder(options_.config.folder);
    const auto patience = std::exchange(drive_patience, config_ ? drive_patience : disk_patience);
    auto missed = settings_ ? settings_->start_again() : Settings::Missed();
    auto loaded = Config::load(
        *screen_, *modules_, options_.config,
        {
            .reading =
                [this](const std::string &name) { watcher_.add(options_.config.folder, name); },
            .problem =
                [this](const script::Problem &problem) {
                    // The content of the message can cause it, and saying it again would
                    // make that content again.
                    const bool added = add_problem(problem);
                    // This can come from anywhere in Lua, but the message uses Lua too.
                    if (!telling_ && (added || !message_shown_)) {
                        tell_.start({});
                    }
                },
            .log = [this](Level level, std::string_view text) { log(level, text); },
            // They come from inside of the config, which must not end there.
            .reload = [this] { plan_reload(); },
            .quit = [this] { loop_.quit(); },
        },
        config_.get());
    drive_patience = patience;
    const auto keep_old = [&] {
        if (settings_ && config_) {
            settings_->go_on(std::move(missed));
        }
    };
    const auto could_not_save = [&] {
        if (settings_) {
            settings_->failed_to_start();
        }
    };
    if (!loaded) {
        log(Level::error, loaded.error().message);
        keep_old();
        could_not_save();
        if (asked_by_user_ && !message_shown_) {
            show_problems();
        }
        finish_reload(false);
        return;
    }
    auto next = std::move(*loaded);
    const bool fine = !broken(next->problems());
    const auto files = next->engine().files();
    // At the start, a config with a small mistake is better than none.
    const bool use = config_ ? fine : next->usable();
    if (use) {
        failure_.clear(); // the message looks as the new one wants
    }
    const bool news = replace_problems(next->problems());
    if (use) {
        screen_->retry_gpu();
        next->show(config_.get());
        for (const auto &notice : notices_) {
            notice->forget_config();
        }
        config_ = std::move(next);
        own_message_ = true;
    } else {
        keep_old();
    }
    if (fine) {
        watcher_.complete(files);
    } else {
        could_not_save();
    }
    if (news) {
        show_problems();
    }
    finish_reload(fine);
}

// While something is wrong, the message about it can be what asks, or a timer that
// its content has started. So each of these reloads waits longer than the one before.
void Shell::plan_reload() {
    if (running_command_ || (config_ && config_->engine().elements()->in_handler())) {
        reload_.start({});
        return;
    }
    if (config_reload_.running()) {
        return;
    }
    // A check that starts anew each time would never end if the config asks often.
    // What is loaded after it is new enough, but its mistakes may be old.
    if (checking_) {
        asked_again_ = true;
        return;
    }
    if (failure_.empty() && !message_shown_ && !telling_) {
        retries_ = 0;
        config_reload_.start({});
        return;
    }
    constexpr int most_doublings = 6;
    config_reload_.start(std::chrono::seconds(1 << std::min(retries_++, most_doublings)));
}

void Shell::finish_reload(bool worked) {
    ++reloads_;
    asked_by_user_ = false;
    screen_->tidy_later(std::chrono::seconds(1)); // loading leaves the most behind
    for (const auto &done : std::exchange(waiting_, {})) {
        done(worked);
    }
}

void Shell::log(Level level, std::string_view text) const {
    if (options_.log) {
        options_.log(level, text);
        return;
    }
    const char *word = level == Level::error     ? "error: "
                       : level == Level::warning ? "warning: "
                                                 : "";
    std::fprintf(stderr, "minnow: %s%.*s\n", word, static_cast<int>(text.size()), text.data());
}

// If the config asks again and again, mistakes that are known are not shown again,
// also when the user has closed the message.
bool Shell::replace_problems(std::span<const script::Problem> problems) {
    std::string failure;
    if (broken(problems)) {
        for (const auto &problem : problems) {
            failure += problem.text() + "\n";
        }
    }
    const bool known =
        !failure.empty() && failure == failure_ && (message_shown_ || !asked_by_user_);
    failure_ = std::move(failure);
    if (known) {
        retries_ = 0; // nobody makes the message, so nothing in there can ask again
    } else {
        problems_.clear();
    }
    for (const auto &problem : problems) {
        add_problem(problem);
    }
    return !known;
}

bool Shell::add_problem(const script::Problem &problem) {
    const auto text = problem.text();
    log(Level::info, text);
    ++problem_count_;
    constexpr std::size_t most = 50;
    if (problems_.size() == most ||
        std::ranges::contains(problems_, text, &script::Problem::text)) {
        return false;
    }
    problems_.push_back(problem);
    return true;
}

std::string Shell::problem_text() const {
    std::string text;
    for (const auto &problem : problems_) {
        text += (text.empty() ? "" : "\n") + problem.text();
    }
    return text;
}

script::Message Shell::mistakes() const {
    script::Message message{.title = "The config has a mistake"};
    std::ranges::copy_if(problems_, std::back_inserter(message.mistakes),
                         [](const auto &problem) { return problem.severity == Severity::error; });
    if (!message.mistakes.empty()) {
        message.text = message.mistakes.front().text();
    }
    if (const auto count = message.mistakes.size(); count > 1) {
        message.text += "\n\nand " + std::to_string(count - 1) + " more";
    }
    return message;
}

void Shell::show_problems() {
    tell_.stop();
    if (auto message = mistakes(); message.mistakes.empty()) {
        close_message();
    } else {
        show_message(std::move(message));
    }
}

api::MistakesOptions Shell::message_options() {
    const bool before = std::exchange(telling_, true);
    auto options = script::Window::defaults(config_ ? config_->engine().elements() : nullptr,
                                            script::WindowKind::mistakes);
    telling_ = before;
    return std::get<api::MistakesOptions>(std::move(options));
}

void Shell::show_message(script::Message message) {
    const auto options = message_options();
    if (!options.visible) {
        close_message();
        return;
    }
    if (!fill_message(message, options, own_message_)) {
        own_message_ = false;
        // Also says what is wrong with the content.
        if (message.kind == script::Message::Kind::mistakes) {
            message = mistakes();
        }
        fill_message(message, options, false);
    }
    message_shown_ = message.kind == script::Message::Kind::mistakes && !notices_.empty();
    if (options.timeout > 0) {
        end_.start(seconds(options.timeout));
    } else {
        end_.stop();
    }
}

bool Shell::fill_message(const script::Message &message, const api::MistakesOptions &options,
                         bool own_content) {
    auto monitors = chosen_monitors(*connection_, options.monitor);
    if (monitors.empty()) {
        monitors.emplace_back();
    }
    for (std::size_t i = notices_.size(); i-- > 0;) {
        if (!std::ranges::contains(monitors, notices_[i]->wanted_monitor())) {
            notices_[i]->hide();
            screen_->retire(std::move(notices_[i]));
            notices_.erase(notices_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    const auto known = problem_count_;
    telling_ = true;
    for (const auto &monitor : monitors) {
        auto found = std::ranges::find(notices_, monitor, &Notice::wanted_monitor);
        if (found == notices_.end()) {
            notices_.push_back(std::make_unique<Notice>(
                *screen_, monitor,
                Notice::Events{.clicked = [this] { close_message(); },
                               .gone =
                                   [this](Notice &gone) {
                                       const auto place = std::ranges::find(
                                           notices_, &gone, &std::unique_ptr<Notice>::get);
                                       screen_->retire(std::move(*place));
                                       notices_.erase(place);
                                       message_shown_ = message_shown_ && !notices_.empty();
                                   }}));
            found = std::prev(notices_.end());
        }
        (*found)->set(message, options, config_ ? &config_->engine() : nullptr, own_content);
    }
    Reactor::run_effects();
    telling_ = false;
    if (own_content && problem_count_ != known) {
        return false;
    }
    for (std::size_t i = notices_.size(); i-- > 0;) {
        if (!notices_[i]->show()) {
            screen_->retire(std::move(notices_[i]));
            notices_.erase(notices_.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            notices_[i]->rearrange();
        }
    }
    return true;
}

void Shell::close_message() {
    end_.stop();
    message_shown_ = false;
    std::vector<Notice *> all;
    std::ranges::transform(notices_, std::back_inserter(all), &std::unique_ptr<Notice>::get);
    for (auto *notice : all) {
        notice->close(); // calls gone(), at once or when it has faded out
    }
}

void Shell::handle(Control::Request request) {
    const auto method = request.method();
    if (method == "reload") {
        // Shared, because std::function wants to be copied.
        auto waiting = std::make_shared<Control::Request>(std::move(request));
        reload([this, waiting](bool worked) {
            if (worked) {
                waiting->answer([this](yyjson_mut_doc *doc, yyjson_mut_val *result) {
                    add_text(doc, result, "problems", problem_text());
                });
            } else {
                waiting->refuse("broken-config", problem_text());
            }
        });
    } else if (method == "quit") {
        request.answer();
        loop_.quit();
    } else if (method == "status") {
        request.answer(
            [this](yyjson_mut_doc *doc, yyjson_mut_val *result) { describe(doc, result); });
    } else if (method == "tree") {
        const std::string id(ctl::text_of(yyjson_obj_get(request.params(), "window")));
        const auto shown = config_ ? config_->windows().shown() : std::vector<Windows::Shown>{};
        if (!id.empty() && !std::ranges::contains(
                               shown, id, [](const auto &entry) { return entry.window.id(); })) {
            request.refuse("unknown-window", "No window with the id '" + id + "' is on screen");
            return;
        }
        request.answer([&](yyjson_mut_doc *doc, yyjson_mut_val *result) {
            auto *windows = yyjson_mut_obj_add_arr(doc, result, "windows");
            for (const auto &entry : shown) {
                if (id.empty() || entry.window.id() == id) {
                    auto *window = yyjson_mut_arr_add_obj(doc, windows);
                    describe(doc, window, entry);
                    const auto tree = entry.view.scene()->tree().dump();
                    yyjson_mut_obj_add_val(doc, window, "elements",
                                           yyjson_mut_rawncpy(doc, tree.data(), tree.size()));
                }
            }
        });
    } else if (method == "call") {
        if (!config_) {
            request.refuse("no-config", "The config is broken, so it has no commands");
            return;
        }
        const std::string name(ctl::text_of(yyjson_obj_get(request.params(), "name")));
        std::vector<std::string> arguments;
        std::size_t index = 0, count = 0;
        yyjson_val *argument = nullptr;
        yyjson_arr_foreach(yyjson_obj_get(request.params(), "arguments"), index, count, argument) {
            arguments.emplace_back(ctl::text_of(argument));
        }
        running_command_ = true;
        const auto answer = config_->engine().run_command(name, arguments);
        running_command_ = false;
        if (!answer) {
            request.refuse("failed", answer.error().message);
            return;
        }
        request.answer([&](yyjson_mut_doc *doc, yyjson_mut_val *result) {
            add_text(doc, result, "text", *answer);
        });
    } else {
        request.refuse("unknown-method", "There is no method '" + std::string(method) + "'");
    }
}

void Shell::describe(yyjson_mut_doc *doc, yyjson_mut_val *result) const {
    yyjson_mut_obj_add_int(doc, result, "pid", getpid());
    add_text(doc, result, "config", options_.config.path());
    yyjson_mut_obj_add_bool(doc, result, "loaded", config_ != nullptr);
    auto *problems = yyjson_mut_obj_add_arr(doc, result, "problems");
    for (const auto &problem : problems_) {
        const auto text = problem.text();
        yyjson_mut_arr_add_strncpy(doc, problems, text.data(), text.size());
    }
    auto *commands = yyjson_mut_obj_add_arr(doc, result, "commands");
    auto *windows = yyjson_mut_obj_add_arr(doc, result, "windows");
    describe_gpu(doc, yyjson_mut_obj_add_obj(doc, result, "gpu"));
    if (!config_) {
        return;
    }
    for (const auto &command : config_->engine().command_names()) {
        yyjson_mut_arr_add_strncpy(doc, commands, command.data(), command.size());
    }
    for (const auto &entry : config_->windows().shown()) {
        describe(doc, yyjson_mut_arr_add_obj(doc, windows), entry);
    }
    yyjson_mut_obj_add_uint(doc, result, "lua_bytes", config_->engine().memory());
}

void Shell::describe_gpu(yyjson_mut_doc *doc, yyjson_mut_val *result) const {
    const auto *graphics = screen_->graphics();
    yyjson_mut_obj_add_bool(doc, result, "loaded", graphics && graphics->loaded());
    if (graphics && !graphics->problem().empty()) {
        add_text(doc, result, "problem", graphics->problem());
    }
    // What is on the screen now. The driver may only be there because of the past.
    std::vector<gpu::Reason> reasons;
    for (const auto *view : screen_->views()) {
        for (auto &reason : view->scene()->tree().gpu_reasons()) {
            if (!std::ranges::contains(reasons, reason)) {
                reasons.push_back(std::move(reason));
            }
        }
    }
    auto *list = yyjson_mut_obj_add_arr(doc, result, "reasons");
    for (const auto &reason : reasons) {
        auto *entry = yyjson_mut_arr_add_obj(doc, list);
        add_text(doc, entry, "need", gpu::describe(reason.feature));
        add_text(doc, entry, "place", reason.place);
    }
}

void Shell::describe(yyjson_mut_doc *doc, yyjson_mut_val *result, const Windows::Shown &shown) {
    const auto &window = shown.view.window();
    add_text(doc, result, "id", shown.window.id());
    yyjson_mut_obj_add_str(doc, result, "kind", name(shown.window.kind()));
    add_text(doc, result, "monitor", shown.view.monitor());
    yyjson_mut_obj_add_int(doc, result, "width", window.content_size().width);
    yyjson_mut_obj_add_int(doc, result, "height", window.content_size().height);
    yyjson_mut_obj_add_real(doc, result, "scale", window.scale());
}

} // namespace minnow::shell
