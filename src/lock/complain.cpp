#include "lock/complain.hpp"

#include "base/fd.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace minnow::lock {

void never_wait_for_readers() noexcept {
    struct stat info{};
    if (fstat(STDERR_FILENO, &info) != 0 || (!S_ISFIFO(info.st_mode) && !S_ISCHR(info.st_mode))) {
        return;
    }
    // Opened again, because O_NONBLOCK counts for everybody who shares an open file.
    const Fd own(open("/proc/self/fd/2", O_WRONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC));
    if (own) {
        dup2(own.get(), STDERR_FILENO);
    }
}

void complain(std::string_view message) {
    const std::string line = "minnow-lock: " + std::string(message) + "\n";
    // The journal is a socket, which cannot be opened again.
    if (send(STDERR_FILENO, line.data(), line.size(), MSG_DONTWAIT | MSG_NOSIGNAL) >= 0 ||
        errno != ENOTSOCK) {
        return;
    }
    // A pipe that is ready takes at least this much.
    pollfd output{.fd = STDERR_FILENO, .events = POLLOUT, .revents = 0};
    if (poll(&output, 1, 0) == 1 && (output.revents & POLLOUT) != 0) {
        static_cast<void>(
            !write(STDERR_FILENO, line.data(), std::min<std::size_t>(line.size(), PIPE_BUF)));
    }
}

} // namespace minnow::lock
