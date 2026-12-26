#include "wayland/activation.hpp"

#include "base/limits.hpp"
#include "wayland/internal.hpp"
#include "wayland/seat.hpp"

namespace minnow::wayland {

struct ActivationToken::Events {
    static void done(ActivationToken &self, const char *token) { self.finish(token); }
    static constexpr xdg_activation_token_v1_listener token{.done = Callback<done>::call};
};

ActivationToken::ActivationToken(Connection &connection, const Window *window, UserAction action,
                                 std::string_view app_id, std::function<void(std::string)> callback)
    : callback_(std::move(callback)), unsupported_(connection.loop(), [this] { finish({}); }) {
    auto &internal = connection.internal();
    auto *manager = internal.manager<xdg_activation_v1>();
    if (manager == nullptr) {
        unsupported_.start({});
        return;
    }
    token_.reset(xdg_activation_v1_get_activation_token(manager));
    xdg_activation_token_v1_add_listener(token_.get(), &Events::token, this);
    if (const auto *seat = internal.seat(action.seat)) {
        xdg_activation_token_v1_set_serial(token_.get(), action.serial, seat->object());
    }
    if (!app_id.empty()) {
        xdg_activation_token_v1_set_app_id(token_.get(), cut(app_id, limits::app_id).c_str());
    }
    if (window != nullptr && window->visible()) {
        xdg_activation_token_v1_set_surface(token_.get(), window->surface());
    }
    xdg_activation_token_v1_commit(token_.get());
}

ActivationToken::~ActivationToken() = default;

void ActivationToken::finish(std::string token) {
    token_.reset();
    // The callback may destroy this.
    const auto callback = std::move(callback_);
    callback(std::move(token));
}

void activate(Window &window, const std::string &token) {
    auto *manager = window.connection().internal().manager<xdg_activation_v1>();
    if (manager != nullptr && window.visible() && token.size() <= limits::name) {
        xdg_activation_v1_activate(manager, token.c_str(), window.surface());
    }
}

} // namespace minnow::wayland
