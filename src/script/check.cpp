#include "script/check.hpp"
#include "base/pidfd.hpp"

#include "base/fd.hpp"
#include "script/element.hpp"
#include "script/types.hpp"
#include "script/watchdog.hpp"
#include "script/window.hpp"
#include "text/unicode.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <memory>
#include <new>
#include <poll.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <tuple>
#include <utility>

namespace minnow::script {
namespace {

// How long all of a check may take, in processor time. Before a reload, Minnow
// waits for the result, but not for more than five seconds.
constexpr std::chrono::seconds most_time(3);

// What a process that checks a config leaves behind for the one that waits for it,
// however it ends.
struct Trail {
    std::atomic<bool> done, out_of_memory;
    std::atomic<int> line;
    std::array<char, 256> file;

    void note(std::string_view name, int number) noexcept {
        file[name.copy(file.data(), file.size() - 1)] = '\0';
        line = number;
    }
};
Trail *trail = nullptr; // null if this process has none

// Text without fonts: every line is as wide as its letters roughly are.
class PlainLayout final : public text::Layout {
  public:
    PlainLayout(std::string_view text, const text::Style &style)
        : width_(static_cast<float>(std::min<std::size_t>(text.size(), 1000)) * style.size / 2),
          height_(style.size * 1.25F), size_(text.size()) {}
    float width() const noexcept override { return width_; }
    float height() const noexcept override { return height_; }
    float baseline() const noexcept override { return height_ * 0.8F; }
    int lines() const noexcept override { return 1; }
    bool shortened() const noexcept override { return false; }
    void draw(paint::Canvas & /*canvas*/, paint::Point /*top_left*/,
              paint::Color /*color*/) override {}
    int span_at(paint::Point /*point*/) const noexcept override { return -1; }
    std::size_t offset_at(paint::Point /*point*/) const override { return 0; }
    paint::Rect caret(std::size_t /*offset*/) const override { return {0, 0, 0, height_}; }
    std::vector<paint::Rect> selection(std::size_t /*begin*/, std::size_t /*end*/) const override {
        return {};
    }
    std::size_t moved(std::size_t offset, Move /*move*/) const override {
        return std::min(offset, size_);
    }

  private:
    float width_, height_;
    std::size_t size_;
};

class PlainText final : public text::Engine {
  public:
    std::unique_ptr<text::Layout> layout(std::string_view text, const text::Style &style,
                                         const text::Options & /*options*/,
                                         std::span<const text::Span> /*spans*/) override {
        return std::make_unique<PlainLayout>(text, style);
    }
    void shrink() noexcept override {}
    void fonts_changed() override {}
};

int push_sample_monitor(lua_State *state) {
    if (monitor_type) {
        push_sample_object(state, *monitor_type, 0);
        return 1;
    }
    lua_createtable(state, 0, 4);
    push(state, std::string_view("DP-1"));
    lua_setfield(state, -2, "name");
    lua_pushinteger(state, 1920);
    lua_setfield(state, -2, "width");
    lua_pushinteger(state, 1080);
    lua_setfield(state, -2, "height");
    lua_pushinteger(state, 1);
    lua_setfield(state, -2, "scale");
    return 1;
}

// Whether an error can come from a value that is not there yet, which is nil or
// false until then. Lua tells it by the type, and the config in its own words. What
// Minnow or Lua say about anything else is a mistake whatever the values are.
bool may_lack_a_value(const Problem &problem) {
    const auto has = [&](std::string_view text) { return problem.message.contains(text); };
    constexpr std::array signs{"nil value",    "got nil",     "got no value",    "nil with",
                               "with nil",     "got false",   "boolean value",   "boolean with",
                               "with boolean", " is missing", "returned nothing"};
    constexpr std::array words_of_lua{"attempt to ",
                                      "bad argument ",
                                      "bad 'for' ",
                                      "invalid capture index ",
                                      "invalid conversion ",
                                      "invalid pattern capture",
                                      "invalid use of '%' ",
                                      "malformed pattern ",
                                      "missing '[' after '%f'",
                                      "pattern too complex",
                                      "unfinished capture",
                                      "this ran for ",
                                      "this function keeps "};
    return std::ranges::any_of(signs, has) ||
           (problem.raised && std::ranges::none_of(words_of_lua, [&](std::string_view text) {
                return problem.message.starts_with(text);
            }));
}

// Fills every window once, without a screen.
class Rehearsal final : public WindowHost {
  public:
    using Missing = Engine::Options::Missing;

