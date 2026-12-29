#include "service/polkit_helper.hpp"
#include "base/pidfd.hpp"

#include "base/fd.hpp"
#include "base/limits.hpp"
#include "base/utf8.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <spawn.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace minnow {
namespace {

// Far more than any PAM module has to say.
constexpr std::size_t most_bytes = std::size_t{64} << 10;

Result<Fd> connect_to(const std::string &path) {
    sockaddr_un address{.sun_family = AF_UNIX, .sun_path = {}};
    if (path.size() >= sizeof address.sun_path) {
        return system_failure(path, ENAMETOOLONG);
    }
    std::memcpy(address.sun_path, path.data(), path.size());
    Fd socket(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    if (!socket ||
        connect(socket.get(), reinterpret_cast<const sockaddr *>(&address), sizeof address) != 0) {
        return system_failure(path, errno);
    }
    return socket;
}

// Sends all or fails. A whole line always fits into an empty socket.
Result<void> send_line(int socket, std::span<const char> text) {
    char line_break = '\n';
    std::array<iovec, 2> parts{{{const_cast<char *>(text.data()), text.size()}, {&line_break, 1}}};
    msghdr message{};
    message.msg_iov = parts.data();
    message.msg_iovlen = parts.size();
    const auto sent = sendmsg(socket, &message, MSG_NOSIGNAL);
    if (sent != static_cast<ssize_t>(text.size() + 1)) {
        return system_failure("Could not reach polkit's helper", sent < 0 ? errno : EIO);
    }
    return {};
}

// The helper writes text like a string in C.
std::string unescape(std::string_view text) {
    std::string result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\\' || i + 1 == text.size()) {
            result += text[i];
            continue;
        }
        const char next = text[++i];
        if (next >= '0' && next <= '7') {
            int byte = 0;
            const std::size_t end = std::min(i + 3, text.size());
            for (; i < end && text[i] >= '0' && text[i] <= '7'; ++i) {
                byte = byte * 8 + (text[i] - '0');
            }
            --i;
            result += static_cast<char>(byte);
        } else {
            constexpr std::string_view letters = "bfnrtv";
            constexpr std::string_view meanings = "\b\f\n\r\t\v";
            const auto found = letters.find(next);
            result += found == std::string_view::npos ? next : meanings[found];
        }
    }
    return result;
}

} // namespace

struct PolkitHelper::Attempt {
    Fd socket;
    Loop::Watch readable;
    std::string received;
    std::size_t total = 0;
    bool asking = false;
    // Nobody wants to hear more, and the helper object may be gone.
    bool over = false;
};

// The older kind of helper.
struct PolkitHelper::Child {
    ~Child() {
        // It runs as root and may not let us stop it. Then waiting could take
        // forever, but it ends by itself because nobody listens to it anymore.
        const int wait = stop() ? 0 : WNOHANG;
        waitid(P_PIDFD, static_cast<id_t>(pidfd.get()), nullptr, WEXITED | wait);
    }
    bool stop() const noexcept { return pidfd_send_signal(pidfd.get(), SIGKILL, nullptr, 0) == 0; }

    Fd pidfd;
    Loop::Watch ended;
};

PolkitHelper::PolkitHelper(Loop &loop, Paths paths, Events events)
    : loop_(loop), paths_(std::move(paths)),
      events_(std::make_shared<const Events>(std::move(events))) {}

PolkitHelper::~PolkitHelper() {
    stop();
}

Result<void> PolkitHelper::start(const std::string &user, const std::string &cookie) {
    stop();
    if (user.empty() || user.contains('\n') || cookie.empty() || cookie.contains('\n')) {
        return failure("polkit sent a request that makes no sense");
    }
    auto socket = connect_to(paths_.socket);
    const bool through_socket = socket.has_value();
    if (!through_socket) {
        auto program = start_program(user);
        if (!program) {
            return failure(
                "Could not start polkit's helper: " +
                    (program.error().code == ENOENT ? socket.error() : program.error()).message,
                program.error().code);
        }
        socket = std::move(program);
    }
    auto attempt = std::make_shared<Attempt>();
    attempt->socket = std::move(*socket);
    auto readable = loop_.watch(attempt->socket.get(), EPOLLIN,
                                [this, weak = std::weak_ptr(attempt)](std::uint32_t) {
                                    if (const auto shared = weak.lock()) {
                                        read(*shared);
                                    }
                                });
    if (!readable) {
        return std::unexpected(std::move(readable.error()));
    }
    attempt->readable = std::move(*readable);
    if (through_socket) {
        // The program got it when it was started.
        if (auto sent = send_line(attempt->socket.get(), user); !sent) {
            return sent;
        }
    }
    if (auto sent = send_line(attempt->socket.get(), cookie); !sent) {
        return sent;
    }
    attempt_ = std::move(attempt);
    return {};
}

