#pragma once

#include "desktop/matcher.hpp"
#include "desktop/window_list.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

struct ext_foreign_toplevel_handle_v1;
struct ext_foreign_toplevel_list_v1;

namespace minnow::desktop {

// Finds the identifiers of the windows in ext_foreign_toplevel_list_v1.
class IdentifierList final : public WindowList::Watcher {
  public:
    struct Handler {
        // More windows have an identifier.
        std::function<void()> identified;
        std::function<void()> window_moved;
    };
    // Null if the compositor does not have the protocol. The windows must stay
    // until it is stopped.
    static std::unique_ptr<IdentifierList> create(wayland::Connection &connection,
                                                  WindowList &windows, Handler handler);
    ~IdentifierList() override;
    IdentifierList(const IdentifierList &) = delete;
    IdentifierList &operator=(const IdentifierList &) = delete;

    // Null if there is no such window any more.
    ext_foreign_toplevel_handle_v1 *find(const std::string &identifier) const noexcept;

    // The same as WindowList::stop().
    void stop(std::function<void()> finished);

    // Windows that nothing tells apart are compared again when something about
    // them changes, but not more often than this.
    static constexpr std::chrono::milliseconds pause{100};

  private:
    struct Toplevel;
    struct Events;

    IdentifierList(wayland::Connection &connection, WindowList &windows, Handler handler,
                   ext_foreign_toplevel_list_v1 *list);
    void window_added(Matcher::Key key) override;
    void title_changed(Matcher::Key key, const std::string &title) override;
    void app_id_changed(Matcher::Key key, const std::string &app_id) override;
    void window_removed(Matcher::Key key) override;
    void window_moved() override;
    void compare_soon();
    void compare();

    wayland::Connection &connection_;
    WindowList &windows_;
    Handler handler_;
    wayland::Owned<ext_foreign_toplevel_list_v1> list_;
    std::vector<std::unique_ptr<Toplevel>> toplevels_;
    Matcher::Key last_key_ = 0;
    Matcher matcher_;
    Loop::Timer timer_;
    Loop::Clock::time_point compared_{};
    // Set while waiting until both lists have been read up to the same moment.
    // The callback cannot be cancelled, so it looks whether this still exists.
    std::shared_ptr<bool> waiting_ = std::make_shared<bool>(false);
    std::function<void()> finished_;
};

} // namespace minnow::desktop