    // What the config is for. A lock screen is shown by another program, which has
    // fewer modules and no other windows.
    enum class Use : std::uint8_t { shell, lock_screen, unknown };

    // skip: windows that have been tried while they were open. If something that is
    // missing now keeps them closed, nobody sees their content.
    Rehearsal(Modules &modules, const std::string &folder, std::span<const SourceFile> files,
              Missing missing, std::chrono::nanoseconds end, std::vector<std::string> skip, Use use)
        : end_(end), skip_(std::move(skip)), use_(use) {
        auto engine = Engine::create({
            .folder = folder,
            .modules = &modules,
            .elements = &context_,
            .windows = this,
            .simulate = true,
            .rehearse = true,
            .missing = missing,
            .problem = [this](Problem problem) { add(std::move(problem)); },
            .log = [this](Engine::Level, std::string_view text) { print(text); },
        });
        if (!engine) {
            result.problems.push_back({.message = engine.error().message});
            return;
        }
        engine_ = std::move(*engine);
        for (const auto &file : files) {
            engine_->add_text(file.text, file.name);
        }
    }
    ~Rehearsal() override {
        filled_.clear();
        engine_.reset();
        Reactor::run_effects();
    }
    Rehearsal(const Rehearsal &) = delete;
    Rehearsal &operator=(const Rehearsal &) = delete;

    void run(const std::string &file) {
        if (!engine_ || !engine_->run_file(file)) {
            return;
        }
        if (use_ == Use::lock_screen) {
            Reactor::run_effects(); // adds the windows
            if (!has_lock_screen) {
                add({.file = file, .message = lock_screen_missing});
            }
        }
        run_handlers();
        // No handler has opened these.
        while (!closed_.empty() && !too_long()) {
            try_closed(*closed_.front());
        }
        result.elements = static_cast<int>(context_.node_count());
        if (auto *elements = engine_->elements(); elements->settings_for_gpu().enabled) {
            result.gpu = std::move(elements->gpu_reasons);
        }
        if (too_long()) {
            result.problems.push_back(
                {.severity = Problem::Severity::warning,
                 .file = file,
                 .message = "this config needs so much time that the check stopped after " +
                            std::to_string(most_time.count()) +
                            " seconds, so there may be mistakes that it did not find"});
        } else if (!excused_) {
            check_popups(); // all elements have been made
        }
    }

    void added(Window &window) override {
        const Untracked untracked;
        const bool lock_screen = window.kind() == WindowKind::lock_screen;
        const bool another = std::exchange(has_lock_screen, has_lock_screen || lock_screen);
        if (use_ == Use::lock_screen && (another || !lock_screen)) {
            window.complain(lock_screen ? lock_screen_twice : lock_screen_only, {});
            return;
        }
        if (use_ == Use::shell && lock_screen) {
            window.complain(lock_screen_elsewhere, {});
            return;
        }
        (window.is_open() ? waiting_ : closed_).push_back(&window);
    }
    void changed(Window &window) override {
        const Untracked untracked;
        if (window.is_open() && std::erase(closed_, &window) != 0) {
            waiting_.push_back(&window);
        }
    }
    void removed(Window &window) noexcept override {
        std::erase(waiting_, &window);
        std::erase(closed_, &window);
        tried_ = tried_ == &window ? nullptr : tried_;
        std::erase_if(filled_, [&](const auto &entry) { return &entry->window == &window; });
    }

    Check result;
    std::vector<std::string> opened; // the ids of windows
    bool has_lock_screen = false;

  private:
    struct Filled final : ui::Host {
        Filled(ui::Context &context, Window &described) : window(described), tree(context, *this) {
            tree.resize(1920, 1080, 1);
            tree.show();
            content = window.fill(tree.root(), push_sample_monitor);
        }
        void request_frame() override {}
        void wake_at(std::optional<ui::Time> /*time*/) override {}
        bool handle(ui::Node & /*node*/, std::uint32_t /*callback*/,
                    const ui::Event & /*event*/) override {
            return true;
        }
        Window &window;
        ui::Tree tree;
        std::unique_ptr<Content> content;
    };

