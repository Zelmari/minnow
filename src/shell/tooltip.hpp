#pragma once

#include "shell/view.hpp"

#include <string_view>

namespace minnow::shell {

enum class Side : std::uint8_t { top, bottom, left, right };

// Where a popup of this size goes: centered on one side of an element, which is
// given in logical pixels of the parent.
wayland::Popup::Options popup_beside(const paint::Rect &element, Side side, double distance,
                                     wayland::Size size);

// The text that appears when the pointer rests on an element.
class Tooltip final : public View {
  public:
    Tooltip(Screen &screen, View &parent, const paint::Rect &element, std::string_view text);
    View &parent() const noexcept { return parent_; }
    void update(const paint::Rect &element, std::string_view text);

  private:
    bool arrange() override;

    View &parent_;
    paint::Rect element_;
    ui::Node *label_ = nullptr;
    wayland::Popup *popup_ = nullptr;
};

} // namespace minnow::shell
