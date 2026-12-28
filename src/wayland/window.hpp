#pragma once

#include "base/error.hpp"
#include "base/loop.hpp"
#include "wayland/buffers.hpp"
#include "wayland/connection.hpp"
#include "wayland/geometry.hpp"
#include "wayland/input.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct wl_buffer;
struct wl_region;
struct wl_surface;
struct wp_fractional_scale_v1;
struct wp_viewport;
struct xdg_popup;
struct xdg_positioner;
struct xdg_surface;
struct xdg_toplevel;
struct zwlr_layer_surface_v1;
struct zxdg_toplevel_decoration_v1;
struct ext_background_effect_surface_v1;

// Windows of every kind: bars and panels (LayerWindow), menus on top of them
// (Popup) and normal ones (Toplevel). The lock screen has its own in
// session_lock.hpp.
//
//     class Clock : public WindowOwner {
//         LayerWindow window{connection, *this, {.anchors = {.top = true}, .size = {80, 30}}};
//         void prepare(Changes &changes) override { changes.damage.add(digits); }
//         void paint(const Frame &frame) override { ... }
//     };
//     clock.window.show();           // the first frame follows by itself
//     clock.window.request_frame();  // when the time changes
namespace minnow::wayland {

class Seat;
class Popup;

struct Margins {
    int top = 0, right = 0, bottom = 0, left = 0;
    bool operator==(const Margins &) const = default;
};

// What is different in the next frame.
struct Changes {
    // In real pixels. Nothing here means that no frame is needed. For the first
    // frame and after resized() everything is painted, whatever this says.
    Damage damage{};
    // Set this if the whole window has a single color, premultiplied ARGB. It
    // then needs no memory for pixels, and paint() is not called.
    std::optional<std::uint32_t> solid{};
};

// Whoever draws a window and handles its input. All of this runs from the loop,
// never inside a call that was made to a window. Calls may hide or destroy the
// window, except in prepare() and paint(), which may only hide it. The frame is
// over then, and its pixels are gone.
class WindowOwner {
  public:
    // The compositor is ready for a frame that was asked for. Now is the time to
    // lay out and to find out what changed.
    virtual void prepare(Changes &changes) = 0;
    virtual void paint(const Frame &frame) = 0;

    // The size or scale is new. A frame follows by itself.
    virtual void resized() {}
    // The compositor took the window away, or its monitor or parent is gone. It
    // is hidden already, and show() may bring it back.
    virtual void closed() {}
    // The user wants to close a Toplevel. Nothing happens unless this hides it.
    virtual void close_requested() {}

    // Positions count from the content, without around(). They stay the same
    // when the room around it changes under a pointer that rests.
    // There is no leave when the window is hidden with the pointer in it.
    virtual void pointer(const PointerEvent &) {}
    virtual void touch(const TouchEvent &) {}
    // Whether keys go to this window. The compositor may send them to a window it
    // is a popup of, see Popup::Options::keyboard.
    virtual void keyboard_focus(bool) {}
    // Comes after the focus, and whenever something in it changes.
    virtual void keyboard_state(const KeyboardState &) {}
    virtual void key(const KeyEvent &) {}
    virtual void edit_text(const TextEdit &) {}

  protected:
    ~WindowOwner() = default;
};

class Window {
  public:
    virtual ~Window();
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;

    // Asks the compositor for the window. It appears with its first frame. Does
    // nothing if it is visible already.
    Result<void> show();
    // Removes the window and frees its buffers and everything else it has in the
    // compositor. Popups on it are closed first. Other settings are kept.
    void hide() noexcept;
    // From show() until hide() or closed().
    bool visible() const noexcept { return surface_ != nullptr; }
    // Whether the compositor has shown the newest frame.
    bool up_to_date() const noexcept { return mapped_ && frame_callback_ == nullptr; }

    // Calls prepare() and paint() as soon as the compositor is ready, at most
    // once for each time the monitor refreshes. Costs nothing to call again.
    void request_frame();

    // In logical pixels, together with around(). Empty until the compositor has
    // decided.
    Size size() const noexcept { return size_; }
    // How much of that is only room around the content, for its shadow. Nothing
    // is ever placed or sized by it, and it lets clicks through.
    virtual Margins around() const noexcept { return {}; }
    // What a popup belongs to. Null for other windows, and once that was destroyed.
    virtual Window *parent() const noexcept { return nullptr; }
    // The size without around().
    Size content_size() const noexcept;
    Size pixel_size() const noexcept;
    // Real pixels for each logical one, for example 1.5.
    double scale() const noexcept { return scale_ / 120.0; }