Result<Fd> PolkitHelper::start_program(const std::string &user) {
    const auto program = std::ranges::find_if(
        paths_.programs, [](const auto &path) { return access(path.c_str(), X_OK) == 0; });
    if (program == paths_.programs.end()) {
        return failure("polkit is not completely installed", ENOENT);
    }
    std::array<int, 2> ends{};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends.data()) != 0) {
        return system_failure(*program, errno);
    }
    Fd ours(ends[0]);
    const Fd theirs(ends[1]);

    posix_spawn_file_actions_t files;
    posix_spawnattr_t attributes;
    posix_spawn_file_actions_init(&files);
    posix_spawnattr_init(&attributes);
    posix_spawn_file_actions_adddup2(&files, theirs.get(), STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&files, theirs.get(), STDOUT_FILENO);
    posix_spawn_file_actions_addclosefrom_np(&files, STDERR_FILENO + 1);
    sigset_t none;
    sigset_t all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&attributes, &none);
    posix_spawnattr_setsigdefault(&attributes, &all);
    posix_spawnattr_setflags(&attributes,
                             POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    std::string path = *program;
    std::string name = user;
    std::array<char *, 3> arguments{path.data(), name.data(), nullptr};
    // This makes no copy of our memory, where passwords are.
    int pidfd = -1;
    const int error =
        pidfd_spawn(&pidfd, path.c_str(), &files, &attributes, arguments.data(), environ);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&files);
    if (error != 0) {
        return system_failure(path, error);
    }
    auto child = std::make_unique<Child>(Fd(pidfd));
    auto ended = loop_.watch(pidfd, EPOLLIN, [this, raw = child.get()](std::uint32_t) {
        std::erase_if(children_, [&](const auto &item) { return item.get() == raw; });
    });
    if (!ended) {
        return std::unexpected(std::move(ended.error()));
    }
    child->ended = std::move(*ended);
    children_.push_back(std::move(child));
    return ours;
}

Result<void> PolkitHelper::check(std::span<const char> answer) {
    if (answer.size() > longest_answer) {
        return failure("This is too long for a password", EINVAL);
    }
    if (std::ranges::contains(answer, '\n') || std::ranges::contains(answer, '\0')) {
        return failure("This has characters that no password can have", EINVAL);
    }
    return {};
}

Result<void> PolkitHelper::answer(std::span<const char> text) {
    if (!attempt_ || !attempt_->asking) {
        return failure("Nothing waits for this answer");
    }
    if (auto valid = check(text); !valid) {
        return valid;
    }
    attempt_->asking = false;
    return send_line(attempt_->socket.get(), text);
}

void PolkitHelper::stop() noexcept {
    // A helper behind the socket ends when nobody listens to it anymore.
    if (const auto attempt = std::exchange(attempt_, nullptr)) {
        attempt->over = true;
    }
    for (const auto &child : children_) {
        child->stop();
    }
}

void PolkitHelper::read(Attempt &attempt) {
    std::array<char, 4096> buffer;
    // Whoever hears of a line may stop this attempt, or destroy the whole object.
    while (!attempt.over) {
        // weak_ptr::lock() is no mutex, and this does not wait.
        // NOLINTNEXTLINE(clang-analyzer-unix.BlockInCriticalSection)
        const auto size = recv(attempt.socket.get(), buffer.data(), buffer.size(), MSG_DONTWAIT);
        if (size < 0 && errno == EINTR) {
            continue;
        }
        if (size < 0 && errno == EAGAIN) {
            return;
        }
        if (size <= 0) {
            end(Outcome::failed);
            return;
        }
        attempt.total += static_cast<std::size_t>(size);
        if (attempt.total > most_bytes) {
            end(Outcome::failed);
            return;
        }
        attempt.received.append(buffer.data(), static_cast<std::size_t>(size));
        std::size_t line_break = 0;
        while (!attempt.over && (line_break = attempt.received.find('\n')) != std::string::npos) {
            const auto line = attempt.received.substr(0, line_break);
            attempt.received.erase(0, line_break + 1);
            take_line(attempt, line);
        }
    }
}

void PolkitHelper::take_line(Attempt &attempt, std::string_view line) {
    const auto word = line.substr(0, line.find(' '));
    const auto text = [&] {
        return clean_honest_line(unescape(line.substr(std::min(word.size() + 1, line.size()))),
                                 limits::text);
    };
    const auto events = events_;
    if (word == "PAM_PROMPT_ECHO_OFF" || word == "PAM_PROMPT_ECHO_ON") {
        attempt.asking = true;
        events->asked(text(), word == "PAM_PROMPT_ECHO_OFF");
    } else if (word == "PAM_TEXT_INFO" || word == "PAM_ERROR_MSG") {
        events->said(text(), word == "PAM_ERROR_MSG");
    } else if (line == "SUCCESS") {
        end(Outcome::accepted);
    } else if (line == "FAILURE") {
        end(Outcome::refused);
    } else {
        end(Outcome::failed);
    }
}

void PolkitHelper::end(Outcome outcome) {
    const auto events = events_;
    // The program is about to end by itself.
    std::exchange(attempt_, nullptr)->over = true;
    events->ended(outcome);
}

} // namespace minnow
