#pragma once

#include "base/error.hpp"
#include "base/loop.hpp"
#include "base/object.hpp"
#include "base/picture.hpp"
#include "base/reactive.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

// The open windows and the workspaces, the same on every compositor.
//
//   Desktop desktop(loop);
//   WaylandBackend backend(desktop, connection);   // fills it
//
// An effect that reads something here runs again when it changes. Nothing
// connects to the compositor before the first read, and everything closes after
// the last reader has gone.
namespace minnow::desktop {

// IDs are never used again, so the ID of a closed window finds nothing.
enum class WindowId : std::uint64_t { none };
enum class WorkspaceId : std::uint64_t { none };

// Read the members with Desktop::get(). Only the desktop changes them.
struct Window : Source {
    WindowId id{};
    std::string title;
    // The name the app gives itself. Any app can claim any name.
    std::string app_id;
    // The names of the monitors on which it can be seen, such as DP-1. Some compositors, such as
    // Sway, name none for a window on a hidden workspace.
    std::vector<std::string> monitors;
    // The window it is a dialog of.
    WindowId parent{};
    // It has the keyboard. While a panel has it, no window is active.
    bool active = false;
    bool minimized = false;
    bool maximized = false;
    bool fullscreen = false;

    // The standard protocols do not tell these. Feature says whether something
    // else does.

    // None if it is unknown, or if the window is on no workspace, for example in
    // a scratchpad.
    WorkspaceId workspace{};
    // The app wants to be looked at, and has not been yet.
    bool attention = false;
    // The name by which a sandbox such as Flatpak knows the app. Unlike app_id,
    // the app cannot fake it. Empty does not prove that there is no sandbox.
    std::string sandbox;
    // The name of the window in ext_foreign_toplevel_list_v1, for live previews.
    std::string identifier;

    // Title and app ID, if they changed and the readers do not know yet.
    std::uint8_t unreported = 0;
    // What a config gets for it, once one has asked. See modules.hpp.
    std::unique_ptr<Object> object;
};

struct Workspace : Source {
    WorkspaceId id{};
    // For people. Two workspaces can have the same name.
    std::string name;
    // The names of its monitors, usually one. All of them if the compositor shares its workspaces
    // between monitors, as labwc does, and none if no monitor is plugged in.
    std::vector<std::string> monitors;
    // Its place among the workspaces of its monitor, from 1.
    std::uint32_t order = 0;
    // It is shown on its monitor, so with two monitors two can be active. On
    // Seaside, none may be while the scratchpad is open.
    bool active = false;
    // A window on it wants attention.
    bool urgent = false;
    // The compositor asks not to list it.
    bool hidden = false;
    // What is on it, oldest first. Empty unless Feature::window_workspace is
    // supported.
    std::vector<WindowId> windows;
    std::unique_ptr<Object> object;
};

// The number of a member as a Source::Field.
template <auto Member> inline constexpr Source::Field field = ~Source::Field{0};
template <> inline constexpr Source::Field field<&Window::title> = 0;
template <> inline constexpr Source::Field field<&Window::app_id> = 1;
template <> inline constexpr Source::Field field<&Window::monitors> = 2;
template <> inline constexpr Source::Field field<&Window::parent> = 3;
template <> inline constexpr Source::Field field<&Window::active> = 4;
template <> inline constexpr Source::Field field<&Window::minimized> = 5;
template <> inline constexpr Source::Field field<&Window::maximized> = 6;
template <> inline constexpr Source::Field field<&Window::fullscreen> = 7;
template <> inline constexpr Source::Field field<&Window::workspace> = 8;
template <> inline constexpr Source::Field field<&Window::attention> = 9;
template <> inline constexpr Source::Field field<&Window::sandbox> = 10;
template <> inline constexpr Source::Field field<&Window::identifier> = 11;
template <> inline constexpr Source::Field field<&Workspace::name> = 0;
template <> inline constexpr Source::Field field<&Workspace::monitors> = 1;
template <> inline constexpr Source::Field field<&Workspace::order> = 2;
template <> inline constexpr Source::Field field<&Workspace::active> = 3;
template <> inline constexpr Source::Field field<&Workspace::urgent> = 4;
template <> inline constexpr Source::Field field<&Workspace::hidden> = 5;
template <> inline constexpr Source::Field field<&Workspace::windows> = 6;

// What a compositor may or may not be able to do.
enum class Feature : std::uint8_t {
    windows,          // Desktop::windows()
    focus,            // and close
    minimize,         // on request
    maximize,         // on request
    fullscreen,       // on request
    window_workspace, // Window::workspace, Workspace::windows
    attention,        // Window::attention
    sandbox,          // Window::sandbox
    identifier,       // Window::identifier
    move_window,      // to another workspace
    workspaces,       // Desktop::workspaces()
    activate,         // a workspace
    picture,          // of a window
    count,
};

class Desktop {
  public:
    // Parts of the data that are only collected while someone reads them.
    enum class Part : std::uint8_t { windows, workspaces, details };

    // Fills the desktop and carries out actions. It is called only while it is
    // set, and only about windows and workspaces that exist.
    using PictureTaken = std::function<void(Result<std::shared_ptr<const Pixels>> pixels)>;
    class Backend {
      public:
        virtual ~Backend() = default;
        // May add data at once or later, but must not block. Before details
        // start, the other two parts have started. They stop after it.
        virtual void start(Part part) = 0;
        // The data of the part is removed afterwards.
        virtual void stop(Part part) noexcept = 0;

