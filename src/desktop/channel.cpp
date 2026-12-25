#include "desktop/channel.hpp"

#include "base/limits.hpp"

#include <array>
#include <cerrno>
#include <cstring>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/un.h>

namespace minnow::desktop {

namespace {

constexpr std::string_view i3_magic = "i3-ipc";
constexpr std::size_t i3_header = i3_magic.size() + 2 * sizeof(std::uint32_t);

} // namespace

Channel::Channel(Loop &loop, Fd fd, Framing framing, Handler handler) noexcept
    : fd_(std::move(fd)), framing_(framing), handler_(std::move(handler)), failure_(loop, [this] {
          const auto closed = std::move(handler_.closed);
          closed();
      }) {}

Channel::~Channel() {
    if (destroyed_) {
        *destroyed_ = true;
    }
}

Result<std::unique_ptr<Channel>> Channel::connect(Loop &loop, const std::string &path,
                                                  Framing framing, Handler handler) {
    sockaddr_un address{.sun_family = AF_UNIX, .sun_path = {}};
    if (path.size() >= sizeof(address.sun_path)) {
        return failure("The socket path " + path + " is too long");
    }
    std::memcpy(address.sun_path, path.data(), path.size());
    Fd fd(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    // A Unix socket connects at once, or fails with EAGAIN if too many wait.
    if (!fd ||
        ::connect(fd.get(), reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0) {
        return system_failure("Could not connect to " + path, errno);
    }
    auto channel =
        std::unique_ptr<Channel>(new Channel(loop, std::move(fd), framing, std::move(handler)));
    auto watch = loop.watch(channel->fd_.get(), EPOLLIN,
                            [self = channel.get()](std::uint32_t events) { self->ready(events); });
    if (!watch) {
        return std::unexpected(std::move(watch.error()));
    }
    channel->watch_ = std::move(*watch);
    return channel;
}

int Channel::peer() const noexcept {
    ucred credentials{};
    socklen_t size = sizeof(credentials);
    return getsockopt(fd_.get(), SOL_SOCKET, SO_PEERCRED, &credentials, &size) == 0
               ? credentials.pid
               : 0;
}

void Channel::send(std::string_view message, std::uint32_t type) {
    if (!watch_) {
        return;
    }
    const bool idle = output_.empty();
    if (framing_ == Framing::i3) {
        const auto size = static_cast<std::uint32_t>(message.size());
        output_ += i3_magic;
        output_.append(reinterpret_cast<const char *>(&size), sizeof(size));
        output_.append(reinterpret_cast<const char *>(&type), sizeof(type));
    }
    output_ += message;
    if (framing_ == Framing::lines) {
        output_ += '\n';
    }
    if (!(idle ? flush() : output_.size() <= limits::message)) {
        fail();
    }
}

bool Channel::flush() {
    while (!output_.empty()) {
        const auto count = ::send(fd_.get(), output_.data(), output_.size(), MSG_NOSIGNAL);
        if (count >= 0) {
            output_.erase(0, static_cast<std::size_t>(count));
        } else if (errno == EAGAIN) {
            break;
        } else if (errno != EINTR) {
            return false;
        }
    }
    watch_.change(output_.empty() ? EPOLLIN : EPOLLIN | EPOLLOUT);
    return true;
}

// The callback runs later, so whoever called send() is not surprised by it.
void Channel::fail() {
    watch_ = {};
    output_.clear();
    failure_.start({});
}

void Channel::ready(std::uint32_t events) {
    if ((events & EPOLLOUT) != 0 && !flush()) {
        fail();
        return;
    }
    if ((events & ~static_cast<std::uint32_t>(EPOLLOUT)) == 0) {
        return;
    }
    bool destroyed = false;
    destroyed_ = &destroyed;
    const bool more = receive();
    if (destroyed) {
        return;
    }
    destroyed_ = nullptr;
    if (!more && watch_) {
        fail();
    }
}

// False at the end of the connection. The caller checks whether the channel
// still exists.
bool Channel::receive() {
    // The callback may destroy the channel, and with it the original.
    const auto callback = handler_.message;
    // Reading stops after a while, so a flood cannot keep the loop busy.
    for (int i = 0; i < 16; ++i) {
        std::array<char, std::size_t{16} << 10> buffer;
        const auto count = recv(fd_.get(), buffer.data(), buffer.size(), 0);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0 && errno == EAGAIN) {
            return true;
        }
        if (count <= 0) {
            if (count == 0 && framing_ == Framing::whole) {
                const auto message = std::move(input_);
                input_.clear();
                callback(0, message);
            }
            return false;
        }
        input_.append(buffer.data(), static_cast<std::size_t>(count));
        const auto *destroyed = destroyed_;
        if (!take_messages(callback)) {
            return false;
        }
        if (*destroyed || !watch_) {
            return true;
        }
        if (static_cast<std::size_t>(count) < buffer.size()) {
            return true;
        }
    }
    return true;
}

// False if the input is malformed or a message too large.
bool Channel::take_messages(const MessageCallback &callback) {
    if (framing_ == Framing::whole) {
        return input_.size() <= limits::compositor_message;
    }
    const auto *destroyed = destroyed_;
    std::size_t start = 0;
    for (;;) {
        const auto rest = std::string_view(input_).substr(start);
        std::string_view body;
        std::uint32_t type = 0;
        std::size_t size = 0;
        if (framing_ == Framing::lines) {
            const auto end = rest.find('\n', searched_);
            if (end == std::string_view::npos) {
                searched_ = rest.size();
                break;
            }
            body = rest.substr(0, end);
            size = end + 1;
        } else {
            if (!rest.starts_with(i3_magic.substr(0, rest.size()))) {
                return false;
            }
            if (rest.size() < i3_header) {
                break;
            }
            std::uint32_t length;
            std::memcpy(&length, rest.data() + i3_magic.size(), sizeof(length));
            std::memcpy(&type, rest.data() + i3_magic.size() + sizeof(length), sizeof(type));
            if (length > limits::compositor_message) {
                return false;
            }
            size = i3_header + length;
            if (rest.size() < size) {
                break;
            }
            body = rest.substr(i3_header, length);
        }
        callback(type, body);
        if (*destroyed || !watch_) {
            return true;
        }
        searched_ = 0;
        start += size;
    }
    input_.erase(0, start);
    if (input_.empty() && input_.capacity() > 4096) {
        // The first answer is far larger than what follows.
        std::string().swap(input_);
    }
    return input_.size() <= limits::compositor_message + i3_header;
}

} // namespace minnow::desktop
