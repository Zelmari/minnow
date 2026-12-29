#include "lock/supervisor.hpp"

#include "base/fd.hpp"
#include "lock/complain.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <optional>
#include <poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace minnow::lock {
namespace {

using Clock = std::chrono::steady_clock;

// Somebody else may have locked the session, or the compositor is gone.
constexpr int most_refusals = 8;
// Before it was ever locked, whoever started it can deal with the problem.
constexpr int most_starts = 3;
constexpr int longest_pause = 10; // times Job::pause
constexpr auto long_enough = std::chrono::minutes(1);
// For a process that was killed. More only helps if a file system comes back.
constexpr int end_wait = 1000; // milliseconds

// How a run went.
struct Outcome {
    std::optional<int> code; // none if it crashed or was killed
    bool asked = false;      // for the lock
    bool locked = false;
    bool unlocked = false;
    bool hung = false;
};

void set_timer(int timer, Loop::Duration time) {
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(time);
    const itimerspec spec{
        .it_interval = {},
        .it_value = {.tv_sec = seconds.count(), .tv_nsec = (time - seconds).count()}};
    timerfd_settime(timer, 0, &spec, nullptr);
}

// Returns true when the child has ended, and false when it hangs. The pipe alone
// cannot tell, because children of the child may still have the other end.
bool listen(int pipe, int process, int timer, const std::function<void(Progress)> &report) {
    std::array<pollfd, 3> watched{{{.fd = pipe, .events = POLLIN, .revents = 0},
                                   {.fd = process, .events = POLLIN, .revents = 0},
                                   {.fd = timer, .events = POLLIN, .revents = 0}}};
    while (watched[0].fd >= 0 || watched[1].fd >= 0) {
        if (poll(watched.data(), watched.size(), -1) < 0) {
            continue;
        }
        char byte = 0;
        if ((watched[0].revents & POLLIN) != 0 && read(pipe, &byte, 1) == 1) {
            report(static_cast<Progress>(byte));
        } else if (watched[1].revents != 0) {
            return true;
        } else if (watched[2].revents != 0) {
            return false;
        } else if (watched[0].revents != 0) {
            watched[0].fd = -1;
        }
    }
    return true;
}

std::optional<int> end_code(pid_t child, int options) {
    int status = 0;
    pid_t ended = 0;
    do {
        ended = waitpid(child, &status, options);
    } while (ended < 0 && errno == EINTR);
    return ended == child && WIFEXITED(status) ? std::optional(WEXITSTATUS(status)) : std::nullopt;
}

// What the supervisor does during one run.
Outcome watch_over(pid_t child, int pipe, int timer, const Fd &connection,
                   const std::function<void()> &locked, const std::function<void()> &visible) {
    Outcome outcome;
    const Fd process(static_cast<int>(syscall(SYS_pidfd_open, child, 0)));
    const bool ended = listen(pipe, process.get(), timer, [&](Progress progress) {
        outcome.asked = true;
        outcome.unlocked = progress == Progress::unlocked;
        if (progress == Progress::locked) {
            outcome.locked = true;
            locked();
        } else if (outcome.unlocked) {
            visible();
        }
    });
    if (!ended) {
        outcome.hung = true;
        complain("the lock screen hangs");
        kill(child, SIGKILL);
        pollfd end{.fd = process.get(), .events = POLLIN, .revents = 0};
        poll(&end, 1, end_wait);
    }
    // Also closes the copies that its own children still have.
    shutdown(connection.get(), SHUT_RDWR);
    outcome.code = end_code(child, ended ? 0 : WNOHANG);
    return outcome;
}

} // namespace

int supervise(const Job &job) {
    bool was_locked = false;
    bool hidden = false;
    // Once a run has asked for the lock and ended without the answer.
    bool may_be_locked = false;
    int failures = 0;
    int refusals = 0; // in a row
    int hangs = 0;
    const auto locked = [&] {
        was_locked = true;
        if (!std::exchange(hidden, true)) {
            job.locked();
        }
    };
    const auto visible = [&] {
        if (std::exchange(hidden, false) && job.visible) {
            job.visible();
        }
    };
    for (;;) {
        Outcome outcome{.code = exit_failed};
        const auto started = Clock::now();
        if (Fd connection = job.connect()) {
            std::array<int, 2> ends{-1, -1};
            const bool connected = pipe2(ends.data(), O_CLOEXEC) == 0;
            Fd from_child(ends[0]);
            Fd to_parent(ends[1]);
            const Fd timer(timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC));
            const pid_t child = connected && timer ? fork() : -1;
            if (child < 0) {
                // Better without a supervisor than without a lock screen.
                return job.run({.again = true,
                                .alone = true,
                                .connection = std::move(connection),
                                .report =
                                    [&](Progress progress) {
                                        if (progress == Progress::locked) {
                                            locked();
                                        } else if (progress == Progress::unlocked) {
                                            visible();
                                        }
                                    },
                                .busy = [](bool) {}});
            }
            if (child == 0) {
                from_child.reset();
                return job.run({.again = failures > 0,
                                .alone = hangs > 1,
                                .connection = std::move(connection),
                                .report =
                                    [&](Progress progress) {
                                        const char byte = static_cast<char>(progress);
                                        static_cast<void>(!write(to_parent.get(), &byte, 1));
                                    },
                                .busy =
                                    [&](bool busy) {
                                        set_timer(timer.get(),
                                                  busy ? job.patience : Loop::Duration::zero());
                                    }});
            }
            to_parent.reset();
            outcome = watch_over(child, from_child.get(), timer.get(), connection, locked, visible);
        } else {
            visible();
        }
        hangs += outcome.hung ? 1 : 0;
        const auto code = outcome.code;
        if (outcome.locked && code == exit_refused) {
            visible(); // the compositor has ended a lock that it had granted
        }
        if (outcome.unlocked || code == exit_unlocked) {
            return exit_unlocked;
        }
        const bool refused = code && *code != exit_lost;
        may_be_locked = may_be_locked || was_locked || (outcome.asked && !refused);
        failures = Clock::now() - started > long_enough ? 1 : failures + 1;
        refusals = refused ? refusals + 1 : 0;
        if (may_be_locked ? refusals >= most_refusals : refused || failures >= most_starts) {
            return refused ? *code : exit_failed;
        }
        complain("the lock screen has ended, starting it again");
        std::this_thread::sleep_for(job.pause * std::min(failures - 1, longest_pause));
    }
}

} // namespace minnow::lock
