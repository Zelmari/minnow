#pragma once

#include "shell/view.hpp"

#include <functional>
#include <string>
#include <string_view>

namespace minnow::shell {

// A small message in the corner of the screen, for mistakes in the config. It
// does not use the config, so it also works without one. A click closes it.
class Notice final : public View {
  public:
    // closed: the user has seen it.
    Notice(Screen &screen, std::function<void()> closed);
    void set(std::string_view title, std::string_view text);

  private:
    class Content;
    bool arrange() override;
    void gone(bool /*by_compositor*/) override { closed_(); }

    std::function<void()> closed_;
    ui::Node *title_ = nullptr;
    ui::Node *text_ = nullptr;
    wayland::LayerWindow *layer_ = nullptr;
};

} // namespace minnow::shell
