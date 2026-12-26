#include "shell/scene.hpp"

#include "shell/view.hpp"

#include <algorithm>

namespace minnow::shell {

Scene::Scene(Toolkit &toolkit)
    : timer_(toolkit.loop, [this] { tree_.wake(Loop::Clock::now()); }),
      tree_(toolkit.elements, *this) {}

Scene::~Scene() = default;

void Scene::request_frame() {
    // Without a window, the first frame comes when it gets one.
    if (view_) {
        view_->window().request_frame();
    }
}

void Scene::wake_at(std::optional<ui::Time> time) {
    if (time) {
        timer_.start(*time - Loop::Clock::now());
    } else {
        timer_.stop();
    }
}

void Scene::cursor_changed(ui::Cursor cursor) {
    if (view_) {
        view_->show_cursor(cursor);
    }
}

void Scene::tooltip_changed(ui::Node *node, std::string_view text) {
    if (view_) {
        view_->show_tooltip(node, text);
    }
}

void Scene::copy(std::string_view text, bool primary) {
    if (view_ && !primary) {
        view_->screen().copy(text);
    }
}

void Scene::request_paste(bool primary) {
    if (view_ && !primary) {
        view_->screen().paste(*view_);
    }
}

void Scene::text_input_changed(const ui::TextInput &input) {
    if (view_) {
        view_->show_text_input(input);
    }
}

void Scene::closed() {
    if (view_) {
        view_->faded_out();
    }
}

wayland::Size content_size(Scene &scene, wayland::Size room) {
    const auto size =
        scene.tree().content_size(static_cast<float>(room.width), static_cast<float>(room.height));
    return {std::clamp(static_cast<int>(size.x), 1, room.width),
            std::clamp(static_cast<int>(size.y), 1, room.height)};
}

} // namespace minnow::shell
