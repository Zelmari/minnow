#pragma once

#include "base/loop.hpp"
#include "wayland/activation.hpp"
#include "wayland/input.hpp"
#include "wayland/window.hpp"

#include <chrono>
#include <memory>
#include <string>

namespace minnow::shell {

// Tokens that let another program bring its window to the front, because the
// user has just clicked or typed in one of ours. The compositor needs a moment
// to make one, but a program is told about a click at once. So once somebody may
// need them, there is always one from the last click or key.
class ActivationTokens {
  public:
    explicit ActivationTokens(wayland::Connection &connection) noexcept : connection_(connection) {}

    // From now on, clicks and keys prepare one.
    void enable() noexcept { enabled_ = true; }
    void acted(const wayland::Window &window, const wayland::UserAction &action,
               Loop::Clock::time_point now);
    // For one program. Empty if there is none, or if the user has done nothing
    // just now: what happens by itself must not take the focus.
    std::string take(Loop::Clock::time_point now = Loop::Clock::now());

    // An action counts as just now for this long.
    static constexpr auto recent = std::chrono::seconds(1);

  private:
    // Compositors such as Sway forget them after 30 seconds.
    static constexpr auto lifetime = std::chrono::seconds(25);

    wayland::Connection &connection_;
    bool enabled_ = false;
    std::unique_ptr<wayland::ActivationToken> request_;
    std::string token_;
    Loop::Clock::time_point last_action_{}, requested_{}, made_{};
};

} // namespace minnow::shell
