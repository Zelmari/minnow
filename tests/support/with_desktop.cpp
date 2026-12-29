// with-desktop [--shared|--card] COMPOSITOR PROGRAM...  Runs a program on a compositor
// without a screen, away from the session it is started in. With --shared, the
// compositor draws with a software renderer that can share pictures, and with --card,
// it uses the graphics card.

#include "support/desktop.hpp"

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>

int main(int count, char **arguments) {
    using Drawing = minnow::test::Desktop::Drawing;
    const std::string_view first = count > 1 ? arguments[1] : "";
    const auto drawing = first == "--card"     ? Drawing::card
                         : first == "--shared" ? Drawing::shared
                                               : Drawing::cpu;
    if (drawing == Drawing::shared && !minnow::test::Desktop::can_share()) {
        std::fprintf(stderr, "This needs /dev/udmabuf, and the headers of wlroots at build time\n");
        return 77;
    }
    if (drawing != Drawing::cpu) {
        arguments++;
        count--;
    }
    if (count < 3) {
        std::fprintf(stderr, "Usage: with-desktop [--shared|--card] COMPOSITOR PROGRAM...\n");
        return 2;
    }
    try {
        const auto desktop = minnow::test::Desktop::start(arguments[1], 1, nullptr, false, drawing);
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
