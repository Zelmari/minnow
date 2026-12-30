#include "base/process.hpp"
#include "base/pidfd.hpp"

#include "base/errand.hpp"
#include "base/fd.hpp"
#include "base/files.hpp"
#include "base/short_text.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace minnow {
namespace {

using Clock = Loop::Clock;

constexpr std::size_t read_at_once = std::size_t{64} << 10;
constexpr std::size_t max_descendants = 4096;
constexpr auto patience_at_exit = std::chrono::milliseconds(500);

// These are addressed to Minnow itself and would confuse a program it starts.
constexpr std::array<ShortText<20>, 14> private_variables{
    "WAYLAND_SOCKET", "XDG_ACTIVATION_TOKEN", "DESKTOP_STARTUP_ID", "NOTIFY_SOCKET",
    "LISTEN_FDS",     "LISTEN_PID",           "LISTEN_FDNAMES",     "WATCHDOG_PID",
    "WATCHDOG_USEC",  "INVOCATION_ID",        "JOURNAL_STREAM",     "MANAGERPID",
    "MANAGERPIDFDID", "SYSTEMD_EXEC_PID"};

struct Member {
    pid_t pid;
    Fd pidfd;
};

bool has_ended(const Fd &pidfd) noexcept {
    pollfd item{.fd = pidfd.get(), .events = POLLIN, .revents = 0};
    return poll(&item, 1, 0) > 0;
}

void wait_until(const Fd &pidfd, Clock::time_point deadline) noexcept {
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    pollfd item{.fd = pidfd.get(), .events = POLLIN, .revents = 0};
    poll(&item, 1, static_cast<int>(std::max<std::int64_t>(left.count(), 0)));
}

struct Relatives {
    pid_t parent = -1;
    pid_t session = -1;
};

Relatives relatives_of(pid_t pid) noexcept {
    std::array<char, 32> path;
    std::snprintf(path.data(), path.size(), "/proc/%d/stat", pid);
    const Fd file(open(path.data(), O_RDONLY | O_CLOEXEC));
    std::array<char, 512> text;
    const auto size = file ? read(file.get(), text.data(), text.size()) : -1;
    if (size <= 0) {
        return {};
    }
    // The name in the second field can hold anything, so look for its end.
    const std::string_view stat(text.data(), static_cast<std::size_t>(size));
    const auto name_end = stat.rfind(") ");
    Relatives result;
    pid_t group = -1;
    if (name_end == std::string_view::npos || stat.size() <= name_end + 4) {
        return result;
    }
    const char *at = stat.data() + name_end + 4;
    const char *const end = stat.data() + stat.size();
    for (pid_t *value : {&result.parent, &group, &result.session}) {
        const auto parsed = std::from_chars(at, end, *value);
        if (parsed.ec != std::errc{} || parsed.ptr == end) {
            return {};
        }
        at = parsed.ptr + 1;
    }
    return result;
}

// Adds the children of a process, and theirs, unless they are listed already.
void add_children(pid_t parent, std::vector<Member> &members) {
    std::array<char, 64> path;
    std::snprintf(path.data(), path.size(), "/proc/%d/task", parent);
    const std::unique_ptr<DIR, decltype([](DIR *dir) { closedir(dir); })> threads(
        opendir(path.data()));
    std::vector<pid_t> children;
    while (const auto *thread = threads ? readdir(threads.get()) : nullptr) {
        if (thread->d_name[0] == '.') {
            continue;
        }
        std::snprintf(path.data(), path.size(), "/proc/%d/task/%.16s/children", parent,
                      thread->d_name);
        const Fd file(open(path.data(), O_RDONLY | O_CLOEXEC));
        std::string text;
        std::array<char, 1024> buffer;
        for (ssize_t size = 0;
             file && (size = read(file.get(), buffer.data(), buffer.size())) > 0;) {
            text.append(buffer.data(), static_cast<std::size_t>(size));
        }
        for (const char *at = text.data(), *end = at + text.size(); at < end; ++at) {
            pid_t child = 0;
            const auto parsed = std::from_chars(at, end, child);
            if (parsed.ec != std::errc{}) {
                break;
            }
            children.push_back(child);
            at = parsed.ptr;
        }
    }
    for (const pid_t child : children) {
        if (members.size() >= max_descendants ||
            std::ranges::find(members, child, &Member::pid) != members.end()) {
            continue;
        }
        // Checking the parent after opening proves that the ID was not reused in between.
        Fd pidfd(pidfd_open(child, 0));
        if (pidfd && relatives_of(child).parent == parent) {
            members.push_back({child, std::move(pidfd)});
            add_children(child, members);
        }
    }
}

// Adds what is left of a session, and everything it started.
void add_session(pid_t session, std::vector<Member> &members) {
    const std::unique_ptr<DIR, decltype([](DIR *dir) { closedir(dir); })> processes(
        opendir("/proc"));
    while (const auto *entry = processes ? readdir(processes.get()) : nullptr) {
        const std::string_view name(entry->d_name);
        pid_t pid = 0;
        if (std::from_chars(name.data(), name.data() + name.size(), pid).ec != std::errc{} ||
            relatives_of(pid).session != session || members.size() >= max_descendants ||
            std::ranges::contains(members, pid, &Member::pid)) {
            continue;
        }
        Fd pidfd(pidfd_open(pid, 0));
        if (pidfd && relatives_of(pid).session == session) {
            members.push_back({pid, std::move(pidfd)});
            add_children(pid, members);
        }
    }
}

struct Pipe {
    Fd ours;
    Fd theirs;
};

Result<Pipe> make_pipe(bool we_write) {
    std::array<int, 2> ends;
    if (pipe2(ends.data(), O_CLOEXEC) != 0) {
        return system_failure("Could not create a pipe", errno);
    }
    Pipe pipe{Fd(ends[we_write ? 1 : 0]), Fd(ends[we_write ? 0 : 1])};
    fcntl(pipe.ours.get(), F_SETFL, O_NONBLOCK);
    return pipe;
}

// Where a program's standard streams lead. -1 means /dev/null.
struct Streams {
    int input = -1;
    int output = -1;
    int errors = -1;
};

struct Spawned {
    pid_t pid;
    Fd pidfd;
};

void end_now(pid_t pid) noexcept {
    kill(-pid, SIGKILL);
    while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
    }
}