    // The cursor while the pointer is in this window.
    void set_cursor(Cursor cursor);
    // The text field that has the focus, or none. Input methods and on-screen
    // keyboards work while there is one. When the focus moves to another field,
    // pass none first, so that they start over.
    void set_text_field(std::optional<TextField> field);

    // Where the window reacts to the pointer and touch, in logical pixels. The
    // rest lets clicks through. All of the content at first, and with nullopt.
    void set_input_area(std::optional<std::vector<Area>> areas);
    // Parts that are certain to be opaque, so what is behind them need not be drawn.
    void set_opaque_area(std::vector<Area> areas);
    // Where the compositor blurs what is behind the window, if it can.
    void set_blur_area(std::vector<Area> areas);

    // Replaces shared memory, for example to draw with the GPU, or goes back to
    // it with null. The next frame paints everything. Allowed in paint(), which
    // then has to stop painting.
    void set_buffers(std::unique_ptr<Buffers> buffers);

    Connection &connection() const noexcept { return connection_; }
    // Null while hidden.
    wl_surface *surface() const noexcept { return surface_.get(); }

  protected:
    Window(Connection &connection, WindowOwner &owner);

    // What each kind of window adds. create_role() may leave things as they are
    // when it fails; destroy_role() follows.
    virtual Result<void> create_role() = 0;
    virtual void destroy_role() noexcept = 0;
    virtual void acknowledge(std::uint32_t serial) = 0;
    virtual bool wants_keyboard() const noexcept = 0;
    // Whether dead keys and compose sequences make characters.
    virtual bool composes() const noexcept { return text_field_.has_value(); }
    virtual bool can_have_popups() const noexcept { return true; }
    // Whether keys for the window it belongs to are for this one.
    virtual bool takes_keys_of_parent() const noexcept { return false; }
    // A popup needs keys, and may only get those sent to this window. Returns
    // whether the compositor has to hear about it before the popup appears.
    virtual bool lend_keyboard() { return false; }
    // Takes it back if no popup needs it any more.
    virtual void take_keyboard_back() {}
    // The first frame has been committed.
    virtual void appeared() {}
    bool popups_need_keyboard() const noexcept;
    // Whether to ask for a size with a commit before the first frame.
    virtual bool asks_first() const noexcept { return true; }
    // Whether it may take the size and place it was given last.
    virtual bool may_confirm() const noexcept { return true; }
    virtual zwlr_layer_surface_v1 *layer_surface() const noexcept { return nullptr; }
    virtual xdg_surface *shell_surface() const noexcept { return nullptr; }

    // The compositor has decided on a size, to be confirmed with this serial.
    void configure(Size size, std::uint32_t serial);
    void set_size(Size size);
    // Something other than the picture changed and has to be sent.
    void changed();
    // Sends it now, before anything that follows. If it has to wait for the next
    // picture, it still does.
    void send_changes();
    void around_changed();
    // Also if only that has changed, and not the size of the content.
    void resize_around(const Margins &before);
    void close();
    // The window can only be on this monitor, and closes when it is removed.
    void stay_on(const Monitor &monitor) noexcept;
    WindowOwner &owner() const noexcept { return owner_; }
    const std::vector<Popup *> &popups() const noexcept { return popups_; }

  private:
    friend class Connection;
    friend class Popup;
    friend class Seat;
    friend struct Connection::Internal;
    struct Events;

    void create_surface();
    void update();
    void draw();
    void commit(const Damage &damage, std::optional<std::uint32_t> solid);
    void send_state();
    void send_region(void (*request)(wl_surface *, wl_region *), const std::vector<Area> &areas);
    void send_blur();
    void ask_for_callback();
    void buffer_available();
    // Paints everything as soon as possible, whatever it was waiting for.
    void start_over();
    void schedule_frame();
    void set_scale(std::uint32_t scale);
    void guess_scale();
    void monitor_removed(wl_output *output);
    // The innermost popup that takes the keys sent to this window, or itself.
    Window &key_target() noexcept;

    Connection &connection_;
    WindowOwner &owner_;
    Owned<wl_surface> surface_;
    Owned<wp_viewport> viewport_;
    Owned<wp_fractional_scale_v1> fractional_scale_;
    Owned<ext_background_effect_surface_v1> effect_;
    Owned<wl_callback> frame_callback_;
    Owned<wl_callback> around_callback_;
    std::unique_ptr<Buffers> buffers_;
    Owned<wl_buffer> solid_buffer_;
    Loop::Timer quiet_;
    Loop::Timer retry_;           // runs after a frame could not get a buffer
    std::vector<Popup *> popups_; // the newest last
    std::vector<wl_output *> entered_;
    wl_output *home_ = nullptr;