    bool too_long() const noexcept { return watchdog::processor_time() > end_; }
    void run_handlers() {
        // They may add windows, elements and more handlers.
        constexpr int max_rounds = 4;
        fill_windows();
        for (int round = 0; round < max_rounds && !too_long(); ++round) {
            for (const auto &callback : engine_->take_rehearsals()) {
                if (too_long()) {
                    break;
                }
                callback();
                fill_windows();
            }
        }
    }
    // Those that are open. A handler may have opened one after it has set what the
    // content needs, and the next handler may close it again.
    void fill_windows() {
        Reactor::run_effects();
        while (!waiting_.empty() && !too_long()) {
            auto &window = *waiting_.front();
            waiting_.erase(waiting_.begin());
            opened.push_back(window.id());
            fill(window);
        }
    }
    void fill(Window &window) {
        if (trail) {
            const auto [file, line] = window.place();
            trail->note(engine_->file_name(file), static_cast<int>(line));
        }
        ++result.windows;
        filled_.push_back(std::make_unique<Filled>(context_, window));
        Reactor::run_effects();
    }
    void try_closed(Window &window) {
        closed_.erase(closed_.begin());
        if (std::ranges::contains(skip_, window.id())) {
            return;
        }
        tried_ = &window;
        window.try_options();
        if (tried_) {
            fill(window);
        }
        run_handlers();
        tried_ = nullptr;
    }
    // Handlers may set what the content needs just before they open the window, and
    // nobody knows which values that are. A config that works must not be refused.
    void add(Problem problem) {
        if (tried_ && problem.severity == Problem::Severity::error && may_lack_a_value(problem)) {
            excused_ = true;
            problem.severity = Problem::Severity::warning;
            problem.message +=
                (problem.message.ends_with('?') ? " The window '" : ". The window '") +
                tried_->id() +
                "' was closed here. If this cannot happen while it is open, all is "
                "well";
        }
        result.problems.push_back(std::move(problem));
    }
    void check_popups() {
        const auto &known = engine_->elements()->seen_ids;
        for (auto *window : engine_->elements()->windows) {
            const auto *popup = std::get_if<api::PopupOptions>(&window->options());
            if (popup && !popup->attach_to.empty() && !window->moves() &&
                !std::ranges::contains(known, popup->attach_to)) {
                window->complain("no element has the id '" + popup->attach_to + "'", "attach_to");
            }
        }
    }
    void print(std::string_view text) {
        constexpr std::size_t longest = 100'000;
        if (result.output.size() < longest) {
            result.output += text;
            result.output += '\n';
        }
    }

