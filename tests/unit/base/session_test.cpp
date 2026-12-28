#include "base/session.hpp"

#include <cstdlib>
#include <filesystem>
#include <gtest/gtest.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace minnow {
namespace {

class SessionTest : public ::testing::Test {
  protected:
    SessionTest() {
        std::string name = std::filesystem::temp_directory_path() / "minnow-session-XXXXXX";
        folder = mkdtemp(name.data());
        setenv("XDG_RUNTIME_DIR", folder.c_str(), 1);
        setenv("WAYLAND_DISPLAY", "wayland-7", 1);
    }
    ~SessionTest() override { std::filesystem::remove_all(folder); }

    static bool over(const Fd &lock) {
        pollfd item{.fd = lock.get(), .events = POLLIN, .revents = 0};
        return poll(&item, 1, 0) > 0;
    }
    std::string folder;
};

TEST_F(SessionTest, EveryDisplayHasItsOwnFiles) {
    EXPECT_EQ(display_file(".sock"), folder + "/minnow/wayland-7.sock");
    setenv("WAYLAND_DISPLAY", "/run/my/wayland-0", 1);
    EXPECT_EQ(display_file(".sock"), folder + "/minnow/-run-my-wayland-0.sock");
    setenv("XDG_RUNTIME_DIR", (folder + std::string(100, 'x')).c_str(), 1);
    EXPECT_FALSE(display_file(".sock"));
    EXPECT_FALSE(announce_lock());
    unsetenv("XDG_RUNTIME_DIR");
    EXPECT_FALSE(display_file(".sock"));
    EXPECT_FALSE(announce_lock());
    EXPECT_FALSE(find_lock());
}

TEST_F(SessionTest, OthersSeeALockUntilItsProgramEnds) {
    EXPECT_FALSE(find_lock());
    auto lock = announce_lock();
    ASSERT_TRUE(lock);
    const auto seen = find_lock();
    ASSERT_TRUE(seen);
    EXPECT_FALSE(over(seen));
    setenv("WAYLAND_DISPLAY", "wayland-8", 1);
    EXPECT_FALSE(find_lock());
    setenv("WAYLAND_DISPLAY", "wayland-7", 1);
    lock.reset();
    EXPECT_TRUE(over(seen));
    EXPECT_FALSE(find_lock()); // although the file is still there
    EXPECT_TRUE(std::filesystem::exists(*lock_file()));

    // Another one that crashes.
    int ends[2];
    ASSERT_EQ(pipe(ends), 0);
    const pid_t child = fork();
    if (child == 0) {
        const auto held = announce_lock();
        static_cast<void>(!write(ends[1], held ? "y" : "n", 1));
        pause();
    }
    char answer = 0;
    ASSERT_EQ(read(ends[0], &answer, 1), 1);
    EXPECT_EQ(answer, 'y');
    const auto other = find_lock();
    EXPECT_TRUE(other);
    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
    EXPECT_TRUE(over(other));
    EXPECT_FALSE(find_lock());
    // Nothing is left behind but the file.
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(folder + "/minnow"), {}), 1);
}

} // namespace
} // namespace minnow
