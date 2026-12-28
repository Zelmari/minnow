#include "base/loop.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>

namespace minnow {

// Entries outlive their handle while the loop is calling callbacks.
struct Loop::Watch::Entry {
    int fd;
    Ready ready;
    bool stopped = false;
};

struct Loop::Hook::Entry {
    Callback callback;
    bool stopped = false;
};

Loop::Loop(Fd epoll) noexcept : epoll_(std::move(epoll)) {}

Loop::~Loop() = default;

Result<std::unique_ptr<Loop>> Loop::create() {
    Fd epoll(epoll_create1(EPOLL_CLOEXEC));
    if (!epoll) {
        return system_failure("Could not create an event loop", errno);
    }
    return std::unique_ptr<Loop>(new Loop(std::move(epoll)));
}

Result<Loop::Watch> Loop::watch(int fd, std::uint32_t events, Ready ready) {
    auto entry = std::make_unique<Watch::Entry>(fd, std::move(ready));
    epoll_event event{.events = events, .data = {.ptr = entry.get()}};
    if (epoll_ctl(epoll_.get(), EPOLL_CTL_ADD, fd, &event) != 0) {
        return system_failure("Could not watch a file descriptor", errno);
    }
    watches_.push_back(std::move(entry));
    return Watch(*this, watches_.back().get());
}

Result<void> Loop::once(Fd fd, Callback callback) {
    auto item = std::make_unique<Once>(std::move(fd), std::move(callback));
    auto watch = this->watch(item->fd.get(), EPOLLIN, [this, item = item.get()](auto) {
        const auto callback = std::move(item->callback);
        std::erase_if(once_, [&](const auto &other) { return other.get() == item; });
        callback();
    });
    if (!watch) {
        return std::unexpected(std::move(watch.error()));
    }
    item->watch = std::move(*watch);
    once_.push_back(std::move(item));
    return {};
}

Loop::Watch::Watch(Watch &&other) noexcept
    : loop_(other.loop_), entry_(std::exchange(other.entry_, nullptr)) {}

Loop::Watch &Loop::Watch::operator=(Watch &&other) noexcept {
    if (this != &other) {
        stop();
        loop_ = other.loop_;
        entry_ = std::exchange(other.entry_, nullptr);
    }
    return *this;
}

Loop::Watch::~Watch() {
    stop();
}

void Loop::Watch::change(std::uint32_t events) {
    epoll_event event{.events = events, .data = {.ptr = entry_}};
    epoll_ctl(loop_->epoll_.get(), EPOLL_CTL_MOD, entry_->fd, &event);
}

void Loop::Watch::stop() noexcept {
    if (auto *entry = std::exchange(entry_, nullptr)) {
        // This fails harmlessly if the descriptor was closed first.
        epoll_ctl(loop_->epoll_.get(), EPOLL_CTL_DEL, entry->fd, nullptr);
        entry->stopped = true;
        if (loop_->depth_ == 0) {
            loop_->watches_.remove_if([](const auto &item) { return item->stopped; });
        }
    }
}

Loop::Hook Loop::on_prepare(Callback callback) {
    hooks_.push_front(std::make_unique<Hook::Entry>(std::move(callback)));
    return {*this, hooks_.front().get()};
}

Loop::Hook::Hook(Hook &&other) noexcept
    : loop_(other.loop_), entry_(std::exchange(other.entry_, nullptr)) {}

Loop::Hook &Loop::Hook::operator=(Hook &&other) noexcept {
    if (this != &other) {
        stop();
        loop_ = other.loop_;
        entry_ = std::exchange(other.entry_, nullptr);
    }
    return *this;
}

Loop::Hook::~Hook() {
    stop();
}

void Loop::Hook::stop() noexcept {
    if (auto *entry = std::exchange(entry_, nullptr)) {
        entry->stopped = true;
        if (loop_->depth_ == 0) {
            loop_->hooks_.remove_if([](const auto &item) { return item->stopped; });
        }
    }
}

void Loop::defer(Callback callback) {
    deferred_.push_back(std::move(callback));
}

Loop::Timer::Timer(Loop &loop, Callback callback) : loop_(loop), callback_(std::move(callback)) {}

Loop::Timer::~Timer() {
    stop();
}

void Loop::Timer::start(Duration delay, Duration slack) {
    stop();
    const auto due = Clock::now() + std::max(delay, Duration::zero());
    latest_ = due + std::max(slack, Duration::zero());
    place_ = loop_.timers_.emplace(due, this);
    running_ = true;
}

void Loop::Timer::stop() noexcept {
    if (running_) {
        loop_.timers_.erase(place_);
        running_ = false;
    }
}

void Loop::run_deferred() {
    // Work deferred by deferred work waits for the next turn, which comes at once.
    for (const auto &callback : std::exchange(deferred_, {})) {
        callback();
    }
}

void Loop::run_timers() {
    if (timers_.empty()) {
        return;
    }
    // Timers started from here on are due later, so each runs once at most.
    const auto now = Clock::now();
    while (!timers_.empty() && timers_.begin()->first <= now) {
        auto *timer = timers_.begin()->second;
        timer->stop();
        // The callback may destroy its own timer.
        const auto callback = timer->callback_;
        callback();
    }
}

std::optional<Loop::Duration> Loop::sleep_time() const noexcept {
    if (!deferred_.empty()) {
        return Duration::zero();
    }
    if (timers_.empty()) {
        return std::nullopt;
    }
    auto latest = Clock::time_point::max();
    for (const auto &[due, timer] : timers_) {
        if (due >= latest) {
            break;
        }
        latest = std::min(latest, timer->latest_);
    }
    return std::max<Duration>(latest - Clock::now(), Duration::zero());
}

void Loop::skip(Duration time) {
    for (auto &[due, timer] : std::exchange(timers_, {})) {
        timer->latest_ -= time;
        timer->place_ = timers_.emplace(due - time, timer);
    }
}

void Loop::turn(Duration limit) {
    ++depth_;
    run_deferred();
    for (auto hook = hooks_.begin(); hook != hooks_.end(); ++hook) {
        if (!(*hook)->stopped) {
            (*hook)->callback();
        }
    }
    const auto sleep =
        exit_code_ ? Duration::zero() : std::min(limit, sleep_time().value_or(limit));
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(sleep);
    const timespec timeout{.tv_sec = seconds.count(), .tv_nsec = (sleep - seconds).count()};
    std::array<epoll_event, 16> events;
    if (on_sleep_) {
        on_sleep_(true);
    }
    const int count = epoll_pwait2(epoll_.get(), events.data(), events.size(),
                                   sleep == Duration::max() ? nullptr : &timeout, nullptr);
    if (on_sleep_) {
        on_sleep_(false);
    }
    for (int i = 0; i < count; ++i) {
        auto *entry = static_cast<Watch::Entry *>(events[static_cast<std::size_t>(i)].data.ptr);
        if (!entry->stopped) {
            entry->ready(events[static_cast<std::size_t>(i)].events);
        }
    }
    if (!timers_.empty()) {
        // A timer that one of these events started counts on what else it set off.
        run_deferred();
    }
    run_timers();
    if (--depth_ == 0) {
        watches_.remove_if([](const auto &item) { return item->stopped; });
        hooks_.remove_if([](const auto &item) { return item->stopped; });
    }
}

int Loop::run() {
    exit_code_.reset();
    while (!exit_code_) {
        turn();
    }
    return *exit_code_;
}

std::time_t wall_time() noexcept {
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    return now.tv_sec;
}

Result<std::unique_ptr<WallTimer>> WallTimer::create(Loop &loop,
                                                     std::function<void(bool)> callback) {
    Fd fd(timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC));
    if (!fd) {
        return system_failure("Could not create a clock timer", errno);
    }
    auto timer = std::unique_ptr<WallTimer>(new WallTimer(std::move(fd), std::move(callback)));
    auto watch = loop.watch(timer->fd_.get(), EPOLLIN,
                            [self = timer.get()](std::uint32_t) { self->ready(); });
    if (!watch) {
        return std::unexpected(std::move(watch.error()));
    }
    timer->watch_ = std::move(*watch);
    return timer;
}