    std::chrono::nanoseconds end_;
    PlainText text_;
    ui::Context context_{text_};
    std::unique_ptr<Engine> engine_;
    std::vector<Window *> waiting_; // to be filled, because they are open
    std::vector<Window *> closed_;
    std::vector<std::string> skip_;
    Use use_;
    Window *tried_ = nullptr; // although it is closed
    bool excused_ = false;    // something failed in one of these, perhaps for no reason
    std::vector<std::unique_ptr<Filled>> filled_;
};

Check check(Loop &loop, const std::string &folder, const std::string &file,
            std::span<const SourceFile> files, std::span<const Type *const> extra,
            Rehearsal::Use use) {
    using Use = Rehearsal::Use;
    Modules for_shell(loop, extra), for_lock_screen(loop, {.types = lock_screen_modules});
    const auto end = watchdog::processor_time() + most_time;
    std::vector<std::string> opened;
    bool found_lock_screen = false;
    const auto run = [&](Rehearsal::Missing missing) {
        Rehearsal rehearsal(use == Use::lock_screen ? for_lock_screen : for_shell, folder, files,
                            missing, end, opened, use);
        rehearsal.run(file);
        found_lock_screen = rehearsal.has_lock_screen;
        if (missing == Rehearsal::Missing::nothing) {
            opened = std::move(rehearsal.opened);
        }
        return std::move(rehearsal.result);
    };
    auto result = run(Rehearsal::Missing::nothing);
    if (use == Use::unknown && found_lock_screen) {
        use = Use::lock_screen; // whatever the file is called
        opened.clear();
        result = run(Rehearsal::Missing::nothing);
    }
    result.lock_screen = use == Use::lock_screen;
    const auto is_known = [&](const Problem &problem) {
        return std::ranges::any_of(result.problems, [&](const Problem &other) {
            return other.file == problem.file && other.line == problem.line &&
                   (other.message == problem.message || problem.message.contains(other.message));
        });
    };
    if (!result.failed()) {
        for (const auto missing : {Rehearsal::Missing::modules, Rehearsal::Missing::details}) {
            for (auto &problem : run(missing).problems) {
                if (!is_known(problem)) {
                    problem.severity = Problem::Severity::warning;
                    result.problems.push_back(std::move(problem));
                }
            }
        }
    }
    std::ranges::stable_sort(result.problems, {}, [](const Problem &problem) {
        return std::tie(problem.file, problem.line, problem.column);
    });
    const auto same = std::ranges::unique(result.problems, {}, &Problem::text);
    result.problems.erase(same.begin(), same.end());
    return result;
}

std::string json_quoted(std::string_view text) {
    std::string result = "\"";
    for (std::size_t at = 0; at < text.size();) {
        const auto [character, length] = text::decode(text, at);
        if (character == '"' || character == '\\') {
            result += '\\';
            result += static_cast<char>(character);
        } else if (character == '\n') {
            result += "\\n";
        } else if (character < 0x20) {
            constexpr std::string_view digits = "0123456789abcdef";
            result += "\\u00";
            result += digits[character >> 4U];
            result += digits[character & 0xFU];
        } else if (character == 0xFFFD) {
            result += "\uFFFD";
        } else {
            result += text.substr(at, length);
        }
        at += length;
    }
    return result + '"';
}

std::string counted(std::size_t count, std::string_view what) {
    return std::to_string(count) + " " + std::string(what) + (count == 1 ? "" : "s");
}

// Looks up which line of the config is running. Only a process that is about to
// end calls this, so it may take risks: at worst, it ends without a place.
void note_line() noexcept {
    lua_Debug info;
    auto *state = watchdog::running_code();
    for (int level = 0; state && lua_getstack(state, level, &info) != 0; ++level) {
        if (lua_getinfo(state, "Sl", &info) != 0 && info.currentline > 0) {
            trail->note(info.short_src, info.currentline);
            return;
        }
    }
}

[[noreturn]] void end_check(int signal) noexcept {
    note_line();
    // Nobody needs a file with all of its memory.
    prctl(PR_SET_DUMPABLE, 0);
    std::signal(signal, SIG_DFL);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, signal);
    sigprocmask(SIG_UNBLOCK, &set, nullptr);
    ::raise(signal);
    _exit(1);
}

void prepare_check(ApartLimits limits, pid_t parent) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != parent) {
        _exit(1);
    }
    // The handler needs a stack of its own if the other one is full.
    static std::array<std::byte, std::size_t{64} << 10> memory;
    const stack_t stack{.ss_sp = memory.data(), .ss_flags = 0, .ss_size = memory.size()};
    sigaltstack(&stack, nullptr);
    struct sigaction action{};
    action.sa_handler = end_check;
    action.sa_flags = SA_ONSTACK;
    for (const int signal : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT, SIGXCPU, SIGTERM}) {
        sigaction(signal, &action, nullptr);
    }
    std::set_new_handler([] {
        trail->out_of_memory = true;
        end_check(SIGABRT);
    });
    const auto seconds = static_cast<rlim_t>(limits.processor_time.count());
    const rlimit time{.rlim_cur = seconds, .rlim_max = seconds + 2};
    setrlimit(RLIMIT_CPU, &time);
#ifndef __SANITIZE_ADDRESS__ // which needs far more than anybody has
    const rlimit data{.rlim_cur = limits.memory, .rlim_max = limits.memory};
    setrlimit(RLIMIT_DATA, &data);
#endif
}

// Waits until a child process has ended, and returns its status.
int wait_for_check(pid_t child, std::chrono::seconds limit) {
    using Clock = std::chrono::steady_clock;
    const Fd process(pidfd_open(child, 0));
    const auto deadline = Clock::now() + limit;
    pollfd item{.fd = process.get(), .events = POLLIN, .revents = 0};
    bool in_time = true;
    // Whoever reads the result may take as long as they want.
    while (process && in_time && !trail->done && poll(&item, 1, 50) <= 0) {
        in_time = Clock::now() < deadline;
    }
    int status = 0;
    if (!in_time) {
        // First a signal that it can answer with the place.
        kill(child, SIGTERM);
        if (poll(&item, 1, 500) == 0) {
            kill(child, SIGKILL);
        }
    }
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    return status;
}

} // namespace

bool Check::failed() const noexcept {
    return std::ranges::contains(problems, Problem::Severity::error, &Problem::severity);
}

