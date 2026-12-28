#pragma once

#include "script/window.hpp"
#include "shell/config_view.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace minnow::shell {

// Turns the windows of one config into real ones: a bar into one on each
// monitor, and an open popup into one next to its element.
class Windows final : public script::WindowHost, private ConfigViewOwner {
  public:
    // problem: something that is not the fault of the config, for the log.
    Windows(Screen &screen, std::function<void(const std::string &)> problem);
    ~Windows() override;
    Windows(const Windows &) = delete;
    Windows &operator=(const Windows &) = delete;

    // The Lua state of the config. Needed before the config runs, and only gone
    // after a call to end().
    void set_engine(script::Engine &engine) noexcept { engine_ = &engine; }

    // Makes the content of all open windows, but does not show them. This finds
    // mistakes before a reload changes anything. What the user has opened or
    // closed in the previous config stays that way.
    void prepare(Windows *previous);
    // Shows them. Windows of the previous config with the same id, kind and
    // monitor stay where they are and only change their content.
    void show(Windows *previous);
    // Hides everything at once.
    void end() noexcept;

    // What is on the screen, for status and tests.
    struct Shown {
        script::Window &window;
        const ConfigView &view;
    };
    std::vector<Shown> shown() const;

  private:
    // A window on one monitor.
    struct Place {
        std::string monitor;                  // empty if the compositor chooses it
        std::unique_ptr<ConfigScene> scene{}; // until there is a view for it
        std::unique_ptr<ConfigView> view{};
        bool closing = false;
    };
    struct Entry {
        script::Window *window; // null once the config has removed it
        bool open_at_first = false;
        std::vector<Place> places{};
        // The compositor has closed it. How often it was shown again after that.
        bool lost = false;
        int retries = 0;
        Loop::Clock::time_point retried_at{};
    };

    // script::WindowHost
    void added(script::Window &window) override;
    void changed(script::Window &window) override;
    void removed(script::Window &window) noexcept override;
    // ConfigViewOwner
    void view_gone(ConfigView &view, bool by_compositor) override;
    void view_failed(ConfigView &view, const Error &error) override;

    void refresh();
    void monitors_changed();
    void retry();
    void update();
    void update(Entry &entry);
    void open(Entry &entry, Place &place);
    std::vector<std::string> monitors(script::Window &window) const;
    std::unique_ptr<ConfigScene> make_scene(const Entry &entry, const std::string &monitor);
    std::unique_ptr<ConfigView> take(script::Window &window, const std::string &monitor);
    Entry *find(const script::Window &window) noexcept;
    Entry *find(std::string_view id) noexcept;
    void follow_anchors();

    Screen &screen_;
    std::function<void(const std::string &)> problem_;
    script::Engine *engine_ = nullptr;
    std::vector<std::unique_ptr<Entry>> entries_;
    Windows *previous_ = nullptr; // while taking over
    bool live_ = false;
    bool stale_ = false;
    bool updating_ = false;
    Loop::Timer retry_;
    Loop::Hook hook_;
    Signal<const wayland::Monitor &>::Listener added_, changed_, removed_;
};

// The names of the monitors that a window should be on now. The empty name is the
// one where the user works.
std::vector<std::string> chosen_monitors(const wayland::Connection &connection,
                                         const api::MonitorChoice &choice);

} // namespace minnow::shell