    std::optional<std::vector<Area>> input_area_;
    std::vector<Area> opaque_area_;
    std::vector<Area> blur_area_;
    std::optional<TextField> text_field_;

    // around() as the compositor knows it, and as it counts in positions.
    Margins sent_around_, placed_around_;
    Size size_;
    Size drawn_size_; // real pixels of the last frame, or empty to paint everything
    std::optional<std::uint32_t> solid_; // the color of the last frame, if it had only one
    std::uint32_t scale_ = 120;
    std::uint32_t serial_ = 0;
    Cursor cursor_ = Cursor::normal;
    bool configured_ = false;
    bool unconfirmed_ = false;    // serial_ has not been acknowledged
    bool scale_known_ = false;    // the compositor has sent one
    bool news_ = false;           // the owner has not heard about the new size
    bool resized_ = false;        // draw now, without waiting for the monitor
    bool around_resized_ = false; // what else changed waits for the next picture
    bool frame_wanted_ = false;
    bool commit_wanted_ = false;
    bool regions_changed_ = false;
    bool mapped_ = false; // has shown a frame
    bool scheduled_ = false;
    bool failing_ = false; // the owner knows that there are no buffers
};

enum class Layer : std::uint8_t { background, bottom, top, overlay };
// on_demand gets keys when the user clicks the window, exclusive as long as it
// is visible.
enum class KeyboardMode : std::uint8_t { none, exclusive, on_demand };

struct Anchors {
    bool top = false, bottom = false, left = false, right = false;
    bool operator==(const Anchors &) const = default;
};

// A bar, panel, wallpaper or overlay: a window at a fixed place on one monitor.
class LayerWindow final : public Window {
  public:
    struct Options {
        // Tells other programs what this is, for example "minnow-bar".
        std::string name = "minnow";
        // The name of the monitor. Empty lets the compositor choose.
        std::string monitor{};
        Layer layer = Layer::top;
        // The edges it sticks to. Without any it is in the middle.
        Anchors anchors{};
        Margins margins{};
        // A width or height of 0 fills the space between two anchored edges.
        Size size{};
        // Room for a shadow. The content stays where it is, and reserves as much
        // as without. What would be outside of the monitor is left out.
        Margins around{};
        // How much room other windows leave, usually the height of a bar. -1
        // ignores the room that others have reserved.
        int reserve = 0;
        KeyboardMode keyboard = KeyboardMode::none;
        bool operator==(const Options &) const = default;
    };

    LayerWindow(Connection &connection, WindowOwner &owner, Options options);
    ~LayerWindow() override;

    const Options &options() const noexcept { return options_; }
    Margins around() const noexcept override;
    // Changes a visible window in place, without drawing it again unless its size
    // changes. A new name or monitor takes effect with the next show().
    Result<void> change(Options options);
    // If the room around the content grows at the top or left, popups would be at
    // the wrong place for one frame. Call this before change(). When it returns
    // true, the compositor has been asked for their new places. After its answer,
    // call change(), and everything moves at once.
    bool move_popups_first(const Options &options);

  private:
    struct Events;
    Result<void> create_role() override;
    void destroy_role() noexcept override;
    void acknowledge(std::uint32_t serial) override;
    bool wants_keyboard() const noexcept override;
    zwlr_layer_surface_v1 *layer_surface() const noexcept override { return role_.get(); }
    bool lend_keyboard() override;
    void take_keyboard_back() override;
    void send_keyboard();
    // What the compositor is told, which knows nothing about the room around.
    Options sent_options() const noexcept;
    static Margins room_around(const Options &options) noexcept;
    void send_options(const Options *previous);

    void appeared() override;

    Options options_;
    bool appeared_ = false;  // has committed a frame
    bool lent_ = false;      // has the keyboard for a popup
    bool returning_ = false; // still has it, but the compositor will take it back
    Owned<zwlr_layer_surface_v1> role_;
    bool popups_asked_ = false; // move_popups_first() waits for the answer
};

// A menu, tooltip or anything else that belongs to another window and may reach
// outside of it. Popups may have popups. One can be shown before its parent has
// appeared, and then follows it.
class Popup final : public Window {
  public:
    // The numbers are those of xdg_positioner.
    enum class Side : std::uint8_t {
        center,
        top,
        bottom,
        left,
        right,
        top_left,
        bottom_left,
        top_right,
        bottom_right,
    };