bool is_program(const std::string &path) {
    struct stat info{};
    return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) &&
           access(path.c_str(), X_OK) == 0;
}

// Fails if the drive does not answer.
Result<bool> look_for_program(const std::string &path) {
    if (reach(path) != Reach::away) {
        return is_program(path);
    }
    return Errand::ask(path,
                       [&] {
                           // A drive may remember what a file is, but not what is in it.
                           const Fd file(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
                           char byte = 0;
                           static_cast<void>(!read(file.get(), &byte, 1));
                           return std::string(is_program(path) ? "yes" : "");
                       })
        .transform([](const std::string &found) { return !found.empty(); });
}

// Starting a program holds up Minnow until the new process has found it. So this
// looks first whether the drives of the folder and the program answer.
Result<std::string> prepare(const Command &command) {
    const auto &program = command.arguments.front();
    if (const auto &folder = command.folder; !folder.empty()) {
        const auto found = Errand::find_out(folder, [&]() -> Found {
            static_cast<void>(access(folder.c_str(), X_OK));
            return "";
        });
        if (!found) {
            return failure("Could not start " + program + " in " + folder + ": " +
                               found.error().message,
                           found.error().code);
        }
    }
    auto found = find_program(program, command.folder);
    if (!found && found.error().code == ENOENT && program.contains('/')) {
        return program; // the kernel knows best what is wrong with it
    }
    if (!found) {
        return failure("Could not start " + program + ": " + found.error().message,
                       found.error().code);
    }
    return found;
}

Result<Spawned> spawn(const Command &command, const Streams &streams) {
    if (command.arguments.empty() || command.arguments.front().empty()) {
        return failure("Could not start a program: the command is empty", EINVAL);
    }
    const auto &program = command.arguments.front();
    std::vector<char *> arguments;
    for (const auto &argument : command.arguments) {
        if (argument.contains('\0')) {
            return failure("Could not start " + program + ": an argument contains a zero byte",
                           EINVAL);
        }
        arguments.push_back(const_cast<char *>(argument.c_str()));
    }
    arguments.push_back(nullptr);

    std::vector<std::string> added;
    for (const auto &variable : command.environment) {
        if (variable.name.empty() || variable.name.contains('=') || variable.name.contains('\0') ||
            (variable.value && variable.value->contains('\0'))) {
            return failure("Could not start " + program + ": \"" + variable.name +
                               "\" is not a valid environment variable",
                           EINVAL);
        }
        if (variable.value) {
            added.push_back(variable.name + '=' + *variable.value);
        }
    }
    std::vector<char *> environment;
    for (char **entry = environ; *entry != nullptr; ++entry) {
        const std::string_view text(*entry);
        const auto name = text.substr(0, text.find('='));
        if (std::ranges::none_of(private_variables,
                                 [&](const auto &variable) { return variable == name; }) &&
            std::ranges::find(command.environment, name, &Command::Variable::name) ==
                command.environment.end()) {
            environment.push_back(*entry);
        }
    }
    for (auto &variable : added) {
        environment.push_back(variable.data());
    }
    environment.push_back(nullptr);

    const auto file = prepare(command);
    if (!file) {
        return std::unexpected(file.error());
    }

    posix_spawnattr_t attributes;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_init(&attributes);
    posix_spawn_file_actions_init(&actions);
    sigset_t all, none;
    sigfillset(&all);
    sigemptyset(&none);
    posix_spawnattr_setsigdefault(&attributes, &all);
    posix_spawnattr_setsigmask(&attributes, &none);
    // The program leads its own session, so its process group has its ID.
    posix_spawnattr_setflags(&attributes,
                             POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
    int error = 0;
    const auto connect = [&](int from, int to, int flags) {
        if (error == 0) {
            error = from >= 0 ? posix_spawn_file_actions_adddup2(&actions, from, to)
                              : posix_spawn_file_actions_addopen(&actions, to, "/dev/null",
                                                                 flags | O_NOCTTY, 0);
        }
    };
    connect(streams.input, STDIN_FILENO, O_RDONLY);
    connect(streams.output, STDOUT_FILENO, O_WRONLY);
    connect(streams.errors, STDERR_FILENO, O_WRONLY);
    if (error == 0) {
        error = posix_spawn_file_actions_addclosefrom_np(&actions, STDERR_FILENO + 1);
    }
    if (error == 0 && !command.folder.empty()) {
        error = posix_spawn_file_actions_addchdir_np(&actions, command.folder.c_str());
    }
    pid_t pid = -1;
    if (error == 0) {
        error = posix_spawn(&pid, file->c_str(), &actions, &attributes, arguments.data(),
                            environment.data());
    }
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    if (error != 0) {
        if (!command.folder.empty() && access(command.folder.c_str(), X_OK) != 0) {
            return system_failure("Could not start " + program + " in " + command.folder, errno);
        }
        if (error == ENOENT && access(program.c_str(), F_OK) != 0) {
            return failure("Could not start " + program + ": there is no such program", error);
        }
        return system_failure("Could not start " + program, error);
    }
    // Nobody else waits for our children, so the ID still belongs to this one.
    Fd pidfd(pidfd_open(pid, 0));
    if (!pidfd) {
        const int code = errno;
        end_now(pid);
        return system_failure("Could not watch " + program, code);
    }
    return Spawned{pid, std::move(pidfd)};
}

} // namespace

Result<std::string> find_program(const std::string &name, const std::string &folder) {
    const auto look = [&](const std::string &path) {
        return look_for_program(path.starts_with('/') || folder.empty() ? path
                                                                        : folder + '/' + path);
    };
    Error problem{.message = "there is no such program", .code = ENOENT};
    const char *const variable = std::getenv("PATH");
    std::string_view folders = name.contains('/') ? "" : variable ? variable : "/bin:/usr/bin";
    while (true) {
        const auto end = std::min(folders.find(':'), folders.size());
        // An empty name stands for the folder that the program runs in.
        const auto path = name.contains('/') || end == 0
                              ? name
                              : std::string(folders.substr(0, end)) + '/' + name;
        const auto found = look(path);
        if (found && *found) {
            return path.contains('/') ? path : "./" + path;
        }
        if (!found) {
            problem = found.error();
            if (problem.code != ETIMEDOUT) {
                // This disk is only asleep. Another folder may have the wrong program.
                return std::unexpected(std::move(problem));
            }
        }
        if (end == folders.size()) {
            return std::unexpected(std::move(problem));
        }
        folders.remove_prefix(end + 1);
    }
}

Command Command::shell(std::string line) {
    return {.arguments = {"/bin/sh", "-c", std::move(line)}};
}

void Command::add_activation_token(const std::string &token) {
    // The second one is for programs that use X11.
    for (const auto *name : {"XDG_ACTIVATION_TOKEN", "DESKTOP_STARTUP_ID"}) {
        if (!token.empty() && !std::ranges::contains(environment, name, &Variable::name)) {
            environment.push_back({name, token});
        }
    }
}

struct Process::Child : std::enable_shared_from_this<Child> {
    struct Stream {
        Fd fd;
        Loop::Watch watch;
        Line on_line;
        std::string line; // the start of a line whose end has not arrived
        std::string Exit::*collected;
        bool cut = false;
    };

    Child(Commands &commands, Options &&options)
        : commands(&commands), on_exit(std::move(options.on_exit)),
          output_limit(options.output_limit), timer(commands.loop_, [this] { time_over(); }),
          collect(options.collect), stays(options.stays) {
        output.on_line = std::move(options.on_line);
        output.collected = &Exit::output;
        errors.on_line = std::move(options.on_error_line);
        errors.collected = &Exit::errors;
    }

    Result<void> watch(Stream &stream) {
        if (!stream.fd) {
            return {};
        }
        auto result = commands->loop_.watch(stream.fd.get(), EPOLLIN, [this, &stream](auto) {
            const auto self = shared_from_this();
            read(stream, read_at_once);
        });
        if (!result) {
            return std::unexpected(std::move(result.error()));
        }
        stream.watch = std::move(*result);
        return {};
    }

    void read(Stream &stream, std::size_t budget) {
        std::array<char, 16384> buffer;
        while (budget > 0 && stream.fd) {
            const auto size =
                ::read(stream.fd.get(), buffer.data(), std::min(buffer.size(), budget));
            if (size > 0) {
                budget -= static_cast<std::size_t>(size);
                take(stream, {buffer.data(), static_cast<std::size_t>(size)});
            } else if (size == 0 || (errno != EINTR && errno != EAGAIN)) {
                close(stream);
            } else if (errno == EAGAIN) {
                return;
            }
        }
    }

    void take(Stream &stream, std::string_view data) {
        if (collect) {
            auto &text = exit.*stream.collected;
            const auto room = output_limit - text.size();
            text += data.substr(0, room);
            exit.too_much_output |= data.size() > room;
        }
        while (stream.on_line && !released) {
            const auto end = data.find('\n');
            const auto part = data.substr(0, end);
            const auto room = limits::command_line - stream.line.size();
            if (end == std::string_view::npos) {
                stream.line += part.substr(0, room);
                return;
            }
            if (stream.line.empty()) {
                call(stream.on_line, part.substr(0, room));
            } else {
                stream.line += part.substr(0, room);
                call(stream.on_line, std::exchange(stream.line, {}));
            }
            data.remove_prefix(end + 1);
        }
    }

    void close(Stream &stream) {
        stream.watch = {};
        stream.fd.reset();
        if (!stream.line.empty() && !released) {
            call(stream.on_line, std::exchange(stream.line, {}));
        }
    }

    // Callbacks may release the handle they belong to, so they stay alive until they return.
    template <typename Callback, typename... Arguments>
    void call(Callback &callback, Arguments &&...arguments) {
        ++calls;
        callback(std::forward<Arguments>(arguments)...);
        if (--calls == 0 && released) {
            forget_callbacks();
        }
    }

    void forget_callbacks() {
        output.on_line = nullptr;
        errors.on_line = nullptr;
        on_exit = nullptr;
    }

    // The handle is gone and nobody listens any more.
    void release() {
        released = true;
        if (calls == 0) {
            forget_callbacks();
        }
        if (stays) {
            leave();
        } else {
            stop(default_patience);
        }
    }

    // Goes without the program. Whoever calls this keeps it alive.
    void leave() {
        timer.stop();
        exit_watch = {};
        for (auto *stream : {&output, &errors}) {
            stream->watch = {};
            stream->fd.reset();
        }
        close_input();
        if (ended || commands == nullptr) {
            return;
        }
        // It stays our child, so somebody has to notice its end.
        static_cast<void>(
            commands->loop_.once(std::move(pidfd), [id = pid] { waitpid(id, nullptr, 0); }));
        std::erase_if(commands->children_, [&](const auto &item) { return item.get() == this; });
    }

    Result<void> write(std::string_view text) {
        if (!input || close_input_later) {
            return failure("The program does not take any input", EPIPE);
        }
        if (text.size() > limits::message - pending.size()) {
            return failure("The program does not read its input fast enough", EAGAIN);
        }
        pending += text;
        return flush();
    }

    Result<void> flush() {
        while (!pending.empty()) {
            const auto size = ::write(input.get(), pending.data(), pending.size());
            if (size >= 0) {
                pending.erase(0, static_cast<std::size_t>(size));
            } else if (errno == EAGAIN) {
                if (!input_watch) {
                    auto result = commands->loop_.watch(input.get(), EPOLLOUT, [this](auto) {
                        const auto self = shared_from_this();
                        static_cast<void>(flush());
                    });
                    if (!result) {
                        return std::unexpected(std::move(result.error()));
                    }
                    input_watch = std::move(*result);
                }
                return {};
            } else if (errno != EINTR) {
                const int code = errno;
                close_input();
                return system_failure("The program closed its input", code);
            }
        }
        std::string().swap(pending);
        input_watch = {};
        if (close_input_later) {
            input.reset();
        }
        return {};
    }

    void close_input() noexcept {
        input_watch = {};
        input.reset();
        pending.clear();
    }

    // Fails if nobody is left in the group that the program led.
    bool signal_group(int signal) const noexcept {
        if (!reaped) {
            return kill(-pid, signal) == 0;
        }
        // The number may belong to somebody else by now, but not the descriptor.
        return pidfd_send_signal(pidfd.get(), signal, nullptr, PIDFD_SIGNAL_PROCESS_GROUP) == 0;
    }

    void signal_tree(int signal) noexcept {
        signal_group(signal);
        for (const auto &member : tree) {
            if (getpgid(member.pid) != pid) {
                pidfd_send_signal(member.pidfd.get(), signal, nullptr, 0);
            }
        }
    }

    // Whoever calls this keeps it alive.
    void stop(Loop::Duration patience) {
        if (stopping || (ended && !left_others)) {
            return;
        }
        stopping = true;
        if (!ended) {
            add_children(pid, tree);
        } else {
            add_session(pid, tree);
            // Somebody in the group means that the number was not used again.
            if (!signal_group(0)) {
                tree.clear();
                finish();
                return;
            }
        }
        signal_tree(SIGTERM);
        signal_tree(SIGCONT);
        timer.start(patience);
    }

    // Ends everything that is left without asking.
    void force() {
        forced = true;
        timer.stop();
        if (!ended) {
            add_children(pid, tree);
        }
        for (std::size_t i = 0; i < tree.size(); ++i) {
            if (!has_ended(tree[i].pidfd)) {
                add_children(tree[i].pid, tree);
            }
        }
        signal_tree(SIGKILL);
    }

    void time_over() {
        const auto self = shared_from_this();
        if (!stopping) {
            exit.timed_out = true;
            stop(default_patience);
            return;
        }
        force();
        if (ended) {
            finish();
        }
    }

    void program_ended() {
        const auto self = shared_from_this();
        exit_watch = {};
        ended = true;
        siginfo_t info{};
        waitid(P_PIDFD, static_cast<id_t>(pidfd.get()), &info, WEXITED | WNOHANG | WNOWAIT);
        if (info.si_code == CLD_EXITED) {
            exit.code = info.si_status;
        } else {
            exit.signal = info.si_status;
        }
        // What it left in the background may keep writing, so read only what is there now.
        for (auto *stream : {&output, &errors}) {
            int available = 0;
            if (stream->fd && ioctl(stream->fd.get(), FIONREAD, &available) == 0) {
                read(*stream, static_cast<std::size_t>(available));
            }
            close(*stream);
        }
        close_input();
        const bool others = std::ranges::any_of(
            tree, [](const Member &member) { return !has_ended(member.pidfd); });
        // Until the program is reaped, its ID stands for its process group.
        if (!stopping || forced || !others) {
            timer.stop();
            finish();
        }
        if (on_exit && !released) {
            call(on_exit, std::move(exit));
        }
        if (calls == 0) {
            forget_callbacks();
        }
    }

    void finish() {
        if (stopping) {
            signal_group(SIGKILL);
        }
        if (!reaped) {
            siginfo_t info{};
            waitid(P_PIDFD, static_cast<id_t>(pidfd.get()), &info, WEXITED | WNOHANG);
            reaped = true;
        }
        left_others = !stopping && !stays && signal_group(0);
        if (left_others) {
            return; // they stay until the handle is gone
        }
        pidfd.reset();
        tree.clear();
        if (commands != nullptr) {
            std::erase_if(commands->children_,
                          [&](const auto &item) { return item.get() == this; });
        }
    }

    Commands *commands;
    std::function<void(Exit)> on_exit;
    std::size_t output_limit;
    Loop::Timer timer; // the time limit, then the patience
    pid_t pid = -1;
    Fd pidfd;
    Loop::Watch exit_watch;
    Stream output;
    Stream errors;
    Fd input;
    Loop::Watch input_watch;
    std::string pending;
    std::vector<Member> tree; // what the program had started when it was stopped
    Exit exit;
    int calls = 0;
    bool collect;
    bool stays;
    bool close_input_later = false;
    bool stopping = false;
    bool forced = false;
    bool ended = false;
    bool reaped = false;
    bool left_others = false; // it has ended, but not what it started
    bool released = false;
};

Process &Process::operator=(Process &&other) noexcept {
    if (this != &other) {
        const Process old(std::exchange(child_, std::move(other.child_)));
    }
    return *this;
}

Process::~Process() {
    if (child_) {
        child_->release();
    }
}

bool Process::running() const noexcept {
    return child_ && !child_->ended;
}

bool Process::left_others() const noexcept {
    return child_ && child_->left_others && child_->signal_group(0);
}

pid_t Process::pid() const noexcept {
    return child_ ? child_->pid : -1;
}

Result<void> Process::write(std::string_view text) {
    if (!running()) {
        return failure("The program has ended", EPIPE);
    }
    const auto child = child_;
    return child->write(text);
}

void Process::close_input() noexcept {
    if (!child_) {
        return;
    }
    if (child_->pending.empty()) {
        child_->close_input();
    } else {
        child_->close_input_later = true;
    }
}

void Process::send_signal(int signal) noexcept {
    if (running()) {
        pidfd_send_signal(child_->pidfd.get(), signal, nullptr, 0);
    }
}

void Process::stop(Loop::Duration patience) noexcept {
    if (child_) {
        child_->stop(patience);
    }
}

Commands::Commands(Loop &loop) : loop_(loop) {
    std::signal(SIGPIPE, SIG_IGN);
    // Ignoring this, which can be inherited, would throw away exit codes.
    std::signal(SIGCHLD, SIG_DFL);
    // Pipes must never land on the numbers a program expects its streams on.
    while (true) {
        const int fd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (fd < 0 || fd > STDERR_FILENO) {
            Fd(fd).reset();
            break;
        }
    }
}

Commands::~Commands() {
    auto children = std::exchange(children_, {});
    std::erase_if(children, [](const auto &child) {
        if (child->stays) {
            const auto kept = child;
            kept->release();
            kept->commands = nullptr;
        }
        return child->stays;
    });
    for (const auto &child : children) {
        child->release();
        child->commands = nullptr;
        child->exit_watch = {};
        child->output.watch = {};
        child->errors.watch = {};
        child->close_input();
    }
    std::erase_if(children, [](const auto &child) { return !child->pidfd; });
    const auto deadline = Clock::now() + patience_at_exit;
    for (const auto &child : children) {
        wait_until(child->pidfd, deadline);
        for (const auto &member : child->tree) {
            wait_until(member.pidfd, deadline);
        }
    }
    for (const auto &child : children) {
        child->force();
        wait_until(child->pidfd, Clock::now() + patience_at_exit);
        child->finish();
        child->ended = true;
    }
}

Result<Process> Commands::start(const Command &command, Process::Options options) {
    Streams streams{.input = -1, .output = -1, .errors = STDERR_FILENO};
    Pipe input, output, errors;
    const auto connect = [](Pipe &pipe, int &stream, bool we_write) -> Result<void> {
        auto made = make_pipe(we_write);
        if (!made) {
            return std::unexpected(std::move(made.error()));
        }
        pipe = std::move(*made);
        stream = pipe.theirs.get();
        return {};
    };
    Result<void> connected;
    if (options.input) {
        connected = connect(input, streams.input, true);
    }
    if (connected && (options.collect || options.on_line)) {
        connected = connect(output, streams.output, false);
    }
    if (connected && (options.collect || options.on_error_line)) {
        connected = connect(errors, streams.errors, false);
    }
    if (!connected) {
        return std::unexpected(std::move(connected.error()));
    }

    const auto time_limit = options.time_limit;
    auto child = std::make_shared<Process::Child>(*this, std::move(options));
    auto spawned = spawn(command, streams);
    if (!spawned) {
        return std::unexpected(std::move(spawned.error()));
    }
    child->pid = spawned->pid;
    child->pidfd = std::move(spawned->pidfd);
    child->input = std::move(input.ours);
    child->output.fd = std::move(output.ours);
    child->errors.fd = std::move(errors.ours);
    auto watched = loop_.watch(child->pidfd.get(), EPOLLIN,
                               [child = child.get()](auto) { child->program_ended(); });
    if (watched) {
        child->exit_watch = std::move(*watched);
        connected = child->watch(child->output);
    } else {
        connected = std::unexpected(std::move(watched.error()));
    }
    if (connected) {
        connected = child->watch(child->errors);
    }
    if (!connected) {
        end_now(child->pid);
        return std::unexpected(std::move(connected.error()));
    }
    if (time_limit > Loop::Duration::zero()) {
        child->timer.start(time_limit);
    }
    children_.push_back(child);
    return Process(std::move(child));
}

Result<pid_t> Commands::launch(const Command &command) {
    auto spawned = spawn(command, {});
    if (!spawned) {
        return std::unexpected(std::move(spawned.error()));
    }
    // It stays our child, so somebody has to notice its end, also after a restart
    // of the shell. If Minnow ends first, the init process does.
    const pid_t pid = spawned->pid;
    auto watched = loop_.once(std::move(spawned->pidfd), [pid] { waitpid(pid, nullptr, 0); });
    if (!watched) {
        end_now(pid);
        return std::unexpected(std::move(watched.error()));
    }
    return pid;
}

std::vector<pid_t> launched_processes(pid_t program) {
    const auto groups = read_file("/proc/self/cgroup").value_or("");
    constexpr std::string_view mark = "0::";
    const auto start = groups.starts_with(mark) ? 0 : groups.find("\n0::") + 1;
    if (!std::string_view(groups).substr(start).starts_with(mark)) {
        return {};
    }
    const auto group =
        groups.substr(start + mark.size(), groups.find('\n', start) - start - mark.size());
    const auto list = read_file("/sys/fs/cgroup" + group + "/cgroup.procs").value_or("");
    struct Entry {
        pid_t pid;
        Relatives relatives;
    };
    std::vector<Entry> others;
    for (const char *at = list.data(), *const end = at + list.size(); at < end; ++at) {
        pid_t pid = 0;
        at = std::from_chars(at, end, pid).ptr;
        others.push_back({pid, relatives_of(pid)});
    }
    std::vector<pid_t> found{program};
    // The new ones may have children further up in the list.
    for (std::size_t before = 0; before != found.size();) {
        before = found.size();
        std::erase_if(others, [&](const Entry &entry) {
            const bool ours =
                entry.pid != program && (entry.relatives.session == program ||
                                         std::ranges::contains(found, entry.relatives.parent));
            if (ours) {
                found.push_back(entry.pid);
            }
            return ours;
        });
    }
    if (!std::ranges::contains(others, program, &Entry::pid)) {
        found.erase(found.begin());
    }
    return found;
}

} // namespace minnow
