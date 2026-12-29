#pragma once

#include "base/fd.hpp"
#include "base/loop.hpp"

#include <functional>

namespace minnow::lock {

// How minnow-lock ends, for scripts.
enum ExitCode : int {
    exit_unlocked = 0, // or locked, with --background
    exit_failed = 1,
    exit_usage = 2,
    exit_refused = 3, // the compositor did not allow it, usually because the screen is locked
    exit_lost = 4,    // only between the lock screen and its supervisor
};

// What the lock screen tells its supervisor. After it has asked for the lock, the
// session may be locked, even if it does not live to hear the answer.
enum class Progress : char { asked = 'a', locked = 'l', unlocked = 'u' };

// What one run of the lock screen gets from its supervisor.
struct Run {
    // It did not end well the last time, so it should leave out what is not needed.
    bool again = false;
    // Even so, one has hung, or nobody can watch this one. It should not touch files
    // of the user, which may be on a network drive that is gone.
    bool alone = false;
    Fd connection; // to the compositor, still unused
    std::function<void(Progress)> report;
    // From busy(true) until busy(false), the supervisor counts the time, and ends
    // the run if that takes too long. Each call starts anew. This wakes nobody.
    std::function<void(bool)> busy;
};

struct Job {
    // Opens a new connection for each run. Empty if there is no compositor.
    std::function<Fd()> connect;
    // The lock screen. Returns an ExitCode.
    std::function<int(Run run)> run;
    // The desktop can no longer be seen. That holds while a run is started again.
    std::function<void()> locked;
    // It can be seen again: somebody has unlocked it, the compositor has ended the lock, or
    // it is gone and the next one may already show another. Comes at once, even if the run
    // then hangs.
    std::function<void()> visible{};
    // For how long a run may be busy.
    Loop::Duration patience = std::chrono::seconds(5);
    // Before a new run, longer after each one that did not end well.
    Loop::Duration pause = std::chrono::seconds(1);
};

// Runs the lock screen in a child process and starts it again when it crashes,
// hangs or loses its connection, because the session then stays locked, and
// somebody has to ask for the password. This process is small, does nothing but
// wait, and never sees a key.
//
// Not even SIGKILL ends a process that waits for a file system that is gone. The
// supervisor keeps the connection to the compositor open too, so that it can end
// at least that. Otherwise nobody else could show a lock screen.
//
// Returns the exit code for this process, in the child as well.
int supervise(const Job &job);

} // namespace minnow::lock
