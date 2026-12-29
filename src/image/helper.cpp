#include "image/helper.hpp"
#include "base/pidfd.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace minnow::image {
namespace {

// Requests the helper works on at one time. The rest can still be cancelled.
constexpr std::ptrdiff_t sent_limit = 64;

// Helpers that were stopped, but are still there. That happens if a helper itself
// waits for a drive, such as one with icon themes, and the next would do the same.
constexpr std::ptrdiff_t stuck_limit = 3;

Result<pid_t> spawn(const std::string &program, int socket) {
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attributes;
    posix_spawn_file_actions_init(&files);
    posix_spawnattr_init(&attributes);
    posix_spawn_file_actions_adddup2(&files, socket, STDIN_FILENO);
    posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    sigset_t none;
    sigset_t all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setsigmask(&attributes, &none);
    posix_spawnattr_setsigdefault(&attributes, &all);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    std::string name = "minnow-image";
    std::array<char *, 2> arguments{name.data(), nullptr};
    pid_t pid = 0;
    const int error =
        posix_spawn(&pid, program.c_str(), &files, &attributes, arguments.data(), environ);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&files);
    if (error != 0) {
        return system_failure("Could not start " + program, error);
    }
    return pid;
}

bool send_message(int socket, const std::string &message, int file) {
    iovec data{.iov_base = const_cast<char *>(message.data()), .iov_len = message.size()};
    alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> control{};
    msghdr header{};
    header.msg_iov = &data;
    header.msg_iovlen = 1;
    if (file >= 0) {
        header.msg_control = control.data();
        header.msg_controllen = control.size();
        auto *part = CMSG_FIRSTHDR(&header);
        part->cmsg_level = SOL_SOCKET;
        part->cmsg_type = SCM_RIGHTS;
        part->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(part), &file, sizeof(file));
    }
    return sendmsg(socket, &header, MSG_DONTWAIT | MSG_NOSIGNAL) >= 0;
}

} // namespace

struct Helper::Process {
    ~Process() {
        if (pid > 0) {
            kill(pid, SIGKILL);
            waitpid(pid, nullptr, WNOHANG);
        }
    }
    void stop() {
        stopped = true;
        if (pid > 0) {
            kill(pid, SIGKILL);
        }
    }

    // 0 once it has ended.
    pid_t pid = 0;
    Fd socket;
    Fd pidfd;
    Loop::Watch readable;
    Loop::Watch exited;
    bool full = false;
    bool stopped = false;
    // It asked to run on. See wire::Status.
    bool stays = false;
};

Helper::Helper(Loop &loop, Options options, Done done)
    : loop_(loop), options_(std::move(options)), done_(std::move(done)),
      flush_(loop, [this] { flush(); }), linger_(loop, [this] { release(); }),
      patience_(loop, [this] {
          if (process_) {
              process_->stop();
              lost("The picture took too long to load", Retry::together);
          }
      }) {}

// Only when the shell itself ends. If a dead drive keeps some helpers, the shell
// does not wait for that, and for all of them together no longer than for one.
Helper::~Helper() {
    if (process_) {
        ending_.push_back(std::move(process_));
    }
    for (const auto &process : ending_) {
        process->stop();
    }
    const auto deadline = Loop::Clock::now() + std::chrono::seconds(1);
    for (const auto &process : ending_) {
        const auto left =
            std::chrono::ceil<std::chrono::milliseconds>(deadline - Loop::Clock::now());
        pollfd ended{.fd = process->pidfd.get(), .events = POLLIN, .revents = 0};
        poll(&ended, 1, static_cast<int>(std::max(left.count(), 0L)));
    }
}

void Helper::send(std::uint32_t id, std::string message, Fd file) {
    queue_.push_back({id, std::move(message), std::move(file)});
    if (!flush_.running()) {
        flush_.start({});
    }
}

bool Helper::cancel(std::uint32_t id) {
    return std::erase_if(queue_, [id](const Item &item) { return item.id == id; }) > 0;
}

Result<void> Helper::start() {
    if (std::ranges::count_if(ending_, [](const auto &process) { return process->stopped; }) >=
        stuck_limit) {
        return failure("The image helper waits for a drive that does not respond");
    }
    std::array<int, 2> ends{};
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends.data()) != 0) {
        return system_failure("Could not talk to the image helper", errno);
    }
    auto process = std::make_unique<Process>();
    process->socket.reset(ends[0]);
    const Fd other(ends[1]);
    auto pid = spawn(options_.program, other.get());
    if (!pid) {
        return std::unexpected(std::move(pid.error()));
    }
    process->pid = *pid;
    process->pidfd.reset(pidfd_open(*pid, 0));
    if (!process->pidfd) {
        return system_failure("Could not watch the image helper", errno);
    }
    auto readable = loop_.watch(process->socket.get(), EPOLLIN, [this](std::uint32_t events) {
        process_->full = process_->full && (events & EPOLLOUT) == 0;
        receive();
        if (process_ && !process_->full && !queue_.empty()) {
            flush();
        }
    });
    if (!readable) {
        return std::unexpected(std::move(readable.error()));
    }
    auto exited = loop_.watch(process->pidfd.get(), EPOLLIN,
                              [this, self = process.get()](std::uint32_t) { reaped(self); });
    if (!exited) {
        return std::unexpected(std::move(exited.error()));
    }
    process->readable = std::move(*readable);
    process->exited = std::move(*exited);
    process_ = std::move(process);
    return {};
}