std::string Check::text() const {
    std::string result;
    for (const auto &problem : problems) {
        result += problem.text() + "\n\n";
    }
    if (!gpu.empty()) {
        result += lock_screen
                      ? "The lock screen does not use the graphics card, so these show their "
                        "fallback:\n"
                      : "Minnow loads the graphics driver while one of these is shown:\n";
        for (const auto &reason : gpu) {
            result += "    " + reason.place + ": " + std::string(describe(reason.feature)) + "\n";
        }
        result += '\n';
    }
    const auto errors = std::ranges::count(problems, Problem::Severity::error, &Problem::severity);
    const auto found = static_cast<std::size_t>(errors);
    result += problems.empty() ? "No problems. "
                               : counted(found, "error") + ", " +
                                     counted(problems.size() - found, "warning") + ". ";
    return result + "Tried " + counted(static_cast<std::size_t>(windows), "window") + " with " +
           counted(static_cast<std::size_t>(elements), "element") + ".\n";
}

std::string Check::json() const {
    std::string result =
        failed() ? R"({"ok": false, "problems": [)" : R"({"ok": true, "problems": [)";
    for (const auto &problem : problems) {
        result += &problem == problems.data() ? "\n" : ",\n";
        result += R"(  {"severity": )";
        result += problem.severity == Problem::Severity::error ? R"("error")" : R"("warning")";
        result += R"(, "file": )" + json_quoted(problem.file);
        result += R"(, "line": )" + std::to_string(problem.line);
        result += R"(, "column": )" + std::to_string(problem.column);
        result += R"(, "message": )" + json_quoted(problem.message);
        result += R"(, "suggestion": )" +
                  (problem.suggestion.empty() ? "null" : json_quoted(problem.suggestion));
        result += R"(, "trace": [)";
        for (const auto &entry : problem.trace) {
            result += (&entry == problem.trace.data() ? "" : ", ") + json_quoted(entry);
        }
        result += "]}";
    }
    result += "\n], \"gpu\": [";
    for (const auto &reason : gpu) {
        const auto end = reason.place.rfind(':');
        result += &reason == gpu.data() ? "" : ", ";
        result += R"({"file": )" + json_quoted(reason.place.substr(0, end)) + R"(, "line": )" +
                  reason.place.substr(end + 1) + R"(, "need": )" +
                  json_quoted(describe(reason.feature)) + "}";
    }
    return result + "], \"output\": " + json_quoted(output) + "}\n";
}

Check check_file(Loop &loop, const std::string &folder, const std::string &file,
                 std::span<const Type *const> extra) {
    using Use = Rehearsal::Use;
    const auto use = file == "init.lua"   ? Use::shell
                     : file == "lock.lua" ? Use::lock_screen
                                          : Use::unknown;
    return check(loop, folder, file, {}, extra, use);
}

Check check_text(Loop &loop, const std::string &text, std::span<const SourceFile> files,
                 std::span<const Type *const> extra) {
    std::vector<SourceFile> all(files.begin(), files.end());
    all.push_back({"init.lua", text});
    return check(loop, "/dev/null", "init.lua", all, extra, Rehearsal::Use::unknown);
}

bool check_apart(const std::function<Check()> &check,
                 const std::function<void(const Check &)> &print, ApartLimits limits) {
    const auto finish = [&] {
        const auto result = check();
        if (trail) {
            trail->done = true;
        }
        print(result);
        return !result.failed();
    };
    void *shared =
        mmap(nullptr, sizeof(Trail), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (shared == MAP_FAILED) {
        return finish();
    }
    trail = new (shared) Trail{};
    std::fflush(nullptr); // otherwise both processes would write it
    const pid_t parent = getpid();
    const pid_t child = fork();
    if (child == 0) {
        prepare_check(limits, parent);
        const bool fine = finish();
        std::fflush(nullptr);
        _exit(fine ? 0 : 1);
    }
    std::optional<bool> fine;
    if (child < 0) {
        fine = finish();
    } else {
        const int status = wait_for_check(child, limits.time);
        if (trail->done && WIFEXITED(status)) {
            fine = WEXITSTATUS(status) == 0;
        } else {
            const int signal = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
            Check result;
            result.problems.push_back({.file = trail->file.data(), .line = trail->line});
            auto &message = result.problems.back().message;
            if (trail->out_of_memory) {
                message = "Minnow needed too much memory for this, so the check stopped. Look for "
                          "something that keeps growing";
            } else if (signal == SIGXCPU || signal == SIGTERM || signal == SIGKILL) {
                message = "Minnow did not get to an end with this, so the check stopped. Look for "
                          "work that is repeated very often";
            } else {
                message = "Minnow crashed here. That is a mistake in Minnow and not in this "
                          "config, but it will not work before this is written in another way";
            }
            print(result);
            fine = false;
        }
    }
    munmap(std::exchange(trail, nullptr), sizeof(Trail));
    return *fine;
}

} // namespace minnow::script
