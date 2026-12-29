#include "desktop/backend.hpp"

#include "ext-foreign-toplevel-list-v1-client.h"
#include "ext-image-capture-source-v1-client.h"
#include "ext-image-copy-capture-v1-client.h"
#include "ext-workspace-v1-client.h"
#include "linux-dmabuf-v1-client.h"
#include "wayland/capture.hpp"
#include "wayland/protocols.hpp"
#include "wlr-foreign-toplevel-management-unstable-v1-client.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <utility>

namespace minnow::desktop {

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

void WaylandBackend::find_compositor() {
    if (!std::exchange(checked_, true)) {
        compositor_ = Compositor::of(connection_, addresses_);
        show_features();
    }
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
    desktop_.set_supported(Feature::picture,
                           windows && identifiers && wayland::Capture::supported(connection_));
    desktop_.set_supported(Feature::live_picture, windows && can_show_windows(connection_));
    desktop_.set_supported(Feature::move_window, socket && workspaces);
    desktop_.set_supported(Feature::workspaces, workspaces);
    desktop_.set_supported(Feature::activate, workspaces);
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

bool can_show_windows(const wayland::Connection &connection) {
    // Minnow only does it with pictures that stay in graphics memory.
    return connection.version(zwp_linux_dmabuf_v1_interface.name) >= 4 &&
           std::ranges::all_of(
               std::array{ext_foreign_toplevel_list_v1_interface.name,
                          ext_foreign_toplevel_image_capture_source_manager_v1_interface.name,
                          ext_image_copy_capture_manager_v1_interface.name},
               [&](const char *name) { return connection.version(name) != 0; });
}

} // namespace minnow::desktop