        virtual void focus(Window &window) = 0;
        virtual void close(Window &window) = 0;
        virtual void set_minimized(Window &window, bool minimized) = 0;
        virtual void set_maximized(Window &window, bool maximized) = 0;
        virtual void set_fullscreen(Window &window, bool fullscreen) = 0;
        // The details have started, but may not have arrived yet.
        virtual void move(Window &window, Workspace &workspace) = 0;
        virtual void activate(Workspace &workspace) = 0;
        // The identifier of the window is known. Destroying the result cancels it.
        // Otherwise it calls back once, later, and may be destroyed by that.
        virtual Result<std::shared_ptr<void>> take_picture(Window &window, int width, int height,
                                                           PictureTaken done) = 0;
    };

    explicit Desktop(Loop &loop);
    ~Desktop();
    Desktop(const Desktop &) = delete;
    Desktop &operator=(const Desktop &) = delete;

    Loop &loop() const noexcept { return loop_; }

    // Reading. In an effect, these also remember what was read.

    // In the order in which they appeared.
    std::span<const std::unique_ptr<Window>> windows();
    // Sorted by monitor and then by order, including hidden ones.
    std::span<const std::unique_ptr<Workspace>> workspaces();
    // Null if it is gone. Do not keep these pointers, keep the ID.
    Window *window(WindowId id);
    Workspace *workspace(WorkspaceId id);
    // The window with the keyboard. Cheaper than looking for it.
    Window *active_window();
    template <auto Member> const auto &get(Window &window) {
        window.read(field<Member>);
        if constexpr (field<Member> >= field<&Window::workspace>) {
            details_.read(0);
        }
        return window.*Member;
    }
    template <auto Member> const auto &get(Workspace &workspace) {
        workspace.read(field<Member>);
        if constexpr (field<Member> == field<&Workspace::windows>) {
            details_.read(0);
        }
        return workspace.*Member;
    }

    bool supports(Feature feature);

    // Keeps a part up to date for code that is not an effect.
    Source::Hold hold(Part part);

    // Actions. The compositor may refuse any of them. Whatever happens shows up
    // in the data. They fail at once if the window is gone or the compositor
    // cannot do it.
    Result<void> focus(WindowId window);
    Result<void> close(WindowId window);
    Result<void> set_minimized(WindowId window, bool minimized);
    Result<void> set_maximized(WindowId window, bool maximized);
    Result<void> set_fullscreen(WindowId window, bool fullscreen);
    // Leaves the view alone if it can. Seaside shows the workspace unless both
    // the old and the new one are hidden.
    Result<void> move(WindowId window, WorkspaceId workspace);
    Result<void> activate(WorkspaceId workspace);
    // See Backend. WindowPicture is what to use.
    Result<std::shared_ptr<void>> take_picture(Window &window, int width, int height,
                                               PictureTaken done);

    // The rest is for the backend.

    // It must be set to null before the backend goes, which removes all data.
    void set_backend(Backend *backend);
    void set_supported(Feature feature, bool supported);
    Window &add_window();
    void remove(Window &window);
    Workspace &add_workspace();
    void remove(Workspace &workspace);
    // Takes over the order, and numbers the workspaces of each monitor.
    void sort_workspaces(const std::vector<WorkspaceId> &sorted);
    // These tell the readers if the value is different. Readers of titles and
    // app IDs hear at most ten times a second, because some apps change them all
    // the time and each change means drawing something.
    template <auto Member, typename Value> void set(Window &window, Value &&value) {
        if (window.*Member == value) {
            return;
        }
        window.*Member = std::forward<Value>(value);
        if constexpr (field<Member> <= field<&Window::app_id>) {
            text_changed(window, field<Member>);
        } else {
            window.changed(field<Member>);
        }
        if constexpr (field<Member> == field<&Window::active>) {
            active_changed(window);
        }
    }
    template <auto Member, typename Value> void set(Workspace &workspace, Value &&value) {
        if (workspace.*Member != value) {
            workspace.*Member = std::forward<Value>(value);
            workspace.changed(field<Member>);
        }
    }
    // Workspace::windows follows Window::workspace.
    void set_workspace(Window &window, WorkspaceId workspace);

    static constexpr std::chrono::milliseconds text_pause{100};

  private:
    class PartService final : public Service {
      public:
        PartService(Desktop &desktop, Part part) noexcept : desktop_(desktop), part_(part) {}
        bool running = false;

      private:
        void start() override { desktop_.start(part_); }
        void stop() noexcept override { desktop_.stop(part_); }
        Desktop &desktop_;
        Part part_;
    };
    class Features final : public Source {};
    enum : Source::Field { list_field, alive_field, active_field };

    PartService &service(Part part) noexcept;
    void start(Part part);
    void stop(Part part) noexcept;
    void clear(Part part) noexcept;
    Window *find(WindowId id) noexcept;
    Workspace *find(WorkspaceId id) noexcept;
    void active_changed(Window &window) noexcept;
    void text_changed(Window &window, Source::Field changed);
    void report_text();
    Result<Window *> target(WindowId id, Feature feature, const char *action);

    Loop &loop_;
    // Sorted by ID.
    std::vector<std::unique_ptr<Window>> windows_;
    std::vector<std::unique_ptr<Workspace>> workspaces_;
    PartService windows_service_{*this, Part::windows};
    PartService workspaces_service_{*this, Part::workspaces};
    PartService details_{*this, Part::details};
    // What the details need.
    Source::Hold details_holds_[2];
    Features features_;
    std::uint32_t supported_ = 0;
    Backend *backend_ = nullptr;
    WindowId active_{};
    std::uint64_t last_id_ = 0;
    Loop::Timer text_timer_;
    Loop::Clock::time_point last_text_{};
};

} // namespace minnow::desktop
