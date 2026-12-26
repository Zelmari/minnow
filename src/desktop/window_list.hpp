#pragma once

#include "desktop/desktop.hpp"
#include "desktop/matcher.hpp"
#include "wayland/connection.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct wl_output;
struct zwlr_foreign_toplevel_handle_v1;
struct zwlr_foreign_toplevel_manager_v1;

namespace minnow::desktop {

// The windows, from zwlr_foreign_toplevel_management_v1.
class WindowList {
  public:
    // Hears about windows before the compositor has completed its news about
    // them, because that is how the other list has to be compared.
    class Watcher {
      public:
        virtual ~Watcher() = default;
        virtual void window_added(Matcher::Key key) = 0;
        virtual void title_changed(Matcher::Key key, const std::string &title) = 0;
        virtual void app_id_changed(Matcher::Key key, const std::string &app_id) = 0;
        virtual void window_removed(Matcher::Key key) = 0;
        // It can be seen on other monitors than before.
        virtual void window_moved() = 0;
    };

    // Null if the compositor does not have the protocol.
    static std::unique_ptr<WindowList> create(Desktop &desktop, wayland::Connection &connection);
    ~WindowList();
    WindowList(const WindowList &) = delete;
    WindowList &operator=(const WindowList &) = delete;

    // Tells the watcher about all windows there are.
    void watch(Watcher *watcher);
    // Remembers it for a window that is not complete yet.
    void set_identifier(Matcher::Key key, const std::string &identifier);

    // Forgets all windows. If the connection goes on, this must be kept until the
    // compositor has confirmed it, because libwayland takes a window that
    // arrives after that for an error and closes the connection. Then it calls
    // back, and may be destroyed by that.
    void stop(std::function<void()> finished);

    void focus(const Window &window);
    void close(const Window &window);
    void set_minimized(const Window &window, bool minimized);
    void set_maximized(const Window &window, bool maximized);
    void set_fullscreen(const Window &window, bool fullscreen);

  private:
    struct Toplevel;
    struct Events;

    WindowList(Desktop &desktop, wayland::Connection &connection,
               zwlr_foreign_toplevel_manager_v1 *manager);
    void show_monitors(Toplevel &toplevel);
    zwlr_foreign_toplevel_handle_v1 *handle(const Window &window) const noexcept;

    Desktop &desktop_;
    wayland::Connection &connection_;
    wayland::Owned<zwlr_foreign_toplevel_manager_v1> manager_;
    std::vector<std::unique_ptr<Toplevel>> toplevels_;
    Matcher::Key last_key_ = 0;
    Watcher *watcher_ = nullptr;
    std::function<void()> finished_;
    Signal<const wayland::Monitor &>::Listener monitor_added_, monitor_removed_;
};

} // namespace minnow::desktop
