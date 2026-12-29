#include "base/fd.hpp"
#include "base/loop.hpp"
#include "base/session.hpp"
#include "lock/complain.hpp"
#include "lock/config_look.hpp"
#include "lock/screen.hpp"
#include "lock/supervisor.hpp"
#include "script/problem.hpp"
#include "ui/secret.hpp"

#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <sys/epoll.h>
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
  --config FILE    What it looks like. Without this, lock.lua in the config folder
                   of Minnow, usually ~/.config/minnow. If there is none, or it has
                   a mistake, a plain lock screen appears. Try your file out with:
                   minnow check ~/.config/minnow/lock.lua
  --ready-fd FD    Writes a line to this file descriptor at that moment.
  --unlock-fd FD   Unlocks without a password when something can be read from this
                   file descriptor. Whoever can write there can unlock.
  --help           Shows this text.
  --version        Shows the version.

Exit codes: 0 unlocked, or locked with --background. 1 it did not work. 2 wrong
options. 3 the compositor refused, usually because the screen is locked already.
)";

struct Options {
    bool background = false;
    std::optional<int> ready_fd;
    std::optional<int> unlock_fd;
    std::filesystem::path config; // empty: nobody knows where it could be
    bool config_wanted = false;   // it was given, so it should exist
};

std::filesystem::path usual_config() {
    const auto folder = [](const char *name) {
        const char *value = std::getenv(name);
        return std::filesystem::path(value == nullptr || *value != '/' ? "" : value);
    };
    if (const auto config = folder("XDG_CONFIG_HOME"); !config.empty()) {
        return config / "minnow/lock.lua";
    }
    const auto home = folder("HOME");
    return home.empty() ? home : home / ".config/minnow/lock.lua";
}

Result<Options> read_options(int count, char **arguments) {
    Options options;
    options.config = usual_config();
    for (int i = 1; i < count; ++i) {
        const std::string_view name = arguments[i];
        if (name == "--background") {
            options.background = true;
        } else if (name == "--config") {
            std::error_code error;
            const char *file = i + 1 < count ? arguments[++i] : "";
            options.config = std::filesystem::absolute(file, error);
            options.config_wanted = true;
            if (*file == '\0' || error) {
                return failure("--config needs a file");
            }
        } else if (name == "--ready-fd" || name == "--unlock-fd") {
            const std::string_view value = i + 1 < count ? arguments[++i] : "";
            int fd = -1;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), fd);
            if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || fd < 0 ||
                fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) {
                return failure(std::string(name) + " needs the number of an open file descriptor");
            }
            (name == "--ready-fd" ? options.ready_fd : options.unlock_fd) = fd;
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

// The program that reads pictures. Empty: the installed one.
std::string image_program() {
#ifdef MINNOW_TEST_LOCK
    if (const char *program = std::getenv("MINNOW_IMAGE")) {
        return program;
    }
#endif
    return {};
}

// Nobody may look into this process, and nothing of it ends up in a file.
void hide() {
#ifndef MINNOW_TEST_LOCK // measured from outside
    prctl(PR_SET_DUMPABLE, 0);
#endif
    const rlimit none{0, 0};
    setrlimit(RLIMIT_CORE, &none);
}

// Fonts, the settings of Fontconfig and compose sequences can come from the home
// folder. Whoever waits for a network drive that is gone waits forever.
void leave_home() {
    for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME",
                             "XCOMPOSEFILE", "FONTCONFIG_FILE", "FONTCONFIG_PATH"}) {
        unsetenv(name);
    }
}

// Whoever started this may have set a limit with which the screen can be locked, but
// no password checked.
bool enough_files() {
    constexpr rlim_t enough = 64;
    rlimit files{};
    if (getrlimit(RLIMIT_NOFILE, &files) != 0 || files.rlim_cur >= enough) {
        return true;
    }
    files.rlim_cur = enough;
    return files.rlim_max >= enough && setrlimit(RLIMIT_NOFILE, &files) == 0;
}

