#include "shell/tooltip.hpp"

#include "shell/convert.hpp"

#include <algorithm>
#include <cmath>

namespace minnow::shell {

wayland::Popup::Options popup_beside(const paint::Rect &element, Side side, double distance,
                                     wayland::Size size) {
    using To = wayland::Popup::Side;
    const int space = static_cast<int>(std::lround(distance));
    wayland::Popup::Options options{.size = size, .anchor = around(element)};
    switch (side) {
    case Side::top:
        options.attach = options.extend = To::top;
        options.offset_y = -space;
        break;
    case Side::bottom:
        options.attach = options.extend = To::bottom;
        options.offset_y = space;
        break;
    case Side::left:
        options.attach = options.extend = To::left;
        options.offset_x = -space;
        break;
    case Side::right:
        options.attach = options.extend = To::right;
        options.offset_x = space;
        break;
    }
    return options;
}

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
    const auto limit = room();
    const auto wanted = scene()->tree().content_size(static_cast<float>(limit.width),
                                                     static_cast<float>(limit.height));
    const wayland::Size size{std::max(static_cast<int>(wanted.x), 1),
                             std::max(static_cast<int>(wanted.y), 1)};
    const auto before = popup_->options();
    auto options = popup_beside(element_, Side::bottom, 4, size);
    if (options == before) {
        return false;
    }
    static_cast<void>(popup_->change(options));
    return size != before.size;
}

} // namespace minnow::shell
