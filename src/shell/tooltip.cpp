#include "shell/tooltip.hpp"

#include "script/element.hpp"

#include <utility>

namespace minnow::shell {
namespace {

using ui::Prop;
using ui::Value;

Side side_of(const ui::Node &element, const View &window) {
    switch (element.get(Prop::tooltip_side).choice<ui::TooltipSide>()) {
    case ui::TooltipSide::top:
        return Side::top;
    case ui::TooltipSide::bottom:
        return Side::bottom;
    case ui::TooltipSide::left:
        return Side::left;
    case ui::TooltipSide::right:
        return Side::right;
    case ui::TooltipSide::auto_:
        break;
    }
    return window.inward();
}

// 0 if the tooltip is a text.
std::uint32_t callback_of(const ui::Node &element) {
    const auto &tooltip = element.get(Prop::tooltip);
    return tooltip.kind() == Value::Kind::callback ? tooltip.index() : 0;
}

} // namespace

class Tooltip::Content final : public Scene {
  public:
    Content(Toolkit &toolkit, View &parent) : Scene(toolkit), parent_(parent) {}
    void complain(std::string_view place, std::string message) override {
        parent_.scene()->complain(place, std::move(message));
    }
    void fill_row(ui::Node &list, std::uint32_t callback, std::size_t index,
                  ui::Node &row) override {
        if (made) {
            made->fill_row(list, callback, index, row);
        }
    }
    std::shared_ptr<script::Content> made; // keeps up to date what a function made

  private:
    View &parent_;
};

Tooltip::Tooltip(Screen &screen, View &parent, const ui::Node &element)
    : View(screen), parent_(parent), element_(element.handle()), callback_(callback_of(element)) {
    auto scene = std::make_unique<Content>(screen.toolkit(), parent);
    auto &content = *scene;
    auto popup =
        std::make_unique<wayland::Popup>(parent.window(), *this, wayland::Popup::Options{});
    popup_ = popup.get();
    popup->set_input_area(std::vector<wayland::Area>{});
    set_window(std::move(popup));
    set_scene(std::move(scene));
    auto &box = this->scene()->tree().root();
    follow(element);
    if (callback_ != 0) {
        content.made = parent.scene()->fill_tooltip(callback_, box);
    } else {
        label_ = box.append(screen.toolkit().elements.create(ui::Type::text));
        label_->set(Prop::text, Value::text(element.get(Prop::tooltip).text()));
    }
}

// Takes over how the element wants its tooltip.
void Tooltip::follow(const ui::Node &element) {
    place_ = element.box();
    side_ = side_of(element, parent_);
    distance_ = static_cast<double>(element.get(Prop::tooltip_distance).number());
    auto &tree = scene()->tree();
    element.style_tooltip(tree.root());
    tree.use(element.tree()->defaults(), ui::Surface::tooltip);
}

bool Tooltip::update(const ui::Node &element) {
    if (element.handle() != element_ || callback_of(element) != callback_) {
        return false;
    }
    if (label_) {
        label_->set(Prop::text, Value::text(element.get(Prop::tooltip).text()));
    }
    follow(element);
    rearrange();
    return true;
}

bool Tooltip::empty() const noexcept {
    const auto &box = scene()->tree().root();
    return box.child_count() == 0 || (label_ && label_->text().empty());
}

bool Tooltip::arrange() {
    if (empty()) {
        return false; // it is about to go
    }
    const auto size = content_size(*scene(), room());
    const auto before = popup_->options();
    auto options = popup_beside(place_, side_, distance_, size);
    options.around = shadow_room({}, before.around);
    if (options == before) {
        return false;
    }
    static_cast<void>(popup_->change(options));
    return size != before.size;
}

} // namespace minnow::shell