int run_screen(const Options &options, Run run) {
    // One that hangs keeps the password from being typed, and then the supervisor
    // starts another one that needs less. The last one has no such limit, because
    // nothing could take its place.
    const bool plain = run.again || options.config.empty();
    if (run.alone) {
        leave_home();
    } else {
        run.busy(true);
    }
    auto loop = Loop::create();
    if (!loop) {
        complain(loop.error().message);
        return exit_failed;
    }
    auto connection = wayland::Connection::connect(**loop, std::move(run.connection));
    if (!connection) {
        complain(connection.error().message);
        return exit_failed;
    }
    std::function<std::unique_ptr<Look>(shell::Toolkit &)> look;
    Screen *shown = nullptr;
    Loop::Watch unlock;
    const auto listen_for_unlock = [&] {
        if (!options.unlock_fd) {
            return;
        }
        auto watched = (*loop)->watch(*options.unlock_fd, EPOLLIN, [&](auto) {
            char byte = 0;
            const auto size = read(*options.unlock_fd, &byte, 1);
            if (size > 0) {
                shown->unlock();
            }
            if (size > 0 || size == 0 || (errno != EAGAIN && errno != EINTR)) {
                unlock = {}; // the program at the other end may have ended
            }
        });
        if (watched) {
            unlock = std::move(*watched);
        } else {
            complain(watched.error().message);
        }
    };
    if (!run.alone) {
        (*loop)->on_sleep([&](bool asleep) { run.busy(!asleep); });
    }
    if (!plain) {
        // Looks at the disk only after the lock was requested.
        look = [&](shell::Toolkit &toolkit) -> std::unique_ptr<Look> {
            std::error_code error;
            if (!options.config_wanted && !std::filesystem::exists(options.config, error)) {
                return nullptr;
            }
            return config_look(
                toolkit,
                {.folder = options.config.parent_path().string(),
                 .file = options.config.filename().string(),
                 .problem = [](const script::Problem &problem) { complain(problem.text()); },
                 .print = [](std::string_view text) { complain(text); },
                 .broken = [&] { shown->use_built_in_look(); }});
        };
    }
    Screen screen(**connection,
                  {.auth_program = auth_program(),
                   .images = {.helper = image_program()},
                   .look = std::move(look),
                   .asked =
                       [&] {
                           run.report(Progress::asked);
                           listen_for_unlock();
                       },
                   .locked = [&] { run.report(Progress::locked); },
                   .ended =
                       [&](Screen::End end) {
                           if (end == Screen::End::unlocked) {
                               run.report(Progress::unlocked);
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
    shown = &screen;
    return (*loop)->run();
}

void discard(int fd) {
    if (const Fd nothing(open("/dev/null", O_RDWR | O_CLOEXEC)); nothing) {
        dup2(nothing.get(), fd);
    }
}

// Gives a descriptor with the number of the usual output one of its own, because that
// output is replaced, and nothing else that is written there may get to the reader.
int keep_apart(int fd) {
    if (fd > STDERR_FILENO) {
        return fd;
    }
    const int apart = fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    discard(fd);
    return apart;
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

int run(const Options &options, Waiting &waiting) {
    Fd announced;
    const pid_t supervisor = getpid();
    // Whoever reads our output is not kept waiting.
    const auto detach = [&] {
        waiting.leave();
        if (options.background) {
            discard(STDERR_FILENO);
        }
    };
    return supervise({.connect =
                          [] {
                              auto socket = wayland::Connection::open_socket();
                              if (!socket) {
                                  complain(socket.error().message);
                              }
                              return socket ? std::move(*socket) : Fd();
                          },
                      .run =
                          [&](Run run) {
                              // One that hangs may outlive the lock, and must not keep it
                              // announced.
                              if (getpid() != supervisor) {
                                  announced.reset();
                              }
                              run.report = [&, tell = std::move(run.report)](Progress progress) {
                                  tell(progress);
                                  if (progress != Progress::asked) {
                                      detach();
                                  }
                              };
                              return run_screen(options, std::move(run));
                          },
                      .locked =
                          [&] {
                              announced = announce_lock();
                              waiting.tell();
                              detach();
                          },
                      .visible = [&] { announced.reset(); }});
}

// Leaves everything else to a child, and returns once the screen is locked.
int run_in_background(const Options &options, Waiting &waiting) {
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
        return run(options, waiting);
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
    if (count == 2 && std::string_view(arguments[1]) == "--version") {
        std::fputs("minnow-lock " MINNOW_VERSION "\n", stdout);
        return 0;
    }
    never_wait_for_readers();
    auto options = read_options(count, arguments);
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
    // With this, libwayland would write down every key.
    unsetenv("WAYLAND_DEBUG");
    // The lock stays when the terminal that started it is closed, and nothing that
    // happens there stops the program.
    for (const int ignored : {SIGINT, SIGHUP, SIGQUIT, SIGPIPE, SIGTSTP, SIGTTOU}) {
        std::signal(ignored, SIG_IGN);
    }
    // Whoever started this may ignore it, and then nobody learns how minnow-auth ended.
    std::signal(SIGCHLD, SIG_DFL);
    if (access(auth_program(), X_OK) != 0) {
        complain(std::string("The screen stays unlocked, because nothing could unlock it again. ") +
                 auth_program() + ": " + std::strerror(errno));
        return exit_failed;
    }
    if (!enough_files()) {
        complain("The screen stays unlocked, because too few files may be open to unlock it again. "
                 "Raise the limit (ulimit -n)");
        return exit_failed;
    }
    if (ui::Secret secret; !secret.insert(0, "x")) {
        complain("The screen stays unlocked, because there is no protected memory for the "
                 "password. Raise the limit for locked memory (ulimit -l)");
        return exit_failed;
    }
    Waiting waiting;
    if (options->ready_fd) {
        waiting.add(keep_apart(*options->ready_fd));
    }
    if (options->unlock_fd) {
        options->unlock_fd = keep_apart(*options->unlock_fd);
    }
    return options->background ? run_in_background(*options, waiting) : run(*options, waiting);
}
