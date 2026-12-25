#include "shell/notice.hpp"

#include <algorithm>

namespace minnow::shell {

class Notice::Content final : public Scene {
  public:
    explicit Content(Notice &notice) : Scene(notice.screen().toolkit()), notice_(notice) {}

    bool handle(ui::Node & /*node*/, std::uint32_t /*callback*/,
                const ui::Event & /*event*/) override {
        notice_.close();
        return true;
    }

  private:
    Notice &notice_;
};

Notice::Notice(Screen &screen, std::function<void()> closed)
    : View(screen), closed_(std::move(closed)) {
    using ui::Prop;
    using ui::Value;
    auto content = std::make_unique<Content>(*this);
    auto &elements = screen.toolkit().elements;
    auto &root = content->tree().root();
    root.set(Prop::background, Value::color({0x2a, 0x1c, 0x20, 0xff}));
    root.set(Prop::border_color, Value::color({0xc0, 0x50, 0x58, 0xff}));
    root.set(Prop::border_width, Value::number(1));
    root.set(Prop::radius, Value::number(8));
    auto *button = root.append(elements.create(ui::Type::button));
    button->set(Prop::on_click, Value::callback(1));
    button->set(Prop::padding, Value::edges({12, 16, 12, 16}));
    auto *column = button->append(elements.create(ui::Type::column));
    column->set(Prop::gap, Value::number(6));
    column->set(Prop::color, Value::color({0xf4, 0xe8, 0xe8, 0xff}));
    title_ = column->append(elements.create(ui::Type::text));
    title_->set(Prop::weight, Value::number(700));
    text_ = column->append(elements.create(ui::Type::text));
    text_->set(Prop::wrap, Value::choice(ui::Wrap::word));
    text_->set(Prop::max_lines, Value::number(12));
    text_->set(Prop::max_width, Value::number(520));

    auto layer = std::make_unique<wayland::LayerWindow>(
        screen.connection(), *this,
        wayland::LayerWindow::Options{.name = "minnow-message",
                                      .layer = wayland::Layer::overlay,
                                      .anchors = {.top = true, .right = true},
                                      .margins = {.top = 12, .right = 12},
                                      .size = {1, 1}});
    layer_ = layer.get();
    set_window(std::move(layer));
    set_scene(std::move(content));
}

void Notice::set(std::string_view title, std::string_view text) {
    title_->set(ui::Prop::text, ui::Value::text(title));
    text_->set(ui::Prop::text, ui::Value::text(text));
    text_->set(ui::Prop::visible, ui::Value::boolean(!text.empty()));
    rearrange();
}

bool Notice::arrange() {
    const auto limit = room();
    const auto wanted = scene()->tree().content_size(static_cast<float>(limit.width),
                                                     static_cast<float>(limit.height));
    auto options = layer_->options();
    options.size = {std::clamp(static_cast<int>(wanted.x), 1, limit.width),
                    std::clamp(static_cast<int>(wanted.y), 1, limit.height)};
    if (options == layer_->options()) {
        return false;
    }
    static_cast<void>(layer_->change(options));
    return true;
}

} // namespace minnow::shell
