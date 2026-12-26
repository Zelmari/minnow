#include "lock/supervisor.hpp"

#include "base/fd.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fcntl.h>
#include <optional>
#include <poll.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace minnow::lock {
namespace {

using Clock = std::chrono::steady_clock;

// Somebody else may have locked the session, or the compositor is gone.
constexpr int most_refusals = 8;
// Before it was ever locked, whoever started it can deal with the problem.
constexpr int most_starts = 3;
constexpr int longest_pause = 10; // seconds
constexpr auto long_enough = std::chrono::minutes(1);

// Returns when the child has ended. The pipe alone cannot tell, because children
// of the child may still have the other end.
void listen(int pipe, pid_t child, const Report &report) {
    const Fd process(static_cast<int>(syscall(SYS_pidfd_open, child, 0)));
    std::array<pollfd, 2> watched{{{.fd = pipe, .events = POLLIN, .revents = 0},
                                   {.fd = process.get(), .events = POLLIN, .revents = 0}}};
    while (watched[0].fd >= 0 || watched[1].fd >= 0) {
        if (poll(watched.data(), watched.size(), -1) < 0) {
            continue;
        }
        char byte = 0;
        if ((watched[0].revents & POLLIN) != 0 && read(pipe, &byte, 1) == 1) {
            report(static_cast<Progress>(byte));
        } else if (watched[1].revents != 0) {
            return;
        } else if (watched[0].revents != 0) {
            watched[0].fd = -1;
        }
    }
}

} // namespace

int supervise(const std::function<int(bool, const Report &)> &run,
              const std::function<void()> &locked) {
    bool was_locked = false;
    int failures = 0;
    for (;;) {
        std::array<int, 2> ends{-1, -1};
        const bool connected = pipe2(ends.data(), O_CLOEXEC) == 0;
        Fd from_child(ends[0]);
        Fd to_parent(ends[1]);
        const auto started = Clock::now();
        const pid_t child = connected ? fork() : -1;
        if (child < 0) {
            // Better without a supervisor than without a lock screen.
            return run(failures > 0, [&](Progress progress) {
                if (progress == Progress::locked && !std::exchange(was_locked, true)) {
                    locked();
                }
            });
        }
        if (child == 0) {
            from_child.reset();
            return run(failures > 0, [&](Progress progress) {
                const char byte = static_cast<char>(progress);
                static_cast<void>(write(to_parent.get(), &byte, 1));
            });
        }
        to_parent.reset();
        bool unlocked = false;
        listen(from_child.get(), child, [&](Progress progress) {
            unlocked = progress == Progress::unlocked;
            if (progress == Progress::locked && !std::exchange(was_locked, true)) {
                locked();
            }
        });
        int status = 0;
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
        }
        const std::optional<int> code =
            WIFEXITED(status) ? std::optional(WEXITSTATUS(status)) : std::nullopt;
        if (unlocked || code == exit_unlocked) {
            return exit_unlocked;
        }
        failures = Clock::now() - started > long_enough ? 1 : failures + 1;
        const bool refused = code && *code != exit_lost;
        const int most = !was_locked ? (refused ? 1 : most_starts) : most_refusals;
        if ((refused || !was_locked) && failures >= most) {
            return refused ? *code : exit_failed;
        }
        std::fprintf(stderr, "minnow-lock: the lock screen has ended, starting it again\n");
        std::this_thread::sleep_for(std::chrono::seconds(std::min(failures - 1, longest_pause)));
    }
}

} // namespace minnow::lock
