#include "desktop/window_list.hpp"

#include "base/limits.hpp"
#include "base/utf8.hpp"
#include "wayland/protocols.hpp"
#include "wlr-foreign-toplevel-management-unstable-v1-client.h"

#include <algorithm>
#include <span>
#include <utility>

namespace minnow::desktop {

using wayland::Callback;

struct WindowList::Toplevel {
    WindowList &list;
    wayland::Owned<zwlr_foreign_toplevel_handle_v1> handle;
    Matcher::Key key;
    // Null until the compositor has described it completely.
    Window *window = nullptr;
    std::string identifier;

    // These count from the next "done".
    std::optional<std::string> title, app_id;
    std::vector<wl_output *> outputs;
    Toplevel *parent = nullptr;
    bool moved = false;
    bool active = false, minimized = false, maximized = false, fullscreen = false;

    const std::string &latest_title() const {
        static const std::string none;
        return title ? *title : window ? window->title : none;
    }
    const std::string &latest_app_id() const {
        static const std::string none;
        return app_id ? *app_id : window ? window->app_id : none;
    }
};

struct WindowList::Events {
    static void toplevel(WindowList &self, zwlr_foreign_toplevel_handle_v1 *handle) {
        wayland::Owned<zwlr_foreign_toplevel_handle_v1> owned(handle);
        if (self.finished_) {
            return;
        }
        auto &added = *self.toplevels_.emplace_back(
            std::make_unique<Toplevel>(self, std::move(owned), ++self.last_key_));
        zwlr_foreign_toplevel_handle_v1_add_listener(handle, &events, &added);
        if (self.watcher_) {
            self.watcher_->window_added(added.key);
        }
    }

    static void finished(WindowList &self) {
        self.manager_.reset();
        if (const auto finished = std::exchange(self.finished_, {})) {
            finished();
        }
    }

    static void title(Toplevel &toplevel, const char *text) {
        toplevel.title = clean_line(text, limits::window_title);
        if (auto *watcher = toplevel.list.watcher_) {
            watcher->title_changed(toplevel.key, *toplevel.title);
        }
    }

    static void app_id(Toplevel &toplevel, const char *text) {
        toplevel.app_id = clean_line(text, limits::app_id);
        if (auto *watcher = toplevel.list.watcher_) {
            watcher->app_id_changed(toplevel.key, *toplevel.app_id);
        }
    }

    static void output_enter(Toplevel &toplevel, wl_output *output) {
        if (output && !std::ranges::contains(toplevel.outputs, output)) {
            toplevel.outputs.push_back(output);
            toplevel.moved = true;
        }
    }

    static void output_leave(Toplevel &toplevel, wl_output *output) {
        toplevel.moved |= std::erase(toplevel.outputs, output) != 0;
    }

    static void state(Toplevel &toplevel, wl_array *array) {
        const std::span states(static_cast<const std::uint32_t *>(array->data),
                               array->size / sizeof(std::uint32_t));
        const auto has = [&](std::uint32_t state) { return std::ranges::contains(states, state); };
        toplevel.active = has(ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED);
        toplevel.minimized = has(ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED);
        toplevel.maximized = has(ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED);
        toplevel.fullscreen = has(ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN);
    }

    static void parent(Toplevel &toplevel, zwlr_foreign_toplevel_handle_v1 *parent) {
        toplevel.parent =
            parent ? static_cast<Toplevel *>(zwlr_foreign_toplevel_handle_v1_get_user_data(parent))
                   : nullptr;
    }

    static void done(Toplevel &toplevel) {
        auto &self = toplevel.list;
        auto &desktop = self.desktop_;
        const bool added = !toplevel.window;
        if (added) {
            toplevel.window = &desktop.add_window();
            desktop.set<&Window::identifier>(*toplevel.window, toplevel.identifier);
        }
        auto &window = *toplevel.window;
        if (toplevel.title) {
            desktop.set<&Window::title>(window, *std::exchange(toplevel.title, {}));
        }
        if (toplevel.app_id) {
            desktop.set<&Window::app_id>(window, *std::exchange(toplevel.app_id, {}));
        }
        desktop.set<&Window::active>(window, toplevel.active);
        desktop.set<&Window::minimized>(window, toplevel.minimized);
        desktop.set<&Window::maximized>(window, toplevel.maximized);
        desktop.set<&Window::fullscreen>(window, toplevel.fullscreen);
        desktop.set<&Window::parent>(window, toplevel.parent && toplevel.parent->window
                                                 ? toplevel.parent->window->id
                                                 : WindowId::none);
        if (added) {
            // Its dialogs may have been complete before it was.
            for (const auto &other : self.toplevels_) {
                if (other->parent == &toplevel && other->window) {
                    desktop.set<&Window::parent>(*other->window, window.id);
                }
            }
        }
        if (std::exchange(toplevel.moved, false)) {
            self.show_monitors(toplevel);
            if (self.watcher_) {
                self.watcher_->window_moved();
            }
        }
    }

    static void closed(Toplevel &toplevel) {
        auto &self = toplevel.list;
        for (const auto &other : self.toplevels_) {
            if (other->parent == &toplevel) {
                other->parent = nullptr;
            }
        }
        if (self.watcher_) {
            self.watcher_->window_removed(toplevel.key);
        }
        if (toplevel.window) {
            self.desktop_.remove(*toplevel.window);
        }
        std::erase_if(self.toplevels_, [&](const auto &other) { return other.get() == &toplevel; });
    }