void Helper::flush() {
    if (queue_.empty()) {
        return;
    }
    if (!process_) {
        if (auto started = start(); !started) {
            std::vector<std::uint32_t> ids;
            for (const auto &item : std::exchange(queue_, {})) {
                ids.push_back(item.id);
            }
            answer_all(ids, started.error().message);
            return;
        }
    }
    linger_.stop();
    std::size_t count = 0;
    auto working = std::ranges::count(sent_, false, &Item::waiting);
    while (count < queue_.size() && working < sent_limit) {
        auto &item = queue_[count];
        if (item.alone && !sent_.empty()) {
            break;
        }
        if (!send_message(process_->socket.get(), item.message, item.file.get())) {
            process_->full = errno == EAGAIN;
            // Any other error also ends the connection, which receive() handles.
            break;
        }
        sent_.push_back(std::move(item));
        ++count;
        ++working;
    }
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(count));
    process_->readable.change(process_->full ? EPOLLIN | EPOLLOUT : EPOLLIN);
    if (!patience_.running()) {
        patience_.start(options_.patience, options_.patience / 4);
    }
}

void Helper::receive() {
    while (process_) {
        std::array<char, wire::reply_limit> buffer;
        alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(int))> control;
        iovec data{.iov_base = buffer.data(), .iov_len = buffer.size()};
        msghdr message{};
        message.msg_iov = &data;
        message.msg_iovlen = 1;
        message.msg_control = control.data();
        message.msg_controllen = control.size();
        const ssize_t size =
            recvmsg(process_->socket.get(), &message, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (size < 0 && (errno == EAGAIN || errno == EINTR)) {
            return;
        }
        Answer answer;
        if (size > 0) {
            for (auto *part = CMSG_FIRSTHDR(&message); part != nullptr;
                 part = CMSG_NXTHDR(&message, part)) {
                if (part->cmsg_level == SOL_SOCKET && part->cmsg_type == SCM_RIGHTS) {
                    int fd = -1;
                    std::memcpy(&fd, CMSG_DATA(part), sizeof(fd));
                    answer.pixels.reset(fd);
                }
            }
        }
        if (size < static_cast<ssize_t>(sizeof(wire::Reply)) ||
            (message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0) {
            process_->stop();
            lost("The image helper stopped unexpectedly", Retry::alone);
            return;
        }
        std::memcpy(&answer.reply, buffer.data(), sizeof(answer.reply));
        if (answer.reply.version != wire::version) {
            process_->stop();
            lost("The image helper belongs to another version of Minnow. Restart Minnow",
                 Retry::no);
            return;
        }
        const auto id = answer.reply.id;
        if (answer.reply.status == wire::Status::stay) {
            process_->stays = true;
            linger_.stop();
            continue;
        }
        if (answer.reply.status == wire::Status::leave) {
            process_->stays = false;
            if (sent_.empty()) {
                linger_.start(options_.linger, options_.linger);
            }
            continue;
        }
        if (answer.reply.status == wire::Status::waiting) {
            const auto item = std::ranges::find(sent_, id, &Item::id);
            if (item != sent_.end()) {
                item->waiting = true;
                patience_.start(options_.patience, options_.patience / 4);
            }
            continue;
        }
        if (std::erase_if(sent_, [id](const Item &item) { return item.id == id; }) == 0) {
            continue;
        }
        answer.message.assign(buffer.data() + sizeof(wire::Reply),
                              static_cast<std::size_t>(size) - sizeof(wire::Reply));
        if (sent_.empty()) {
            patience_.stop();
            if (!process_->stays) {
                linger_.start(options_.linger, options_.linger);
            }
        } else {
            patience_.start(options_.patience, options_.patience / 4);
        }
        done_(id, std::move(answer));
    }
}

void Helper::lost(const char *reason, Retry retry) {
    release();
    std::vector<std::uint32_t> ids;
    if (sent_.empty()) {
        // It does not even start, so there is no point in trying the rest.
        for (const auto &item : std::exchange(queue_, {})) {
            ids.push_back(item.id);
        }
    }
    for (auto &item : std::exchange(sent_, {})) {
        if (item.again || retry == Retry::no) {
            ids.push_back(item.id);
            continue;
        }
        item.again = true;
        item.waiting = false;
        item.alone = retry == Retry::alone;
        queue_.push_back(std::move(item));
    }
    if (!queue_.empty()) {
        flush_.start({});
    }
    answer_all(ids, reason);
}

void Helper::release() {
    linger_.stop();
    patience_.stop();
    process_->readable = {};
    process_->socket.reset();
    if (process_->pid > 0) {
        ending_.push_back(std::move(process_));
    }
    process_.reset();
}

void Helper::reaped(const Process *process) {
    if (process_.get() == process) {
        // Its last answers may still be in the socket. The end of those follows.
        waitpid(process_->pid, nullptr, 0);
        process_->pid = 0;
        process_->exited = {};
        return;
    }
    std::erase_if(ending_, [process](const auto &item) {
        if (item.get() != process) {
            return false;
        }
        waitpid(item->pid, nullptr, 0);
        item->pid = 0;
        return true;
    });
}

void Helper::answer_all(const std::vector<std::uint32_t> &ids, const std::string &message) {
    for (const auto id : ids) {
        done_(id, Answer{.reply = {.id = id}, .message = message, .pixels = {}});
    }
}

} // namespace minnow::image
