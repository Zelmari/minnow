#pragma once

#include <algorithm>
#include <csignal>
#include <fcntl.h>
#include <linux/openat2.h>
#include <sched.h>
#include <string>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace minnow::testing {

// Processes that mount and unmount something all the time, where nobody else sees it.
// Meanwhile the kernel often does not follow a path without waiting, although it
// remembers it.
class Mounting {
  public:
    // The folder must have nothing mounted in it.
    explicit Mounting(const std::string &folder) {
        for (int i = 0; i < 6; ++i) {
            const pid_t child = fork();
            if (child == 0) {
                run(folder.c_str());
            }
            if (child > 0) {
                children_.push_back(child);
            }
        }
    }
    ~Mounting() {
        for (const pid_t child : children_) {
            kill(child, SIGKILL);
            waitpid(child, nullptr, 0);
        }
    }
    Mounting(const Mounting &) = delete;
    Mounting &operator=(const Mounting &) = delete;

    // Not where user namespaces are forbidden.
    bool running() const {
        return std::ranges::any_of(children_, [](pid_t child) {
            siginfo_t ended{};
            return waitid(P_PID, static_cast<id_t>(child), &ended, WEXITED | WNOHANG | WNOWAIT) ==
                       0 &&
                   ended.si_pid == 0;
        });
    }
    // Whether the kernel fails to follow a path at this moment.
    static bool disturbs(const char *path) {
        open_how how{};
        how.flags = O_PATH | O_CLOEXEC;
        how.resolve = RESOLVE_CACHED;
        const auto file = static_cast<int>(syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof(how)));
        if (file >= 0) {
            close(file);
        }
        return file < 0;
    }

  private:
    [[noreturn]] static void run(const char *folder) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) {
            _exit(1);
        }
        while (mount(folder, folder, nullptr, MS_BIND, nullptr) == 0) {
            umount2(folder, MNT_DETACH);
        }
        _exit(1);
    }

    std::vector<pid_t> children_;
};

} // namespace minnow::testing
