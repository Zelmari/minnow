#pragma once

#include "api/ui.hpp"
#include "script/engine.hpp"
#include "script/message.hpp"
#include "shell/view.hpp"

#include <functional>
#include <string>

namespace minnow::shell {

// The message about mistakes in the config, on one monitor. How it looks and
// what it says comes from the config that is running, or from defaults.toml.
class Notice final : public View {
  public:
    struct Events {
        std::function<void()> clicked;
        std::function<void(Notice &)> gone;
    };
    // monitor: a name, or empty for the one where the user works.
    Notice(Screen &screen, std::string monitor, Events events);

    // engine: of the config that is running, or null.
    // own_content: whether to use what the config has for the content.
    void set(const script::Message &message, const api::MistakesOptions &options,
             script::Engine *engine, bool own_content);
    // The config is about to go. What is on screen stays as it is.
    void forget_config();
    const std::string &wanted_monitor() const noexcept { return monitor_; }

  private:
    class Content;
    std::string monitor() const override { return monitor_; }
    bool arrange() override;
    void gone(bool /*by_compositor*/) override { events_.gone(*this); }
    bool wants_blur() const override { return options_.blur; }

    std::string monitor_;
    Events events_;
    api::MistakesOptions options_;
    wayland::LayerWindow *layer_ = nullptr;
};

} // namespace minnow::shell
