#pragma once

#include "wayland/input.hpp"
#include "wayland/window.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>

struct xdg_activation_token_v1;

namespace minnow::wayland {

// Asks for a token that lets another program take the focus. Give it to a
// program you start in XDG_ACTIVATION_TOKEN, or to a running one through D-Bus.
class ActivationToken {
  public:
    // The compositor may give out a token that does nothing, for example without
    // a recent user action. The callback gets an empty text if it cannot give
    // out tokens at all, and runs once, from the loop.
    ActivationToken(Connection &connection, const Window *window, UserAction action,
                    std::string_view app_id, std::function<void(std::string token)> callback);
    ~ActivationToken();
    ActivationToken(const ActivationToken &) = delete;
    ActivationToken &operator=(const ActivationToken &) = delete;

  private:
    struct Events;
    void finish(std::string token);
    Owned<xdg_activation_token_v1> token_;
    std::function<void(std::string)> callback_;
    Loop::Timer unsupported_;
};

// Uses a token that another program gave to us, to focus one of our windows.
void activate(Window &window, const std::string &token);

} // namespace minnow::wayland
