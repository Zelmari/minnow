#pragma once

#include "paint/raster.hpp"
#include "shell/activation.hpp"
#include "shell/graphics.hpp"
#include "shell/placement.hpp"
#include "shell/scene.hpp"
#include "wayland/clipboard.hpp"
#include "wayland/connection.hpp"
#include "wayland/window.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace minnow::shell {

class Tooltip;
class View;

// Everything that windows on the same compositor share.
class Screen {
  public:
    Screen(Toolkit &toolkit, wayland::Connection &connection, gpu::Gpu::Options gpu = {});
    ~Screen();
    Screen(const Screen &) = delete;
    Screen &operator=(const Screen &) = delete;

    Toolkit &toolkit() const noexcept { return toolkit_; }
    wayland::Connection &connection() const noexcept { return connection_; }
    paint::Raster &raster() noexcept { return raster_; }
    // Null until a window has needed the GPU.
    const Graphics *graphics() const noexcept { return graphics_.get(); }
    // A config was loaded, so what did not work with the GPU may work now.
    void retry_gpu();

    // The last click, key press or touch in one of our windows, if it was just
    // now. The compositor wants to see it before it opens a menu.
    std::optional<wayland::UserAction> user_action() const;
    // Whether popups should leave the keyboard alone unless they need it.
    bool popups_lose_keyboard() { return on_sway(); }
    // Whether bars and panels with keyboard = "on_click" lose it when they change.
    bool changes_lose_keyboard() { return on_sway(); }
    ActivationTokens &activation() noexcept { return activation_; }
    // The monitor of that window. With several monitors, this is the best guess
    // for where the user is looking. Empty if there is no monitor.
    std::string likely_monitor() const;

    // Windows that are visible, the newest last.
    const std::vector<View *> &views() const noexcept { return views_; }
    View *find(const ui::Tree *tree) const noexcept;

    void copy(std::string_view text);
    void paste(View &view);
    // node: the element it belongs to, or null to hide it.
    void show_tooltip(View &view, const ui::Node *node);
    // Destroys it a little later, when nothing of it is running any more.
    void retire(std::unique_ptr<View> view);
    // Gives back memory that was only needed for a moment, once it was quiet for
    // this long. It may take twice as long, to share a wakeup.
    void tidy_later(std::chrono::seconds quiet = std::chrono::seconds(5)) {
        quiet_.start(quiet, quiet);
    }

  private:
    friend View;
    void acted(const View &view, const wayland::UserAction &action);
    // A mouse button or finger goes down in a window, on this element or none.
    void pressed(View &view, const ui::Node *element);
    // It went up, and the handlers for that have run.
    void released();
    void keyboard_left(View &from);
    void follow_click();
    bool on_sway();
    // Runs when the compositor has said everything it had to say until now.
    void after_answers(std::function<void()> callback);
    bool open_clipboard();
    void read_clipboard();
    void hide_tooltip();
    void empty();
    Graphics &use_graphics();
    bool gpu_works() const noexcept { return !graphics_ || graphics_->problem().empty(); }

    Toolkit &toolkit_;
    wayland::Connection &connection_;
    paint::Raster raster_;
    gpu::Gpu::Options gpu_options_;
    std::unique_ptr<Graphics> graphics_; // goes after all windows
    // First, because windows that go away start the timer.
    Loop::Timer quiet_;
    std::vector<View *> views_;
    std::vector<std::unique_ptr<View>> retired_;
    wayland::UserAction action_;
    Loop::Clock::time_point action_time_{};
    std::string action_monitor_;
    ActivationTokens activation_;
    std::unique_ptr<wayland::Clipboard> clipboard_;
    View *pasting_ = nullptr;
    // Clicks in our windows, and those that cannot move the keyboard any more.
    unsigned clicks_ = 0, settled_clicks_ = 0;
    bool released_ = false;
    std::optional<bool> on_sway_; // once somebody has asked
    bool keyboard_leaving_ = false;
    bool pointer_crossed_ = false; // into or out of a window of ours since then
    bool clipboard_known_ = false;
    std::unique_ptr<Tooltip> tooltip_;
    Loop::Hook hook_;
};

// A window on the screen that shows a scene. The kinds of windows derive from
// it, and decide on the size and place.
class View : public wayland::WindowOwner {
  public:
    explicit View(Screen &screen) noexcept : screen_(screen) {}
    virtual ~View();
    View(const View &) = delete;
    View &operator=(const View &) = delete;

