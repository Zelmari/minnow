#pragma once

#include "base/error.hpp"
#include "base/fd.hpp"

#include <chrono>
#include <cstdint>
#include <ctime>
#include <functional>
#include <initializer_list>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace minnow {

// Waits for file descriptors and timers on one thread, and sleeps in between.
// Everything created from a loop must be destroyed before it. Callbacks may
// create, restart and destroy anything, including what called them.
class Loop {
  public:
    using Clock = std::chrono::steady_clock;
    using Duration = std::chrono::nanoseconds;
    using Callback = std::function<void()>;
    using Ready = std::function<void(std::uint32_t events)>;

    // Watches a file descriptor for epoll events. It does not own the descriptor.
    class Watch {
      public:
        Watch() noexcept = default;
        Watch(Watch &&other) noexcept;
        Watch &operator=(Watch &&other) noexcept;
        ~Watch();
        void change(std::uint32_t events);
        explicit operator bool() const noexcept { return entry_ != nullptr; }

      private:
        friend Loop;
        struct Entry;
        Watch(Loop &loop, Entry *entry) noexcept : loop_(&loop), entry_(entry) {}
        void stop() noexcept;
        Loop *loop_ = nullptr;
        Entry *entry_ = nullptr;
    };

    // Runs once each time it is started.
    class Timer {
      public:
        Timer(Loop &loop, Callback callback);
        ~Timer();
        Timer(const Timer &) = delete;
        Timer &operator=(const Timer &) = delete;
        // It may run up to slack late, to share a wakeup with something else.
        void start(Duration delay, Duration slack = {});
        void stop() noexcept;
        bool running() const noexcept { return running_; }

      private:
        friend Loop;
        Loop &loop_;
        Callback callback_;
        std::multimap<Clock::time_point, Timer *>::iterator place_{};
        Clock::time_point latest_{};
        bool running_ = false;
    };

    // Runs every time before the loop sleeps, for example to flush a connection.
    // The newest hook runs first, so a connection created before the things that
    // use it sends everything they asked for.
    class Hook {
      public:
        Hook() noexcept = default;
        Hook(Hook &&other) noexcept;
        Hook &operator=(Hook &&other) noexcept;
        ~Hook();

      private:
        friend Loop;
        struct Entry;
        Hook(Loop &loop, Entry *entry) noexcept : loop_(&loop), entry_(entry) {}
        void stop() noexcept;
        Loop *loop_ = nullptr;
        Entry *entry_ = nullptr;
    };

    static Result<std::unique_ptr<Loop>> create();
    ~Loop();
    Loop(const Loop &) = delete;
    Loop &operator=(const Loop &) = delete;

    Result<Watch> watch(int fd, std::uint32_t events, Ready ready);
    // Runs once, as soon as there is something to read. The loop keeps the
    // descriptor until then, so it outlives whoever asked.
    Result<void> once(Fd fd, Callback callback);
    Hook on_prepare(Callback callback);
    // Runs once, before the loop sleeps again.
    void defer(Callback callback);
    // Hears true after everything else, right before the loop looks for something
    // to do and perhaps sleeps, and false when it goes on. For whoever must notice
    // that something hangs. There can be only one.
    void on_sleep(std::function<void(bool asleep)> callback) { on_sleep_ = std::move(callback); }

    // Runs until quit(). Returns the exit code.
    int run();
    void quit(int code = 0) noexcept { exit_code_ = code; }
    // Handles what is ready, or waits up to the limit for something. For tests.
    void turn(Duration limit = Duration::max());
    // Makes every timer due earlier, as if this much time had passed. For tests.
    void skip(Duration time);

  private:
    struct Once {
        Fd fd;
        Callback callback;
        Watch watch{};
    };
    explicit Loop(Fd epoll) noexcept;
    void run_deferred();
    void run_timers();
    std::optional<Duration> sleep_time() const noexcept;

    Fd epoll_;
    std::list<std::unique_ptr<Watch::Entry>> watches_;
    std::list<std::unique_ptr<Hook::Entry>> hooks_;
    std::vector<Callback> deferred_;
    std::function<void(bool)> on_sleep_;
    std::multimap<Clock::time_point, Timer *> timers_; // by the time they are due
    std::optional<int> exit_code_;
    int depth_ = 0;
    std::vector<std::unique_ptr<Once>> once_; // last, because they stop watches
};

// Seconds since 1970. std::time() lags behind by some milliseconds, so what runs at a
// full minute would still get the one before.
std::time_t wall_time() noexcept;

// Runs at a time on the wall clock, also after suspend. When someone changes
// the clock it runs early, with changed = true.
class WallTimer {
  public:
    using Time = std::chrono::system_clock::time_point;
    static Result<std::unique_ptr<WallTimer>> create(Loop &loop,
                                                     std::function<void(bool changed)> callback);
    Result<void> start(Time time);
    void stop() noexcept;

  private:
    WallTimer(Fd fd, std::function<void(bool)> callback) noexcept
        : fd_(std::move(fd)), callback_(std::move(callback)) {}
    void ready();
    Fd fd_;
    std::function<void(bool)> callback_;
    Loop::Watch watch_;
};

// Delivers signals such as SIGTERM through the loop instead of interrupting it.
class Signals {
  public:
    static Result<std::unique_ptr<Signals>> create(Loop &loop, std::initializer_list<int> signals,
                                                   std::function<void(int signal)> callback);
    ~Signals();

  private:
    Signals() noexcept = default;
    Fd fd_;
    std::vector<int> signals_;
    std::function<void(int)> callback_;
    Loop::Watch watch_;
};

} // namespace minnow
