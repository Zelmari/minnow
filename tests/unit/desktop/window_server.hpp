#pragma once

#include "support/compositor.hpp"

#include "ext-foreign-toplevel-list-v1-server.h"
#include "ext-workspace-v1-server.h"
#include "wlr-foreign-toplevel-management-unstable-v1-server.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace minnow::test {

// Adds the protocols for windows and workspaces to the compositor of a test.
// Nothing is sent that the test does not ask for.
class WindowServer {
  public:
    struct Window {
        std::string title, app_id, identifier;
        std::vector<std::uint32_t> states{};
        wl_resource *control = nullptr, *listed = nullptr;
    };
    struct Workspace {
        wl_resource *resource = nullptr;
    };

    explicit WindowServer(Compositor &compositor) : compositor_(compositor) {
        display_ = wl_global_get_display(compositor.outputs.front()->global);
        logger_.object = wl_display_add_protocol_logger(
            display_,
            [](void *data, wl_protocol_logger_type type,
               const wl_protocol_logger_message *message) {
                static_cast<WindowServer *>(data)->syncs +=
                    type == WL_PROTOCOL_LOGGER_REQUEST &&
                    std::string_view(message->message->name) == "sync";
            },
            this);
        logger_.listener.notify = [](wl_listener *listener, void *) {
            wl_protocol_logger_destroy(reinterpret_cast<Logger *>(listener)->object);
        };
        wl_display_add_destroy_listener(display_, &logger_.listener);
        managers_ = wl_global_create(display_, &zwlr_foreign_toplevel_manager_v1_interface, 3, this,
                                     bind_control);
        lists_ =
            wl_global_create(display_, &ext_foreign_toplevel_list_v1_interface, 1, this, bind_list);
        workspaces_ =
            wl_global_create(display_, &ext_workspace_manager_v1_interface, 1, this, bind_places);
    }

    // Tells about the window in both lists, but not that it is complete.
    Window &announce(const std::string &title, const std::string &app_id,
                     const std::string &identifier) {
        auto &window = *windows.emplace_back(std::make_unique<Window>(title, app_id, identifier));
        if (control) {
            introduce(window);
        }
        if (list) {
            list_window(window);
        }
        return window;
    }
    Window &open(const std::string &title, const std::string &app_id = "app",
                 const std::string &identifier = "") {
        auto &window = announce(title, app_id, identifier);
        done(window);
        return window;
    }
    static void done(const Window &window) {
        if (window.control) {
            zwlr_foreign_toplevel_handle_v1_send_done(window.control);
        }
    }
    static void rename(Window &window, const std::string &title) {
        window.title = title;
        if (window.control) {
            zwlr_foreign_toplevel_handle_v1_send_title(window.control, title.c_str());
            done(window);
        }
        if (window.listed) {
            ext_foreign_toplevel_handle_v1_send_title(window.listed, title.c_str());
        }
    }
    static void set_states(Window &window, std::vector<std::uint32_t> states) {
        window.states = std::move(states);
        wl_array array{.size = window.states.size() * 4, .alloc = 0, .data = window.states.data()};
        zwlr_foreign_toplevel_handle_v1_send_state(window.control, &array);
    }
    void close(Window &window) {
        if (window.control) {
            zwlr_foreign_toplevel_handle_v1_send_closed(window.control);
        }
        if (window.listed) {
            ext_foreign_toplevel_handle_v1_send_closed(window.listed);
        }
        for (auto *resource : {window.control, window.listed}) {
            if (resource) {
                wl_resource_set_user_data(resource, nullptr);
            }
        }
        std::erase_if(windows, [&](const auto &other) { return other.get() == &window; });
    }