    struct Options {
        Size size{};
        // Room for a shadow. The popup is placed as if it was not there.
        Margins around{};
        // The part of the parent it belongs to, such as a button. In logical
        // pixels, and inside the parent.
        Area anchor{};
        // The point of the anchor it is attached to, and the direction it
        // extends to from there. {bottom, bottom} is a centered menu below.
        Side attach = Side::bottom;
        Side extend = Side::bottom;
        int offset_x = 0, offset_y = 0;
        // What the compositor may do if it does not fit on the monitor.
        bool flip = true, slide = true, resize = false;
        // Set for menus: a click outside closes it, and some compositors send it
        // the keys. Use the action of the click or key press that opened it. The
        // compositor may refuse, and then closes it at once.
        std::optional<UserAction> grab{};
        // Other compositors send the keys to the bar or panel it belongs to. With
        // this they come here, and the bar asks for the keyboard if it has none.
        bool keyboard = false;
        bool operator==(const Options &) const = default;
    };

    Popup(Window &parent, WindowOwner &owner, Options options);
    ~Popup() override;

    // Moves or resizes a visible popup. The compositor decides on the final place.
    // grab only counts for the next show().
    Result<void> change(Options options);
    const Options &options() const noexcept { return options_; }
    Margins around() const noexcept override { return options_.around; }
    // Relative to the parent, once the compositor has decided.
    int x() const noexcept { return place_.x; }
    int y() const noexcept { return place_.y; }
    // Null after it was destroyed.
    Window *parent() const noexcept override { return parent_; }

  private:
    struct Events;
    friend class LayerWindow;
    friend class Window;
    Result<void> create_role() override;
    void destroy_role() noexcept override;
    void acknowledge(std::uint32_t serial) override;
    void send_geometry(); // which part is the content
    bool wants_keyboard() const noexcept override;
    bool takes_keys_of_parent() const noexcept override { return options_.keyboard; }
    // Returns whether the compositor has to hear about it first.
    bool borrow_keyboard();
    bool asks_first() const noexcept override;
    bool may_confirm() const noexcept override { return !waits_for_parent_; }
    xdg_surface *shell_surface() const noexcept override { return shell_surface_.get(); }
    Owned<xdg_positioner> make_positioner() const;
    void attach_to_parent();
    void create_popup();
    void reposition();
    // The content of the parent is about to move this far inside of its window.
    // Returns false if this popup cannot get ready for that.
    bool expect_parent(int x, int y);
    // The parent sends the change, or has changed its mind and moves by nothing.
    void follow_parent(int x, int y);

    Window *parent_; // null after it was destroyed
    Options options_;
    Area place_;
    bool attached_ = false;
    std::shared_ptr<bool> waiting_; // for the keyboard, before it appears
    bool waits_for_parent_ = false;
    int expected_x_ = 0, expected_y_ = 0;
    bool has_geometry_ = false; // the compositor knows which part is the content
    Owned<xdg_surface> shell_surface_;
    Owned<xdg_popup> role_;
};

// A normal window, for things like settings. The compositor draws the title bar
// if it can.
class Toplevel final : public Window {
  public:
    struct Options {
        std::string title{};
        std::string app_id = "minnow";
        // The size to start with. The compositor and the user may choose another.
        Size size{};
        // 0 means no limit.
        Size smallest{}, largest{};
        bool operator==(const Options &) const = default;
    };

    Toplevel(Connection &connection, WindowOwner &owner, Options options);
    ~Toplevel() override;

    // A new size only counts for the next show().
    Result<void> change(Options options);
    const Options &options() const noexcept { return options_; }
    bool active() const noexcept { return active_; }
    bool fullscreen() const noexcept { return fullscreen_; }

  private:
    struct Events;
    Result<void> create_role() override;
    void destroy_role() noexcept override;
    void acknowledge(std::uint32_t serial) override;
    bool wants_keyboard() const noexcept override { return true; }
    xdg_surface *shell_surface() const noexcept override { return shell_surface_.get(); }
    void send_options();

    Options options_;
    Size wanted_;
    bool active_ = false, fullscreen_ = false;
    Owned<xdg_surface> shell_surface_;
    Owned<xdg_toplevel> role_;
    Owned<zxdg_toplevel_decoration_v1> decoration_;
};

} // namespace minnow::wayland
