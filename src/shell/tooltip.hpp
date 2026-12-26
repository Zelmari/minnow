#pragma once

#include "shell/placement.hpp"
#include "shell/view.hpp"

#include <memory>

namespace minnow::shell {

// What appears when the pointer rests on an element: a text, or what a function
// of the config makes.
class Tooltip final : public View {
  public:
    Tooltip(Screen &screen, View &parent, const ui::Node &element);
    View &parent() const noexcept { return parent_; }
    // Something about the element has changed. False: make a new one instead.
    bool update(const ui::Node &element);
    // There is nothing to show.
    bool empty() const noexcept;

  private:
    bool arrange() override;
    void follow(const ui::Node &element);

    View &parent_;
    ui::Handle element_;
    paint::Rect place_{};
    Side side_ = Side::bottom;
    double distance_ = 0;
    std::uint32_t callback_ = 0; // 0 if it is a text
    ui::Node *label_ = nullptr;  // for a text
    wayland::Popup *popup_ = nullptr;
    std::shared_ptr<void> content_; // keeps up to date what a function made
};

} // namespace minnow::shell
