#include "shell/notice.hpp"

#include "shell/config_scene.hpp"
#include "shell/placement.hpp"

#include <utility>

namespace minnow::shell {

using ui::Prop;
using ui::Value;

class Notice::Content final : public ConfigScene {
  public:
    Content(Notice &notice, const script::Message &message, script::Engine *engine,
            bool own_content)
        : ConfigScene(notice.screen().toolkit(), engine), notice_(notice) {
        auto &root = tree().root();
        tree().use(engine ? engine->elements()->defaults() : nullptr, ui::Surface::mistakes);
        root.set(Prop::on_click, Value::callback(1)); // see handle()
        if (engine && own_content) {
            content_ = engine->elements()->fill_message(
                root, [message](lua_State *state) { return script::push_message(state, message); });
        }
        if (content_) {
            return;
        }
        auto &elements = notice.screen().toolkit().elements;
        auto *title = root.append(elements.create(ui::Type::text));
        title->set(Prop::text, Value::text(message.title));
        title->set(Prop::weight, Value::number(static_cast<float>(notice.options_.title_weight)));
        if (!message.text.empty()) {
            root.append(elements.create(ui::Type::text))
                ->set(Prop::text, Value::text(message.text));
        }
    }

    bool handle(ui::Node &node, std::uint32_t callback, const ui::Event &event) override {
        const bool handled = &node == &tree().root() || ConfigScene::handle(node, callback, event);
        if (event.handler == Prop::on_click) {
            notice_.events_.clicked();
        }
        return handled;
    }

  private:
    Notice &notice_;
};

Notice::Notice(Screen &screen, std::string monitor, Events events)
    : View(screen), monitor_(std::move(monitor)), events_(std::move(events)) {
    auto layer = std::make_unique<wayland::LayerWindow>(screen.connection(), *this,
                                                        wayland::LayerWindow::Options{});
    layer_ = layer.get();
    set_window(std::move(layer));
}

void Notice::set(const script::Message &message, const api::MistakesOptions &options,
                 script::Engine *engine, bool own_content) {
    options_ = options;
    set_scene(std::make_unique<Content>(*this, message, engine, own_content));
}

void Notice::forget_config() {
    static_cast<Content *>(scene())->stop();
}

bool Notice::arrange() {
    const auto before = layer_->options();
    auto now = place(options_, room(),
                     [this](wayland::Size room) { return content_size(*scene(), room); });
    now.name = "minnow-message";
    now.monitor = monitor_;
    now.around = shadow_room({}, before.around);
    if (now == before) {
        return false;
    }
    static_cast<void>(layer_->change(now));
    return now.size != before.size || now.anchors != before.anchors;
}

} // namespace minnow::shell