Result<void> WallTimer::start(Time time) {
    const auto since = time.time_since_epoch();
    const auto seconds = std::chrono::floor<std::chrono::seconds>(since);
    const itimerspec spec{
        .it_interval = {},
        .it_value = {.tv_sec = seconds.count(),
                     .tv_nsec = std::chrono::nanoseconds(since - seconds).count()}};
    if (timerfd_settime(fd_.get(), TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &spec, nullptr) !=
        0) {
        return system_failure("Could not start a clock timer", errno);
    }
    return {};
}

void WallTimer::stop() noexcept {
    const itimerspec off{};
    timerfd_settime(fd_.get(), 0, &off, nullptr);
}

void WallTimer::ready() {
    std::uint64_t count;
    const bool expired = read(fd_.get(), &count, sizeof(count)) == sizeof(count);
    const bool changed = !expired && errno == ECANCELED;
    if (expired || changed) {
        // The callback may destroy this timer.
        const auto callback = callback_;
        callback(changed);
    }
}

Result<std::unique_ptr<Signals>> Signals::create(Loop &loop, std::initializer_list<int> signals,
                                                 std::function<void(int)> callback) {
    auto result = std::unique_ptr<Signals>(new Signals);
    sigset_t set;
    sigemptyset(&set);
    for (const int signal : signals) {
        sigaddset(&set, signal);
    }
    if (sigprocmask(SIG_BLOCK, &set, nullptr) != 0) {
        return system_failure("Could not block signals", errno);
    }
    result->signals_ = signals;
    result->fd_.reset(signalfd(-1, &set, SFD_NONBLOCK | SFD_CLOEXEC));
    if (!result->fd_) {
        return system_failure("Could not receive signals", errno);
    }
    result->callback_ = std::move(callback);
    auto watch = loop.watch(result->fd_.get(), EPOLLIN, [self = result.get()](std::uint32_t) {
        signalfd_siginfo info;
        const auto callback = self->callback_;
        if (read(self->fd_.get(), &info, sizeof(info)) == sizeof(info)) {
            callback(static_cast<int>(info.ssi_signo));
        }
    });
    if (!watch) {
        return std::unexpected(std::move(watch.error()));
    }
    result->watch_ = std::move(*watch);
    return result;
}

Signals::~Signals() {
    sigset_t set;
    sigemptyset(&set);
    for (const int signal : signals_) {
        sigaddset(&set, signal);
    }
    sigprocmask(SIG_UNBLOCK, &set, nullptr);
}

} // namespace minnow