    wl_resource *add_group(wl_resource *output) const {
        auto *group = wl_resource_create(wl_resource_get_client(places),
                                         &ext_workspace_group_handle_v1_interface, 1, 0);
        static constexpr struct ext_workspace_group_handle_v1_interface requests{
            .create_workspace = nullptr, .destroy = destroy};
        wl_resource_set_implementation(group, &requests, nullptr, nullptr);
        ext_workspace_manager_v1_send_workspace_group(places, group);
        if (output) {
            ext_workspace_group_handle_v1_send_output_enter(group, output);
        }
        return group;
    }
    wl_resource *add_workspace(wl_resource *group, const char *name, std::uint32_t state = 0,
                               std::vector<std::uint32_t> coordinates = {}) {
        auto *workspace = wl_resource_create(wl_resource_get_client(places),
                                             &ext_workspace_handle_v1_interface, 1, 0);
        static constexpr struct ext_workspace_handle_v1_interface requests{
            .destroy = destroy,
            .activate = [](wl_client *,
                           wl_resource *resource) { self(resource).log += "workspace "; },
            .deactivate = nullptr,
            .assign = nullptr,
            .remove = nullptr};
        wl_resource_set_implementation(workspace, &requests, this, nullptr);
        ext_workspace_manager_v1_send_workspace(places, workspace);
        ext_workspace_handle_v1_send_name(workspace, name);
        ext_workspace_handle_v1_send_state(workspace, state);
        if (!coordinates.empty()) {
            wl_array array{.size = coordinates.size() * 4, .alloc = 0, .data = coordinates.data()};
            ext_workspace_handle_v1_send_coordinates(workspace, &array);
        }
        if (group) {
            ext_workspace_group_handle_v1_send_workspace_enter(group, workspace);
        }
        return workspace;
    }
    void places_done() const { ext_workspace_manager_v1_send_done(places); }

    // Confirms that the lists have stopped, if that was held back.
    void confirm() {
        for (auto *resource : std::exchange(stopped, {})) {
            finish(resource);
        }
    }

    // How often the client asked whether everything has arrived.
    int syncs = 0;
    // The bound objects, or null.
    wl_resource *control = nullptr, *list = nullptr, *places = nullptr;
    std::vector<std::unique_ptr<Window>> windows;
    // What the client asked for.
    std::string log;
    bool hold_confirmations = false;
    std::vector<wl_resource *> stopped;

    // A new window for a client that has already asked to stop.
    static void introduce_late(wl_resource *manager) {
        auto *late = wl_resource_create(wl_resource_get_client(manager),
                                        &zwlr_foreign_toplevel_handle_v1_interface, 3, 0);
        wl_resource_set_implementation(late, &handle_requests, nullptr, nullptr);
        zwlr_foreign_toplevel_manager_v1_send_toplevel(manager, late);
        zwlr_foreign_toplevel_handle_v1_send_title(late, "late");
        zwlr_foreign_toplevel_handle_v1_send_done(late);
    }

  private:
    static WindowServer &self(wl_resource *resource) {
        return *static_cast<WindowServer *>(wl_resource_get_user_data(resource));
    }
    static void destroy(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }
    static void note(wl_resource *resource, const char *what) {
        if (auto *owner = static_cast<WindowServer *>(wl_resource_get_user_data(resource))) {
            owner->log += std::string(what) + " ";
        }
    }
    static void stop(wl_client *, wl_resource *resource) {
        auto &server = self(resource);
        for (auto **bound : {&server.control, &server.list, &server.places}) {
            if (*bound == resource) {
                *bound = nullptr;
            }
        }
        if (server.hold_confirmations) {
            server.stopped.push_back(resource);
        } else {
            finish(resource);
        }
    }
    static void finish(wl_resource *resource) {
        if (wl_resource_instance_of(resource, &zwlr_foreign_toplevel_manager_v1_interface,
                                    &control_requests)) {
            zwlr_foreign_toplevel_manager_v1_send_finished(resource);
            wl_resource_destroy(resource);
        } else if (wl_resource_instance_of(resource, &ext_workspace_manager_v1_interface,
                                           &places_requests)) {
            ext_workspace_manager_v1_send_finished(resource);
            wl_resource_destroy(resource);
        } else {
            ext_foreign_toplevel_list_v1_send_finished(resource);
        }
    }
    // The object is gone, because the client destroyed it or has left.
    static void forget(wl_resource *resource) {
        auto &server = self(resource);
        for (auto **bound : {&server.control, &server.list, &server.places}) {
            if (*bound == resource) {
                *bound = nullptr;
            }
        }
    }
    static void forget_control(wl_resource *resource) {
        if (auto *owner = static_cast<WindowServer *>(wl_resource_get_user_data(resource))) {
            for (const auto &window : owner->windows) {
                if (window->control == resource) {
                    window->control = nullptr;
                }
            }
        }
    }
    static void forget_listed(wl_resource *resource) {
        if (auto *owner = static_cast<WindowServer *>(wl_resource_get_user_data(resource))) {
            for (const auto &window : owner->windows) {
                if (window->listed == resource) {
                    window->listed = nullptr;
                }
            }
        }
    }

