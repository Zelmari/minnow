#include "shell/tooltip.hpp"

#include "shell/placement.hpp"

namespace minnow::shell {

Tooltip::Tooltip(Screen &screen, View &parent, const paint::Rect &element, std::string_view text)
    : View(screen), parent_(parent), element_(element) {
    auto scene = std::make_unique<Scene>(screen.toolkit());
    using ui::Prop;
    using ui::Value;
    auto &root = scene->tree().root();
    root.set(Prop::background, Value::color({0x20, 0x20, 0x28, 0xf0}));
    root.set(Prop::radius, Value::number(6));
    root.set(Prop::padding, Value::edges({4, 8, 4, 8}));
    label_ = root.append(screen.toolkit().elements.create(ui::Type::text));
    label_->set(Prop::color, Value::color({0xf0, 0xf0, 0xf4, 0xff}));
    label_->set(Prop::wrap, Value::choice(ui::Wrap::word));
    label_->set(Prop::max_width, Value::number(400));
    label_->set(Prop::text, Value::text(text));
    auto popup =
        std::make_unique<wayland::Popup>(parent.window(), *this, wayland::Popup::Options{});
    popup_ = popup.get();
    popup->set_input_area(std::vector<wayland::Area>{});
    set_window(std::move(popup));
    set_scene(std::move(scene));
}

void Tooltip::update(const paint::Rect &element, std::string_view text) {
    element_ = element;
    label_->set(ui::Prop::text, ui::Value::text(text));
    rearrange();
}

bool Tooltip::arrange() {
    const auto size = content_size(*scene(), room());
    const auto before = popup_->options();
    auto options = popup_beside(element_, Side::bottom, 4, size);
    if (options == before) {
        return false;
    }
    static_cast<void>(popup_->change(options));
    return size != before.size;
}

} // namespace minnow::shell