    Screen &screen() const noexcept { return screen_; }
    wayland::Window &window() const noexcept { return *window_; }
    Scene *scene() const noexcept { return scene_.get(); }
    // Shows something else in the same window, without a gap.
    void set_scene(std::unique_ptr<Scene> scene);

    Result<void> show();
    // Lets it fade out if it wants to. Then, or at once, gone() is called.
    void close();
    // The same without waiting for anything.
    void hide();
    // Looks again at which size and place it should have.
    void rearrange();

    // The name of its monitor, or empty if that is not known.
    virtual std::string monitor() const { return {}; }
    // The side that leads away from the edge of the monitor it is at.
    virtual Side inward() const { return Side::bottom; }
    // The window it is a popup of, or null.
    virtual const View *parent_view() const { return nullptr; }
    // What its content may be as large as, in logical pixels.
    wayland::Size room() const;

  protected:
    // The wayland window, set by the constructor of each kind.
    void set_window(std::unique_ptr<wayland::Window> window) { window_ = std::move(window); }
    // Tells the compositor about a new size or place. Returns whether it has to
    // answer before the next frame makes sense.
    virtual bool arrange() = 0;
    // given: what the config says about it. before: the room it has so far.
    wayland::Margins shadow_room(const std::optional<api::Edges> &given,
                                 const wayland::Margins &before);
    // The user wants it to go away: with Escape, or with a click elsewhere.
    virtual void escaped() {}
    // In another window of ours, but not in a popup of this one. The handlers of
    // the element run later.
    virtual void clicked_outside(View & /*where*/, const ui::Node * /*element*/) {}
    // They have run, and what they changed had its effect.
    virtual void click_ended() {}
    // It had the keyboard, and now another program has it. Not because of a click
    // in another window of ours.
    virtual void keyboard_lost() {}
    // The user has turned to something else. Now the keyboard may go there.
    virtual void release_keyboard() {}
    // Because of a click, and not only for a moment while it opens.
    bool keyboard_is_here() const noexcept { return has_keyboard_ && (had_keyboard_ || clicked_); }
    // It is hidden, because it has faded out or the compositor has closed it.
    virtual void gone(bool /*by_compositor*/) {}
    virtual bool wants_blur() const { return false; }

  private:
    friend Scene;
    friend Screen;
    void prepare(wayland::Changes &changes) final;
    // Draws with the GPU from now on, or not any more. Returns whether that changed, so
    // this frame has to start over.
    bool switch_drawing();
    void paint(const wayland::Frame &frame) final;
    void resized() final { resized_ = true; }
    void closed() final;
    void pointer(const wayland::PointerEvent &event) final;
    void touch(const wayland::TouchEvent &event) final;
    void keyboard_focus(bool focused) final;
    void key(const wayland::KeyEvent &event) final;
    void edit_text(const wayland::TextEdit &edit) final;

    void show_cursor(ui::Cursor cursor);
    void show_tooltip(const ui::Node *node) { screen_.show_tooltip(*this, node); }
    void show_text_input(const ui::TextInput &input);
    void faded_out();
    void left() noexcept;
    // Whether it is this window or a popup on it.
    bool belongs_to(const View &other) const;
    std::shared_ptr<View *> self();
    void hold_place(int buttons);
    void begin();
    void fit();
    void hold();
    void describe_areas();

    Screen &screen_;
    std::unique_ptr<Scene> scene_;
    std::unique_ptr<wayland::Window> window_;
    std::unique_ptr<WindowEffects> effects_; // while something in it needs the GPU
    std::optional<paint::Point> pointer_;
    ui::Modifiers modifiers_;
    ui::Handle text_field_;
    // What the opaque and blurred areas were worked out from.
    struct Shape {
        wayland::Size size{};
        wayland::Margins around{};
        paint::Corners corners{};
        bool opaque = false, blur = false;
        bool operator==(const Shape &) const = default;
    } shape_;
    std::shared_ptr<View *> self_; // for answers that may come too late
    int held_ = 0;                 // buttons and fingers that are down
    bool room_waits_ = false;      // for them, to change
    bool has_keyboard_ = false;
    bool had_keyboard_ = false;  // for more than a moment, since it opened
    bool left_keyboard_ = false; // just now
    bool clicked_ = false;       // the last click was in it or in a popup of it
    bool composing_ = false;
    bool resized_ = false;
    bool holding_ = false;  // waits for the answer to a new size
    bool replaced_ = false; // the scene took the place of another one
};

} // namespace minnow::shell