    void introduce(Window &window) {
        window.control = wl_resource_create(wl_resource_get_client(control),
                                            &zwlr_foreign_toplevel_handle_v1_interface, 3, 0);
        wl_resource_set_implementation(window.control, &handle_requests, this, forget_control);
        zwlr_foreign_toplevel_manager_v1_send_toplevel(control, window.control);
        zwlr_foreign_toplevel_handle_v1_send_title(window.control, window.title.c_str());
        zwlr_foreign_toplevel_handle_v1_send_app_id(window.control, window.app_id.c_str());
        set_states(window, window.states);
    }
    void list_window(Window &window) {
        static constexpr struct ext_foreign_toplevel_handle_v1_interface requests{.destroy =
                                                                                      destroy};
        window.listed = wl_resource_create(wl_resource_get_client(list),
                                           &ext_foreign_toplevel_handle_v1_interface, 1, 0);
        wl_resource_set_implementation(window.listed, &requests, this, forget_listed);
        ext_foreign_toplevel_list_v1_send_toplevel(list, window.listed);
        ext_foreign_toplevel_handle_v1_send_identifier(window.listed, window.identifier.c_str());
        ext_foreign_toplevel_handle_v1_send_title(window.listed, window.title.c_str());
        ext_foreign_toplevel_handle_v1_send_app_id(window.listed, window.app_id.c_str());
        ext_foreign_toplevel_handle_v1_send_done(window.listed);
    }

    static void bind_control(wl_client *client, void *data, std::uint32_t version,
                             std::uint32_t id) {
        auto &server = *static_cast<WindowServer *>(data);
        server.control = wl_resource_create(client, &zwlr_foreign_toplevel_manager_v1_interface,
                                            static_cast<int>(version), id);
        wl_resource_set_implementation(server.control, &control_requests, data, forget);
        for (const auto &window : server.windows) {
            server.introduce(*window);
            done(*window);
        }
    }
    static void bind_list(wl_client *client, void *data, std::uint32_t, std::uint32_t id) {
        auto &server = *static_cast<WindowServer *>(data);
        static constexpr struct ext_foreign_toplevel_list_v1_interface requests{.stop = stop,
                                                                                .destroy = destroy};
        server.list = wl_resource_create(client, &ext_foreign_toplevel_list_v1_interface, 1, id);
        wl_resource_set_implementation(server.list, &requests, data, forget);
        for (const auto &window : server.windows) {
            server.list_window(*window);
        }
    }
    static void bind_places(wl_client *client, void *data, std::uint32_t, std::uint32_t id) {
        auto &server = *static_cast<WindowServer *>(data);
        server.places = wl_resource_create(client, &ext_workspace_manager_v1_interface, 1, id);
        wl_resource_set_implementation(server.places, &places_requests, data, forget);
    }

    static constexpr struct zwlr_foreign_toplevel_manager_v1_interface control_requests{.stop =
                                                                                            stop};
    static constexpr struct ext_workspace_manager_v1_interface places_requests{
        .commit = [](wl_client *, wl_resource *resource) { note(resource, "commit"); },
        .stop = stop};
    static constexpr struct zwlr_foreign_toplevel_handle_v1_interface handle_requests{
        .set_maximized = [](wl_client *, wl_resource *r) { note(r, "maximize"); },
        .unset_maximized = [](wl_client *, wl_resource *r) { note(r, "unmaximize"); },
        .set_minimized = [](wl_client *, wl_resource *r) { note(r, "minimize"); },
        .unset_minimized = [](wl_client *, wl_resource *r) { note(r, "unminimize"); },
        .activate = [](wl_client *, wl_resource *r, wl_resource *) { note(r, "activate"); },
        .close = [](wl_client *, wl_resource *r) { note(r, "close"); },
        .set_rectangle = nullptr,
        .destroy = destroy,
        .set_fullscreen = [](wl_client *, wl_resource *r, wl_resource *) { note(r, "fullscreen"); },
        .unset_fullscreen = [](wl_client *, wl_resource *r) { note(r, "unfullscreen"); }};

    // The display does not free it. It must go first.
    struct Logger {
        wl_listener listener{};
        wl_protocol_logger *object = nullptr;
    };

    Compositor &compositor_;
    wl_display *display_;
    Logger logger_;
    wl_global *managers_, *lists_, *workspaces_;
};

} // namespace minnow::test
