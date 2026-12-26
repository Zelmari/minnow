#include "script/watchdog.hpp"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <ctime>
#include <unistd.h>
#include <utility>

namespace minnow::script::watchdog {

namespace {

// Written by the program, read by the signal handler, on the same thread.
std::atomic<lua_State *> running;
std::atomic<unsigned> call_number;
std::atomic<unsigned> timed_call;
std::atomic<bool> armed;
std::atomic<bool> is_expired;
std::atomic<long> limit_ms;
int depth = 0;
timer_t timer;
pid_t timer_thread = 0;

void stop_script(lua_State *state, lua_Debug *) {
    luaL_error(state,
               "this ran for more than %f seconds, so Minnow stopped it. Look for a loop "
               "that never ends",
               static_cast<double>(limit_ms.load()) / 1000);
}

void arm() noexcept {
    const long ms = limit_ms;
    const itimerspec time{.it_interval = {},
                          .it_value = {.tv_sec = ms / 1000, .tv_nsec = ms % 1000 * 1000000}};
    timer_settime(timer, 0, &time, nullptr);
}

void on_timer(int) {
    const int error = errno;
    if (auto *state = running.load()) {
        const unsigned number = call_number;
        if (timed_call == number) {
            // This is one of the few functions a signal handler may call. The
            // hook stays until the call has ended, so pcall cannot escape it.
            lua_sethook(state, stop_script, LUA_MASKCOUNT, 1);
            is_expired = true;
        }
        timed_call = number;
        arm();
    } else {
        armed = false;
    }
    errno = error;
}

// The timer belongs to one thread, and to one process: a fork starts without.
bool prepare() noexcept {
    const pid_t thread = gettid();
    if (timer_thread == thread) {
        return true;
    }
    struct sigaction action{};
    action.sa_handler = on_timer;
    action.sa_flags = SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigevent event{};
    event.sigev_notify = SIGEV_THREAD_ID;
    event.sigev_signo = SIGVTALRM;
#ifndef sigev_notify_thread_id
#define sigev_notify_thread_id _sigev_un._tid
#endif
    event.sigev_notify_thread_id = thread;
    if (sigaction(SIGVTALRM, &action, nullptr) != 0 ||
        timer_create(CLOCK_THREAD_CPUTIME_ID, &event, &timer) != 0) {
        return false;
    }
    timer_thread = thread;
    armed = false;
    return true;
}

} // namespace

Guard::Guard(lua_State *state, std::chrono::milliseconds limit) noexcept
    : previous_(running.load()) {
    if (depth++ == 0) {
        call_number = call_number + 1;
        const bool same_limit = limit_ms.exchange(limit.count()) == limit.count();
        if (prepare() && (!armed.exchange(true) || !same_limit)) {
            timed_call = call_number.load();
            arm();
        }
    } else if (is_expired) {
        lua_sethook(state, stop_script, LUA_MASKCOUNT, 1);
    }
    running = state;
}

Guard::~Guard() {
    lua_sethook(running, nullptr, 0, 0);
    running = previous_;
    if (--depth == 0) {
        is_expired = false;
    } else if (is_expired) {
        lua_sethook(previous_, stop_script, LUA_MASKCOUNT, 1);
    }
}

bool expired() noexcept {
    return is_expired;
}

lua_State *running_code() noexcept {
    return running;
}

std::chrono::nanoseconds processor_time() noexcept {
    timespec time{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time);
    return std::chrono::seconds(time.tv_sec) + std::chrono::nanoseconds(time.tv_nsec);
}

Coroutine::Coroutine(lua_State *coroutine) noexcept : previous_(running.exchange(coroutine)) {
    lua_sethook(coroutine, is_expired ? stop_script : nullptr, LUA_MASKCOUNT, 1);
}

Coroutine::~Coroutine() {
    lua_sethook(running, nullptr, 0, 0);
    running = previous_;
    if (is_expired) {
        lua_sethook(previous_, stop_script, LUA_MASKCOUNT, 1);
    }
}

} // namespace minnow::script::watchdog
