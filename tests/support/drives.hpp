#pragma once

#include "base/fd.hpp"

#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <sched.h>
#include <string>
#include <sys/mount.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

namespace minnow::testing {

// File systems that are not on this computer, as far as Minnow can tell.
struct Drives {
    // Never answers. Resetting this descriptor ends it, and then everybody who
    // waits gets an error.
    std::string dead;
    Fd connection;
    // Answers at once. What is in it is gone afterwards.
    std::string live;
};

// Runs in a process of its own, because only there the drives exist.
inline void with_drives(const std::string &folder, const std::function<void(Drives &)> &action) {
    constexpr int impossible = 77;
    Drives drives{.dead = folder + "/dead", .connection = {}, .live = folder + "/live"};
    for (const char *name : {"/dead", "/live", "/live-files", "/live-work"}) {
        std::filesystem::create_directories(folder + name);
    }
    const pid_t child = fork();
    if (child == 0) {
        // Ends the process if even the shell waits for the drive.
        alarm(50);
        const auto user = "0 " + std::to_string(getuid()) + " 1";
        const auto group = "0 " + std::to_string(getgid()) + " 1";
        if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0) {
            _exit(impossible);
        }
        std::ofstream("/proc/self/uid_map") << user;
        std::ofstream("/proc/self/setgroups") << "deny";
        std::ofstream("/proc/self/gid_map") << group;
        // A request goes away if whoever made it is stopped. Reading must not wait then.
        drives.connection.reset(open("/dev/fuse", O_RDWR | O_CLOEXEC | O_NONBLOCK));
        const auto fuse = "fd=" + std::to_string(drives.connection.get()) +
                          ",rootmode=40000,user_id=0,group_id=0";
        const auto overlay = "userxattr,lowerdir=" + folder + "/live,upperdir=" + folder +
                             "/live-files,workdir=" + folder + "/live-work";
        if (!drives.connection ||
            mount("none", drives.dead.c_str(), "fuse", MS_NOSUID | MS_NODEV, fuse.c_str()) != 0 ||
            mount("none", drives.live.c_str(), "overlay", 0, overlay.c_str()) != 0) {
            _exit(impossible);
        }
        action(drives);
        _exit(::testing::Test::HasFailure() ? 1 : 0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    // Nobody may open this one, which makes it hard to delete.
    std::error_code ignored;
    std::filesystem::permissions(folder + "/live-work/work", std::filesystem::perms::owner_all,
                                 ignored);
    if (WIFEXITED(status) && WEXITSTATUS(status) == impossible) {
        GTEST_SKIP() << "This needs user namespaces, FUSE and overlayfs";
    }
    EXPECT_TRUE(WIFEXITED(status)) << "it had to be stopped by signal " << WTERMSIG(status);
    EXPECT_EQ(WEXITSTATUS(status), 0);
}

} // namespace minnow::testing
