#include "shell/scene.hpp"

#include "shell/view.hpp"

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

} // namespace minnow::shell
