#include "lock/complain.hpp"

#include "base/fd.hpp"

#include <array>
#include <cstdio>
#include <fcntl.h>
#include <functional>
#include <gtest/gtest.h>
#include <string>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace minnow::lock {
namespace {

// Runs something whose output is this descriptor. Returns how it ended.
int run(int output, const std::function<void()> &action) {
    const pid_t child = fork();
    if (child == 0) {
        alarm(20); // Ends it if it waits.
        dup2(output, STDERR_FILENO);
        action();
        _exit(0);
    }
    int status = -1;
    waitpid(child, &status, 0);
    return status;
}

std::string read_some(int from) {
    std::string text(200, '\0');
    text.resize(
        static_cast<std::size_t>(std::max<ssize_t>(read(from, text.data(), text.size()), 0)));
    return text;
}

TEST(Complain, NeverWaitsForAPipe) {
    for (const bool prepared : {true, false}) {
        std::array<int, 2> ends{};
        ASSERT_EQ(pipe2(ends.data(), O_CLOEXEC), 0);
        const Fd reader(ends[0]);
        const Fd writer(ends[1]);
        EXPECT_EQ(run(writer.get(),
                      [&] {
                          if (prepared) {
                              never_wait_for_readers();
                          }
                          complain("first");
                          for (int i = 0; i < 300; ++i) {
                              complain(std::string(1000, 'x'));
                          }
                      }),
                  0);
        EXPECT_TRUE(read_some(reader.get()).starts_with("minnow-lock: first\nminnow-lock: xxx"));
        EXPECT_EQ(fcntl(writer.get(), F_GETFL) & O_NONBLOCK, 0) << "others share it";
    }
}

TEST(Complain, NeverWaitsForASocket) {
    std::array<int, 2> ends{};
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends.data()), 0);
    const Fd reader(ends[0]);
    const Fd writer(ends[1]);
    EXPECT_EQ(run(writer.get(),
                  [] {
                      never_wait_for_readers();
                      complain("first");
                      for (int i = 0; i < 1000; ++i) {
                          complain(std::string(1000, 'x'));
                      }
                  }),
              0);
    EXPECT_TRUE(read_some(reader.get()).starts_with("minnow-lock: first\n"));
}

TEST(Complain, NorDoesAnythingElseThatWrites) {
    std::array<int, 2> ends{};
    ASSERT_EQ(pipe2(ends.data(), O_CLOEXEC), 0);
    const Fd reader(ends[0]);
    const Fd writer(ends[1]);
    EXPECT_EQ(run(writer.get(),
                  [] {
                      never_wait_for_readers();
                      for (int i = 0; i < 300; ++i) {
                          std::fputs(std::string(1000, 'x').c_str(), stderr);
                      }
                  }),
              0);
}

TEST(Complain, AddsToAFile) {
    const Fd file(open(testing::TempDir().c_str(), O_TMPFILE | O_RDWR | O_CLOEXEC, 0600));
    ASSERT_TRUE(file);
    ASSERT_EQ(write(file.get(), "before\n", 7), 7);
    EXPECT_EQ(run(file.get(),
                  [] {
                      never_wait_for_readers();
                      complain("after");
                  }),
              0);
    lseek(file.get(), 0, SEEK_SET);
    EXPECT_EQ(read_some(file.get()), "before\nminnow-lock: after\n");
}

} // namespace
} // namespace minnow::lock
