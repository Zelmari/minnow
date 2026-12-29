#include "shell/config_scene.hpp"

#include "script/binding.hpp"

#include <charconv>
#include <utility>

namespace minnow::shell {

int push_monitor(lua_State *state, const wayland::Monitor &monitor) {
    lua_createtable(state, 0, 5);
    script::push(state, monitor.name);
    lua_setfield(state, -2, "name");
    script::push(state, monitor.description);
    lua_setfield(state, -2, "description");
    script::push(state, static_cast<std::int64_t>(monitor.size.width));
    lua_setfield(state, -2, "width");
    script::push(state, static_cast<std::int64_t>(monitor.size.height));
    lua_setfield(state, -2, "height");
    script::push(state, monitor.scale);
    lua_setfield(state, -2, "scale");
    return 1;
}

ConfigScene::ConfigScene(Toolkit &toolkit, script::Engine &engine, const script::Window &window,
                         const wayland::Monitor &monitor)
    : ConfigScene(toolkit, &engine) {
    content_ = window.fill(tree().root(),
                           [monitor](lua_State *state) { return push_monitor(state, monitor); });
}

bool ConfigScene::handle(ui::Node &node, std::uint32_t callback, const ui::Event &event) {
    return content_ && engine_->elements()->handle(node, callback, event);
}

void ConfigScene::fill_row(ui::Node &list, std::uint32_t callback, std::size_t index,
                           ui::Node &row) {
    if (content_) {
        content_->fill_row(list, callback, index, row);
    }
}

std::shared_ptr<script::Content> ConfigScene::fill_tooltip(std::uint32_t callback, ui::Node &box) {
    return content_ ? engine_->elements()->fill_tooltip(callback, box) : nullptr;
}

void ConfigScene::complain(std::string_view place, std::string message) {
    if (content_) {
        const auto colon = place.rfind(':');
        int line = 0;
        if (colon != std::string_view::npos) {
            std::from_chars(place.data() + colon + 1, place.data() + place.size(), line);
        }
        // Each element and monitor draws it, but the config has the mistake once.
        engine_->report_once({.file = std::string(place.substr(0, colon)),
                              .line = line,
                              .message = std::move(message)});
    }
}

} // namespace minnow::shell
