#include "shell/activation.hpp"

#include <utility>

namespace minnow::shell {

void ActivationTokens::acted(const wayland::Window &window, const wayland::UserAction &action,
                             Loop::Clock::time_point now) {
    if (!enabled_ || !connection_.supports(wayland::Protocol::activation)) {
        return;
    }
    last_action_ = now;
    // One for each second of typing is enough.
    if ((request_ || !token_.empty()) && now - requested_ < recent) {
        return;
    }
    requested_ = now;
    // The old token stays until the new one is here, for a key that starts
    // something when it is pressed.
    request_ = std::make_unique<wayland::ActivationToken>(connection_, &window, action, "",
                                                          [this](std::string token) {
                                                              token_ = std::move(token);
                                                              made_ = requested_;
                                                              request_.reset();
                                                          });
}

std::string ActivationTokens::take(Loop::Clock::time_point now) {
    if (now - last_action_ > recent || now - made_ > lifetime) {
        return {};
    }
    return std::exchange(token_, {});
}

} // namespace minnow::shell
