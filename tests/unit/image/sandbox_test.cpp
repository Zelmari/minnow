#include "files.hpp"
#include "image/program/sandbox.hpp"

#include <cerrno>
#include <fcntl.h>
#include <functional>
#include <gtest/gtest.h>
#include <linux/landlock.h>
#include <pthread.h>
#include <sched.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace minnow::image {
namespace {

// Runs it in a process of its own and returns how that ended: the exit code,
// or 1000 plus the signal.
int run(const std::function<int()> &action) {
    const pid_t child = fork();
    if (child == 0) {
        _exit(action());
    }
    int status = 0;
    waitpid(child, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1000 + WTERMSIG(status);
}

bool has_landlock() {
    return syscall(__NR_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION) >= 1;
}

TEST(Sandbox, DecodersCanOnlyCompute) {
    const TemporaryFolder files;
    const auto secret = files.write("secret", "x");
    EXPECT_EQ(run([&] {
                  const int before = open(secret.c_str(), O_RDONLY);
                  confine_decoder();
                  int wrong = 0;
                  const auto expect_refused = [&wrong](long result) {
                      ++wrong;
                      if (result >= 0) {
                          _exit(wrong);
                      }
                  };
                  expect_refused(open(secret.c_str(), O_RDONLY));
                  expect_refused(open("/etc/passwd", O_RDONLY));
                  expect_refused(open((files.path() + "/new").c_str(), O_WRONLY | O_CREAT, 0600));
                  expect_refused(socket(AF_INET, SOCK_STREAM, 0));
                  expect_refused(socket(AF_UNIX, SOCK_STREAM, 0));
                  expect_refused(unlink(secret.c_str()));
                  expect_refused(kill(getppid(), 0));
                  expect_refused(fork());
                  expect_refused(execl("/bin/true", "true", nullptr));
                  expect_refused(memfd_create("x", 0));
                  void *code = mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                  expect_refused(code == MAP_FAILED ? -1 : 0);
                  void *data = mmap(nullptr, 4096, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                  expect_refused(mprotect(data, 4096, PROT_READ | PROT_EXEC));
                  // Descriptors of the main process are closed.
                  expect_refused(before >= 0 ? fcntl(before, F_GETFD) : 0);
                  return 0;
              }),
              0);
}

TEST(Sandbox, DecodersCanStillDoTheirWork) {
    EXPECT_EQ(run([] {
                  confine_decoder();
                  // Threads, which librsvg uses for filters.
                  pthread_t thread;
                  if (pthread_create(
                          &thread, nullptr, [](void *) -> void * { return nullptr; }, nullptr) !=
                          0 ||
                      pthread_join(thread, nullptr) != 0) {
                      return 1;
                  }
                  std::vector<char> memory(std::size_t{100} << 20, 'x');
                  if (memory.back() != 'x') {
                      return 2;
                  }
                  // Text in drawings needs fonts.
                  if (has_landlock() && access("/etc/fonts/fonts.conf", R_OK) == 0 &&
                      open("/etc/fonts/fonts.conf", O_RDONLY) < 0) {
                      return 3;
                  }
                  return 0;
              }),
              0);
}

TEST(Sandbox, EndlessWorkIsStopped) {
    const auto worked = [] {
        rusage usage;
        getrusage(RUSAGE_CHILDREN, &usage);
        return static_cast<double>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) +
               static_cast<double>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
    };
    const double before = worked();
    EXPECT_EQ(run([] {
                  confine_decoder();
                  for (volatile unsigned i = 0;; i = i + 1) {
                  }
                  return 0;
              }),
              1000 + SIGXCPU);
    EXPECT_NEAR(worked() - before, 6, 1);
}

TEST(Sandbox, ASmallShareEndsSooner) {
    EXPECT_EQ(run([] {
                  confine_decoder(Share::small);
                  for (volatile unsigned i = 0;; i = i + 1) {
                  }
                  return 0;
              }),
              1000 + SIGPROF);
}

#ifndef __SANITIZE_ADDRESS__
TEST(Sandbox, MemoryIsLimited) {
    const auto allocate = [](std::size_t bytes) {
        return mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) !=
               MAP_FAILED;
    };
    EXPECT_EQ(run([&] {
                  confine_decoder(Share::small);
                  return allocate(64 << 20) && !allocate(128 << 20) ? 0 : 1;
              }),
              0);
    EXPECT_EQ(run([] {
                  confine_decoder();
                  for (int i = 0; i < 64; ++i) {
                      if (mmap(nullptr, 64 << 20, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED) {
                          return errno == ENOMEM ? 0 : 1;
                      }
                  }
                  return 2;
              }),
              0);
}
#endif

TEST(Sandbox, RestrictsTheMainProcessToItsFolder) {
    if (!has_landlock()) {
        GTEST_SKIP() << "This kernel has no Landlock";
    }
    const TemporaryFolder files;
    files.write("cache/a", "x");
    files.write("other/a", "x");
    EXPECT_EQ(run([&] {
                  if (!restrict_files({{"/"}, {files.path() + "/cache", true}})) {
                      return 1;
                  }
                  const auto create = [&](const std::string &name) {
                      return open((files.path() + name).c_str(), O_WRONLY | O_CREAT, 0600);
                  };
                  const auto read = [&](const std::string &name) {
                      return open((files.path() + name).c_str(), O_RDONLY);
                  };
                  if (create("/cache/b") < 0 || unlink((files.path() + "/cache/a").c_str()) != 0) {
                      return 2;
                  }
                  if (read("/other/a") < 0) {
                      return 3;
                  }
                  if (create("/other/b") >= 0 || create("/other/a") >= 0 ||
                      unlink((files.path() + "/other/a").c_str()) == 0) {
                      return 4;
                  }
                  return execl("/bin/true", "true", nullptr) == 0 ? 5 : 0;
              }),
              0);
}

} // namespace
} // namespace minnow::image
