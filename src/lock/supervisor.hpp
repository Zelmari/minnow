#pragma once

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

// What the lock screen tells its supervisor.
enum class Progress : char { locked = 'l', unlocked = 'u' };
using Report = std::function<void(Progress)>;

// Runs the lock screen in a child process and starts it again when it crashes or
// loses its connection, because the session then stays locked, and somebody has
// to ask for the password. This process is small, does nothing but wait, and
// never sees a key.
//
// run:    the lock screen. Returns an ExitCode. again: it did not end well the
//         last time, so it should leave out what is not needed.
// locked: once, when the desktop can no longer be seen.
// Returns the exit code for this process, in the child as well.
int supervise(const std::function<int(bool again, const Report &report)> &run,
              const std::function<void()> &locked);

} // namespace minnow::lock
