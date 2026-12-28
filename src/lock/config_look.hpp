#pragma once

#include "lock/look.hpp"
#include "shell/scene.hpp"

#include <functional>
#include <memory>
#include <string>

namespace minnow::script {
struct Problem;
}

namespace minnow::lock {

struct ConfigLookOptions {
    std::string folder{}; // of the config
    std::string file = "lock.lua";
    std::function<void(const script::Problem &)> problem{};
    std::function<void(std::string_view)> print{};
    // An error, after the config was loaded. The look should go.
    std::function<void()> broken{};
};

// The look that a config describes with ui.lock_screen, or null if the config has
// an error. The Lua code gets minnow, minnow.ui, minnow.time and the Status, but
// no other module.
std::unique_ptr<Look> config_look(shell::Toolkit &toolkit, ConfigLookOptions options);

} // namespace minnow::lock
