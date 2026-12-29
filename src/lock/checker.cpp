#include "lock/checker.hpp"
#include "base/pidfd.hpp"

#include "auth/protocol.hpp"
#include "base/fd.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <optional>
#include <spawn.h>
#include <sys/epoll.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

namespace minnow::lock {
namespace {

using auth::Kind;

// Far more than any PAM module has to say.
constexpr std::size_t most_bytes = std::size_t{64} << 10;

struct Pipe {
    Fd read, write;
};

// Only our end never waits.
Result<Pipe> make_pipe(bool we_write) {
    std::array<int, 2> ends{};
    if (pipe2(ends.data(), O_CLOEXEC) != 0) {
        return system_failure("Could not create a pipe", errno);
    }
    Pipe pipe{Fd(ends[0]), Fd(ends[1])};
    fcntl(we_write ? ends[1] : ends[0], F_SETFL, O_NONBLOCK);
    return pipe;
}

// The program gets the two pipes and nothing else. posix_spawn() makes no copy
// of our memory, not even for a moment.
Result<pid_t> spawn(const std::string &program, const Fd &answers, const Fd &messages) {
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attributes;
    posix_spawn_file_actions_init(&files);
    posix_spawnattr_init(&attributes);
    posix_spawn_file_actions_adddup2(&files, answers.get(), auth::answers_fd);
    posix_spawn_file_actions_adddup2(&files, messages.get(), auth::messages_fd);
    posix_spawn_file_actions_addclosefrom_np(&files, auth::messages_fd + 1);
    sigset_t none;
    sigset_t all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&attributes, &none);
    posix_spawnattr_setsigdefault(&attributes, &all);
    // A session of its own, so that everything it starts can be ended with it.
    posix_spawnattr_setflags(&attributes,
                             POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    std::string name = "minnow-auth";
    std::array<char *, 2> arguments{name.data(), nullptr};
    pid_t pid = -1;
    const int error =
        posix_spawn(&pid, program.c_str(), &files, &attributes, arguments.data(), environ);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&files);
    if (error != 0) {
        return system_failure("Could not start " + program, error);
    }
    return pid;
}

} // namespace

struct Checker::Process {
    ~Process() { end(); }
    void end() const noexcept {
        // The ID stays ours until waitid(), and is only set after a start.
        if (pid > 1 && !ended) {
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
        }
    }

    pid_t pid = -1;
    Fd pidfd, answers, messages;
    Loop::Watch exited, readable;
    std::string received;
    std::size_t total = 0;
    std::optional<Kind> verdict;
    std::string reason;
    bool ended = false;
    bool broken = false; // said something that makes no sense
};

Checker::Checker(Loop &loop, std::string program, Events events)
    : loop_(loop), program_(std::move(program)), events_(std::move(events)) {}

Checker::~Checker() = default;

Result<void> Checker::start() {
    stop();
    auto answers = make_pipe(true);
    auto messages = make_pipe(false);
    if (!answers || !messages) {
        return std::unexpected(!answers ? answers.error() : messages.error());
    }
    const auto pid = spawn(program_, answers->read, messages->write);
    if (!pid) {
        return std::unexpected(pid.error());
    }
    auto process = std::make_unique<Process>();
    process->pid = *pid;
    process->answers = std::move(answers->write);
    process->messages = std::move(messages->read);
    process->pidfd.reset(pidfd_open(*pid, 0));
    if (!process->pidfd) {
        return system_failure("Could not watch minnow-auth", errno);
    }
    auto readable = loop_.watch(process->messages.get(), EPOLLIN,
                                [this, raw = process.get()](std::uint32_t) { read(*raw); });
    auto exited = loop_.watch(process->pidfd.get(), EPOLLIN,
                              [this, raw = process.get()](std::uint32_t) { finish(*raw); });
    if (!readable || !exited) {
        return std::unexpected(!readable ? readable.error() : exited.error());
    }
    process->readable = std::move(*readable);
    process->exited = std::move(*exited);
    current_ = process.get();
    processes_.push_back(std::move(process));
    return {};
}