    static constexpr zwlr_foreign_toplevel_manager_v1_listener manager{
        .toplevel = Callback<toplevel>::call,
        .finished = Callback<finished>::call,
    };
    static constexpr zwlr_foreign_toplevel_handle_v1_listener events{
        .title = Callback<title>::call,
        .app_id = Callback<app_id>::call,
        .output_enter = Callback<output_enter>::call,
        .output_leave = Callback<output_leave>::call,
        .state = Callback<state>::call,
        .done = Callback<done>::call,
        .closed = Callback<closed>::call,
        .parent = Callback<parent>::call,
    };
};

std::unique_ptr<WindowList> WindowList::create(Desktop &desktop, wayland::Connection &connection) {
    auto *manager = connection.bind<zwlr_foreign_toplevel_manager_v1>(
        zwlr_foreign_toplevel_manager_v1_interface, 3);
    return manager ? std::unique_ptr<WindowList>(new WindowList(desktop, connection, manager))
                   : nullptr;
}

WindowList::WindowList(Desktop &desktop, wayland::Connection &connection,
                       zwlr_foreign_toplevel_manager_v1 *manager)
    : desktop_(desktop), connection_(connection), manager_(manager) {
    zwlr_foreign_toplevel_manager_v1_add_listener(manager, &Events::manager, this);
    // Windows can enter a monitor before its name is known.
    monitor_added_ = connection.on_monitor_added.listen([this](const wayland::Monitor &monitor) {
        for (const auto &toplevel : toplevels_) {
            if (std::ranges::contains(toplevel->outputs, monitor.output)) {
                show_monitors(*toplevel);
            }
        }
    });
    monitor_removed_ =
        connection.on_monitor_removed.listen([this](const wayland::Monitor &monitor) {
            for (const auto &toplevel : toplevels_) {
                if (std::erase(toplevel->outputs, monitor.output) != 0) {
                    show_monitors(*toplevel);
                }
            }
        });
}

WindowList::~WindowList() = default;

void WindowList::show_monitors(Toplevel &toplevel) {
    if (!toplevel.window) {
        return;
    }
    std::vector<std::string> names;
    for (const auto *output : toplevel.outputs) {
        if (const auto *monitor = connection_.monitor(output)) {
            names.push_back(monitor->name);
        }
    }
    desktop_.set<&Window::monitors>(*toplevel.window, std::move(names));
}

void WindowList::watch(Watcher *watcher) {
    watcher_ = watcher;
    for (const auto &toplevel : toplevels_) {
        toplevel->identifier.clear();
        if (watcher) {
            watcher->window_added(toplevel->key);
            watcher->title_changed(toplevel->key, toplevel->latest_title());
            watcher->app_id_changed(toplevel->key, toplevel->latest_app_id());
        }
    }
}

void WindowList::set_identifier(Matcher::Key key, const std::string &identifier) {
    const auto place = std::ranges::find(toplevels_, key, &Toplevel::key);
    if (place == toplevels_.end()) {
        return;
    }
    (*place)->identifier = identifier;
    if (auto *window = (*place)->window) {
        desktop_.set<&Window::identifier>(*window, identifier);
    }
}

void WindowList::stop(std::function<void()> finished) {
    finished_ = std::move(finished);
    watcher_ = nullptr;
    monitor_added_ = {};
    monitor_removed_ = {};
    toplevels_.clear();
    if (manager_) {
        zwlr_foreign_toplevel_manager_v1_stop(manager_.get());
    }
}

zwlr_foreign_toplevel_handle_v1 *WindowList::handle(const Window &window) const noexcept {
    const auto place = std::ranges::find(toplevels_, &window, &Toplevel::window);
    return place == toplevels_.end() ? nullptr : (*place)->handle.get();
}

void WindowList::focus(const Window &window) {
    // Version 5 of a seat is the first that can be given back.
    const wayland::Owned<wl_seat> seat(connection_.bind<wl_seat>(wl_seat_interface, 5));
    if (auto *toplevel = handle(window); toplevel && seat) {
        zwlr_foreign_toplevel_handle_v1_activate(toplevel, seat.get());
    }
}

void WindowList::close(const Window &window) {
    if (auto *toplevel = handle(window)) {
        zwlr_foreign_toplevel_handle_v1_close(toplevel);
    }
}

void WindowList::set_minimized(const Window &window, bool minimized) {
    if (auto *toplevel = handle(window)) {
        minimized ? zwlr_foreign_toplevel_handle_v1_set_minimized(toplevel)
                  : zwlr_foreign_toplevel_handle_v1_unset_minimized(toplevel);
    }
}

void WindowList::set_maximized(const Window &window, bool maximized) {
    if (auto *toplevel = handle(window)) {
        maximized ? zwlr_foreign_toplevel_handle_v1_set_maximized(toplevel)
                  : zwlr_foreign_toplevel_handle_v1_unset_maximized(toplevel);
    }
}

void WindowList::set_fullscreen(const Window &window, bool fullscreen) {
    auto *toplevel = handle(window);
    if (!toplevel || zwlr_foreign_toplevel_handle_v1_get_version(toplevel) <
                         ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_SET_FULLSCREEN_SINCE_VERSION) {
        return;
    }
    fullscreen ? zwlr_foreign_toplevel_handle_v1_set_fullscreen(toplevel, nullptr)
               : zwlr_foreign_toplevel_handle_v1_unset_fullscreen(toplevel);
}

} // namespace minnow::desktop
