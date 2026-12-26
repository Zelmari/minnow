#pragma once

#include <chrono>
#include <lua.hpp>

// Stops Lua code that runs too long, without slowing down code that does not.
//
// A timer that counts processor time is set when Lua starts and nothing else
// happens. It never wakes a sleeping program, so it can stay set. If it goes off
// and Lua is still in the same call, a hook interrupts that call. The time
// between two calls costs one comparison, not a system call.
namespace minnow::script::watchdog {

// Around every call into Lua from outside.
class Guard {
  public:
    Guard(lua_State *state, std::chrono::milliseconds limit) noexcept;
    ~Guard();
    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;

  private:
    lua_State *previous_;
};

// Coroutines have hooks of their own, so the watchdog must know which one runs.
class Coroutine {
  public:
    explicit Coroutine(lua_State *coroutine) noexcept;
    ~Coroutine();
    Coroutine(const Coroutine &) = delete;
    Coroutine &operator=(const Coroutine &) = delete;

  private:
    lua_State *previous_;
};

// Whether what runs now has taken too long and is being stopped. Hooks do not
// interrupt C++ code, nor Lua code that runs because a hook raised an error.
bool expired() noexcept;

// The Lua code that runs right now, or null. A signal handler may call this.
lua_State *running_code() noexcept;

// How much processor time this thread has used.
std::chrono::nanoseconds processor_time() noexcept;

} // namespace minnow::script::watchdog
