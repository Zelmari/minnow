#pragma once

#include "api/windows.hpp"
#include "api/workspaces.hpp"
#include "desktop/desktop.hpp"

#include <memory>

namespace minnow::desktop {

// What a config sees of the desktop, which must outlive both:
//     modules.provide(script::Windows_type, [&] { return make_windows(desktop); });
std::unique_ptr<api::Windows> make_windows(Desktop &desktop);
std::unique_ptr<api::Workspaces> make_workspaces(Desktop &desktop);

} // namespace minnow::desktop