Result<void> Checker::answer(std::span<const char> text) {
    if (current_ == nullptr || text.size() > auth::answer_limit) {
        return failure("Nothing waits for this answer");
    }
    std::array<char, 2> length{static_cast<char>(text.size() & 0xff),
                               static_cast<char>(text.size() >> 8)};
    const std::array<iovec, 2> parts{
        {{length.data(), length.size()}, {const_cast<char *>(text.data()), text.size()}}};
    // So little is written at once or not at all.
    if (writev(current_->answers.get(), parts.data(), parts.size()) < 0) {
        return system_failure("Could not reach minnow-auth", errno);
    }
    return {};
}

void Checker::stop() noexcept {
    if (auto *process = std::exchange(current_, nullptr)) {
        process->end();
        process->readable = {};
        process->answers.reset();
        process->messages.reset();
    }
}

void Checker::read(Process &process) {
    std::array<char, 4096> buffer;
    while (process.readable && !process.broken) {
        const auto size = ::read(process.messages.get(), buffer.data(), buffer.size());
        if (size > 0) {
            process.received.append(buffer.data(), static_cast<std::size_t>(size));
            process.total += static_cast<std::size_t>(size);
            if (!take_messages(process)) {
                return;
            }
        } else if (size == 0) {
            process.readable = {};
        } else if (errno != EINTR) {
            return;
        }
    }
    if (process.broken) {
        process.readable = {};
        process.end();
    }
}

// Returns whether this is still the current attempt. Whoever hears about a
// message may stop it.
bool Checker::take_messages(Process &process) {
    process.broken = process.total > most_bytes;
    while (!process.broken && process.received.size() >= auth::header_size) {
        const auto byte = [&](std::size_t at) {
            return static_cast<std::size_t>(static_cast<unsigned char>(process.received[at]));
        };
        const auto kind = static_cast<Kind>(process.received[0]);
        const std::size_t size = byte(1) | byte(2) << 8;
        if (process.verdict || size > auth::text_limit) {
            process.broken = true;
            break;
        }
        if (process.received.size() < auth::header_size + size) {
            break;
        }
        const std::string text = process.received.substr(auth::header_size, size);
        process.received.erase(0, auth::header_size + size);
        switch (kind) {
        case Kind::ask_hidden:
        case Kind::ask_visible:
            events_.asked(text, kind == Kind::ask_hidden);
            break;
        case Kind::info:
        case Kind::error:
            events_.said(text, kind == Kind::error);
            break;
        case Kind::accepted:
        case Kind::refused:
        case Kind::failed:
            process.verdict = kind;
            process.reason = text;
            break;
        default:
            process.broken = true;
        }
        if (current_ != &process) {
            return false;
        }
    }
    return true;
}

void Checker::finish(Process &process) {
    if (current_ == &process) {
        read(process); // what it said last
    }
    siginfo_t info{};
    const bool known =
        waitid(P_PIDFD, static_cast<id_t>(process.pidfd.get()), &info, WEXITED | WNOHANG) == 0 &&
        info.si_pid == process.pid;
    process.ended = true;
    const bool succeeded = known && info.si_code == CLD_EXITED && info.si_status == 0;
    const bool complete = !process.broken && process.received.empty();
    auto outcome = Outcome::failed;
    if (complete && process.verdict == Kind::accepted && succeeded) {
        outcome = Outcome::accepted;
    } else if (complete && process.verdict == Kind::refused) {
        outcome = Outcome::refused;
    }
    const std::string reason =
        process.reason.empty() ? "minnow-auth ended unexpectedly" : std::move(process.reason);
    const bool wanted = current_ == &process;
    std::erase_if(processes_, [&](const auto &item) { return item.get() == &process; });
    if (wanted) {
        current_ = nullptr;
        events_.ended(outcome, reason);
    }
}

} // namespace minnow::lock
