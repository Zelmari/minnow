#include "base/fd.hpp"
#include "base/loop.hpp"
#include "lock/screen.hpp"
#include "lock/supervisor.hpp"
#include "ui/secret.hpp"

#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <string>
#include <string_view>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

using namespace minnow;
using namespace minnow::lock;

constexpr const char *help = R"(Usage: minnow-lock [options]

Locks the screen until the password of the user is typed.

  --background     Returns as soon as the desktop is hidden. Use it to lock
                   before the computer goes to sleep:
                   minnow-lock --background && systemctl suspend
  --ready-fd FD    Writes a line to this file descriptor at that moment.
  --help           Shows this text.

Exit codes: 0 unlocked, or locked with --background. 1 it did not work. 2 wrong
options. 3 the compositor refused, usually because the screen is locked already.
)";

struct Options {
    bool background = false;
    std::optional<int> ready_fd;
};

void complain(const std::string &message) {
    std::fprintf(stderr, "minnow-lock: %s\n", message.c_str());
}

Result<Options> read_options(int count, char **arguments) {
    Options options;
    for (int i = 1; i < count; ++i) {
        const std::string_view name = arguments[i];
        if (name == "--background") {
            options.background = true;
        } else if (name == "--ready-fd") {
            const std::string_view value = i + 1 < count ? arguments[++i] : "";
            int fd = -1;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), fd);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || fd < 0 ||
                fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) {
                return failure("--ready-fd needs the number of an open file descriptor");
            }
            options.ready_fd = fd;
        } else {
            return failure("Unknown option " + std::string(name) + ". Try --help");
        }
    }
    return options;
}

// The program that checks the password.
const char *auth_program() {
#ifdef MINNOW_TEST_LOCK
    // Only in the program for tests.
    if (const char *program = std::getenv("MINNOW_TEST_AUTH")) {
        return program;
    }
#endif
    return MINNOW_AUTH;
}

// Nobody may look into this process, and nothing of it ends up in a file.
void hide() {
#ifndef MINNOW_TEST_LOCK // measured from outside
    prctl(PR_SET_DUMPABLE, 0);
#endif
    const rlimit none{0, 0};
    setrlimit(RLIMIT_CORE, &none);
}

int run_screen(const Report &report) {
    auto loop = Loop::create();
    if (!loop) {
        complain(loop.error().message);
        return exit_failed;
    }
    auto connection = wayland::Connection::connect(**loop);
    if (!connection) {
        complain(connection.error().message);
        return exit_failed;
    }
    const Screen screen(
        **connection, {.auth_program = auth_program(),
                       .locked = [&] { report(Progress::locked); },
                       .ended =
                           [&](Screen::End end) {
                               if (end == Screen::End::unlocked) {
                                   report(Progress::unlocked);
                                   (*loop)->quit(exit_unlocked);
                               } else if (end == Screen::End::refused) {
                                   complain("The compositor did not lock the screen. Another lock "
                                            "screen may be running");
                                   (*loop)->quit(exit_refused);
                               } else {
                                   (*loop)->quit(exit_lost);
                               }
                           },
                       .problem = [](const Error &error) { complain(error.message); }});
    return (*loop)->run();
}

void discard(int fd) {
    if (const Fd nothing(open("/dev/null", O_RDWR | O_CLOEXEC)); nothing) {
        dup2(nothing.get(), fd);
    }
}

// Those who wait until the screen is locked.
class Waiting {
  public:
    void add(int fd) { fds_.emplace_back(fd); }
    void tell() {
        for (const auto &fd : fds_) {
            static_cast<void>(write(fd.get(), "\n", 1));
        }
        leave();
    }
    void leave() { fds_.clear(); }

  private:
    std::vector<Fd> fds_;
};

int run(bool background, Waiting &waiting) {
    // Whoever reads our output is not kept waiting.
    const auto detach = [&] {
        waiting.leave();
        if (background) {
            discard(STDERR_FILENO);
        }
    };
    const auto screen = [&](bool /*again*/, const Report &report) {
        return run_screen([&](Progress progress) {
            report(progress);
            detach();
        });
    };
    return supervise(screen, [&] {
        waiting.tell();
        detach();
    });
}

// Leaves everything else to a child, and returns once the screen is locked.
int run_in_background(Waiting &waiting) {
    std::array<int, 2> ends{};
    if (pipe2(ends.data(), O_CLOEXEC) != 0) {
        complain(std::string("Could not create a pipe: ") + std::strerror(errno));
        return exit_failed;
    }
    Fd ready(ends[0]);
    Fd tell(ends[1]);
    const pid_t child = fork();
    if (child < 0) {
        complain(std::string("Could not start another process: ") + std::strerror(errno));
        return exit_failed;
    }
    if (child == 0) {
        ready.reset();
        setsid();
        discard(STDIN_FILENO);
        discard(STDOUT_FILENO);
        waiting.add(tell.release());
        return run(true, waiting);
    }
    tell.reset();
    waiting.leave();
    char byte = 0;
    ssize_t size = 0;
    do {
        size = read(ready.get(), &byte, 1);
    } while (size < 0 && errno == EINTR);
    if (size == 1) {
        return exit_unlocked;
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) && WEXITSTATUS(status) != 0 ? WEXITSTATUS(status) : exit_failed;
}

} // namespace

int main(int count, char **arguments) {
    if (count == 2 && std::string_view(arguments[1]) == "--help") {
        std::fputs(help, stdout);
        return 0;
    }
    const auto options = read_options(count, arguments);
    if (!options) {
        complain(options.error().message);
        return exit_usage;
    }
    // The pipes to minnow-auth must not get the numbers of these.
    for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
        if (fcntl(fd, F_GETFD) < 0) {
            static_cast<void>(open("/dev/null", O_RDWR));
        }
    }
    hide();
    // The lock stays when the terminal that started it is closed.
    for (const int ignored : {SIGINT, SIGHUP, SIGQUIT, SIGPIPE}) {
        std::signal(ignored, SIG_IGN);
    }
    // Whoever started this may ignore it, and then nobody learns how minnow-auth ended.
    std::signal(SIGCHLD, SIG_DFL);
    if (access(auth_program(), X_OK) != 0) {
        complain(std::string("The screen stays unlocked, because nothing could unlock it again. ") +
                 auth_program() + ": " + std::strerror(errno));
        return exit_failed;
    }
    if (ui::Secret secret; !secret.insert(0, "x")) {
        complain("The screen stays unlocked, because there is no protected memory for the "
                 "password. Raise the limit for locked memory (ulimit -l)");
        return exit_failed;
    }
    Waiting waiting;
    if (options->ready_fd) {
        waiting.add(*options->ready_fd);
    }
    return options->background ? run_in_background(waiting) : run(false, waiting);
}
