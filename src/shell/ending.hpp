#pragma once

#include "base/error.hpp"
#include "base/loop.hpp"

#include <memory>

namespace minnow::shell {

// Ends the program on SIGTERM and SIGINT. Normally the loop does that, in good
// order. If it does not get to it within a second, because something in the
// program hangs, the program ends at once. There can be only one of these.
class Ending {
  public:
    static Result<std::unique_ptr<Ending>> create(Loop &loop);
    ~Ending();
    Ending(const Ending &) = delete;
    Ending &operator=(const Ending &) = delete;

    // Whether a signal has come, even if the loop has not heard of it.
    static bool asked() noexcept;

  private:
    explicit Ending(Loop &loop) noexcept : loop_(loop) {}
    void end();
    Loop &loop_;
    Loop::Watch watch_;
};

} // namespace minnow::shell
