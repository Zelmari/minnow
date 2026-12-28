#pragma once

#include "script/engine.hpp"
#include "script/window.hpp"
#include "shell/scene.hpp"
#include "wayland/monitor.hpp"

#include <memory>
#include <string_view>

namespace minnow::shell {

// The argument of content functions.
int push_monitor(lua_State *state, const wayland::Monitor &monitor);

// What a window from a config shows on one monitor.
class ConfigScene : public Scene {
  public:
    // Runs the content function of the window, which gets the monitor.
    ConfigScene(Toolkit &toolkit, script::Engine &engine, const script::Window &window,
                const wayland::Monitor &monitor);

    // The content of something else that belongs to a config. engine: null if
    // there is no config.
    ConfigScene(Toolkit &toolkit, script::Engine *engine) : Scene(toolkit), engine_(engine) {}

    // Ends everything that updates the elements. They stay as they are.
    void stop() noexcept { content_.reset(); }

    bool handle(ui::Node &node, std::uint32_t callback, const ui::Event &event) override;
    void fill_row(ui::Node &list, std::uint32_t callback, std::size_t index,
                  ui::Node &row) override;
    std::shared_ptr<script::Content> fill_tooltip(std::uint32_t callback, ui::Node &box) override;
    void complain(std::string_view place, std::string message) override;

  protected:
    script::Engine *engine_;
    std::unique_ptr<script::Content> content_; // goes before the tree
};

} // namespace minnow::shell
