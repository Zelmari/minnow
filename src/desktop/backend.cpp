#include "desktop/backend.hpp"

#include "base/memory.hpp"
#include "ext-foreign-toplevel-list-v1-client.h"
#include "ext-workspace-v1-client.h"
#include "image/pixels.hpp"
#include "wayland/capture.hpp"
#include "wayland/protocols.hpp"
#include "wlr-foreign-toplevel-management-unstable-v1-client.h"

#include <algorithm>
#include <cstdlib>
#include <sys/socket.h>
#include <utility>

namespace minnow::desktop {
namespace {

Result<std::shared_ptr<const Pixels>> small_copy(const wayland::Capture::Image &captured,
                                                 const image::Target &target) {
    if (captured.transform != WL_OUTPUT_TRANSFORM_NORMAL) {
        return failure("The compositor sent a turned picture, which Minnow cannot use");
    }
    const auto [width, height] = captured.size;
    auto full = image::Pixels::create(width, height);
    if (!full) {
        return std::unexpected(std::move(full.error()));
    }
    const std::uint32_t always = captured.opaque ? 0xff000000 : 0;
    std::transform(captured.pixels, captured.pixels + full->size(), full->data(),
                   [always](std::uint32_t pixel) { return pixel | always; });
    const auto bytes = full->bytes();
    auto fitted = image::fit(std::move(*full), width, height, target);
    if (!fitted) {
        return std::unexpected(std::move(fitted.error()));
    }
    auto result = std::make_shared<Pixels>(fitted->width(), fitted->height());
    result->data.assign(fitted->data(), fitted->data() + fitted->size());
    *fitted = {};
    return_memory(bytes);
    return result;
}

} // namespace

WaylandBackend::WaylandBackend(Desktop &desktop, wayland::Connection &connection,
                               const Compositor::GetVariable &variable)
    : desktop_(desktop), connection_(connection),
      addresses_(Compositor::addresses(
          variable ? variable : [](const char *name) { return std::getenv(name); })) {
    if (!addresses_.empty()) {
        compositor_ = addresses_.front();
    }
    const auto update = [this] {
        if (connection_.ready()) {
            begin();
            show_features();
        }
    };
    ready_ = connection.on_ready.listen(update);
    added_ = connection.on_global_added.listen([update](const auto &) { update(); });
    removed_ = connection.on_global_removed.listen([update](const auto &) { update(); });
    lost_ = connection.on_lost.listen([this](const Error &) {
        desktop_.set_backend(nullptr);
        retired_.clear();
    });
    desktop_.set_backend(this);
    update();
}

WaylandBackend::~WaylandBackend() {
    desktop_.set_backend(nullptr);
}

void WaylandBackend::start(Desktop::Part part) {
    running(part) = true;
    begin();
}

void WaylandBackend::stop(Desktop::Part part) noexcept {
    running(part) = false;
    switch (part) {
    case Desktop::Part::windows:
        retire(std::move(windows_));
        break;
    case Desktop::Part::workspaces:
        retire(std::move(workspaces_));
        break;
    case Desktop::Part::details:
        details_.reset();
        retire(std::move(identifiers_));
        break;
    }
}

template <typename List> void WaylandBackend::retire(std::unique_ptr<List> list) {
    if (!list) {
        return;
    }
    auto *stopping = list.get();
    retired_.push_back(std::move(list));
    stopping->stop([this, stopping] {
        std::erase_if(retired_, [&](const auto &other) { return other.get() == stopping; });
    });
}

void WaylandBackend::begin() {
    if (!connection_.ready()) {
        return;
    }
    if (running(Desktop::Part::windows) && !windows_) {
        find_compositor();
        windows_ = WindowList::create(desktop_, connection_);
    }
    if (running(Desktop::Part::workspaces) && !workspaces_) {
        workspaces_ = WorkspaceList::create(desktop_, connection_, [this] {
            if (details_) {
                details_->changed();
            }
        });
    }
    if (running(Desktop::Part::details) && windows_ && !identifiers_) {
        identifiers_ = IdentifierList::create(connection_, *windows_,
                                              {.identified =
                                                   [this] {
                                                       if (details_) {
                                                           details_->changed();
                                                       }
                                                   },
                                               .window_moved =
                                                   [this] {
                                                       if (details_) {
                                                           details_->window_moved();
                                                       }
                                                   }});
        if (identifiers_ && compositor_.kind != Compositor::Kind::none) {
            details_ = std::make_unique<Details>(desktop_, connection_.loop(), compositor_, [this] {
                compositor_ = {};
                show_features();
            });
        }
    }
}

// The variables are inherited, so a compositor that runs inside another one can
// have those of both. The right socket belongs to the process that also has the
// Wayland socket.
void WaylandBackend::find_compositor() {
    if (std::exchange(checked_, true)) {
        return;
    }
    ucred credentials{};
    socklen_t size = sizeof(credentials);
    if (getsockopt(wl_display_get_fd(connection_.display()), SOL_SOCKET, SO_PEERCRED, &credentials,
                   &size) != 0) {
        credentials.pid = 0;
    }
    compositor_ = Compositor::choose(connection_.loop(), addresses_, credentials.pid);
    show_features();
}

void WaylandBackend::show_features() {
    using Kind = Compositor::Kind;
    const auto kind = compositor_.kind;
    const auto version = connection_.version(zwlr_foreign_toplevel_manager_v1_interface.name);
    const bool windows = version != 0;
    const bool workspaces = connection_.version(ext_workspace_manager_v1_interface.name) != 0;
    const bool identifiers =
        windows && connection_.version(ext_foreign_toplevel_list_v1_interface.name) != 0;
    const bool socket = identifiers && kind != Kind::none;
    desktop_.set_supported(Feature::windows, windows);
    desktop_.set_supported(Feature::focus, windows);
    // The protocol does not tell that a compositor ignores a request. All those
    // with a socket ignore minimizing, and Sway has no maximized windows.
    desktop_.set_supported(Feature::minimize, windows && kind == Kind::none);
    desktop_.set_supported(Feature::maximize, windows && kind != Kind::sway);
    desktop_.set_supported(Feature::fullscreen,
                           version >= ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_SET_FULLSCREEN_SINCE_VERSION);
    desktop_.set_supported(Feature::window_workspace, socket && workspaces);
    desktop_.set_supported(Feature::attention, socket);
    desktop_.set_supported(Feature::sandbox,
                           socket && (kind == Kind::seaside || kind == Kind::sway));
    desktop_.set_supported(Feature::identifier, identifiers);
    desktop_.set_supported(Feature::move_window, socket && workspaces);
    desktop_.set_supported(Feature::workspaces, workspaces);
    desktop_.set_supported(Feature::activate, workspaces);
    desktop_.set_supported(Feature::picture,
                           identifiers && wayland::Capture::supported(connection_));
}

void WaylandBackend::focus(Window &window) {
    if (windows_) {
        windows_->focus(window);
    }
}

void WaylandBackend::close(Window &window) {
    if (windows_) {
        windows_->close(window);
    }
}

void WaylandBackend::set_minimized(Window &window, bool minimized) {
    if (windows_) {
        windows_->set_minimized(window, minimized);
    }
}

void WaylandBackend::set_maximized(Window &window, bool maximized) {
    if (windows_) {
        windows_->set_maximized(window, maximized);
    }
}

void WaylandBackend::set_fullscreen(Window &window, bool fullscreen) {
    if (windows_) {
        windows_->set_fullscreen(window, fullscreen);
    }
}

void WaylandBackend::move(Window &window, Workspace &workspace) {
    if (details_) {
        details_->move(window, workspace);
    }
}

void WaylandBackend::activate(Workspace &workspace) {
    if (workspaces_) {
        workspaces_->activate(workspace);
    }
}

Result<std::shared_ptr<void>> WaylandBackend::take_picture(Window &window, int width, int height,
                                                           Desktop::PictureTaken done) {
    auto *toplevel = identifiers_ ? identifiers_->find(window.identifier) : nullptr;
    if (toplevel == nullptr) {
        return failure("This window no longer exists");
    }
    // It may be shown on any monitor.
    float scale = 1;
    for (const auto &monitor : connection_.monitors()) {
        scale = std::max(scale, static_cast<float>(monitor->scale));
    }
    const image::Target target{.width = image::to_pixels(width, scale),
                               .height = image::to_pixels(height, scale)};
    auto capture = wayland::Capture::window(
        connection_, toplevel,
        [target, done = std::move(done)](Result<wayland::Capture::Image> captured) {
            if (!captured) {
                done(std::unexpected(std::move(captured.error())));
            } else {
                done(small_copy(*captured, target));
            }
        });
    if (!capture) {
        return std::unexpected(std::move(capture.error()));
    }
    return std::shared_ptr<void>(std::move(*capture));
}

} // namespace minnow::desktop
