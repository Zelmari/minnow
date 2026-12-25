// with-desktop COMPOSITOR PROGRAM...  Runs a program on a compositor without a
// screen, away from the session it is started in.

#include "support/desktop.hpp"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <sys/wait.h>
#include <unistd.h>

int main(int count, char **arguments) {
    if (count < 3) {
        std::fprintf(stderr, "Usage: with-desktop COMPOSITOR PROGRAM...\n");
        return 2;
    }
    try {
        const auto desktop = minnow::test::Desktop::start(arguments[1], 1);
        if (desktop == nullptr) {
            std::fprintf(stderr, "%s is not installed\n", arguments[1]);
            return 77; // Meson counts this as skipped.
        }
        const pid_t program = fork();
        if (program == 0) {
            setenv("WAYLAND_DISPLAY", desktop->socket(), 1);
            setenv("XDG_RUNTIME_DIR", desktop->folder().c_str(), 1);
            // Running what it is told to run is its purpose.
            execvp(arguments[2], arguments + 2); // NOLINT(clang-analyzer-optin.taint.GenericTaint)
            std::perror(arguments[2]);
            _exit(127);
        }
        int status = 0;
        waitpid(program, &status, 0);
        return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
