#pragma once

#include "base/gpu_reason.hpp"
#include "paint/canvas.hpp"
#include "text/text.hpp"
#include "ui/damage.hpp"
#include "ui/defaults.hpp"
#include "ui/node.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Elements on screen: layout, drawing, input and animation of one window.
//
// A window does this for every frame:
//
//     tree.resize(width, height, scale);          // after it got a new size
//     const Damage &damage = tree.update(now);    // layout and animation
//     tree.paint(canvas, damage.areas());
//
// and passes on input as it arrives. The tree asks for frames and timers
// through Host. If nothing changes it asks for nothing.
struct YGConfig;

namespace minnow::ui {

using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;

enum class Button : std::uint8_t { left, right, middle, back, forward, other };

struct TextPart;

struct Modifiers {
    bool shift = false, control = false, alt = false, super = false;
    bool operator==(const Modifiers &) const = default;
};

// Keys that elements react to. The numbers are X11 keysyms, which Wayland uses
// too, so any keysym can be cast to this.
enum class Key : std::uint32_t {
    none = 0,
    space = 0x20,
    a = 0x61,
    c = 0x63,
    v = 0x76,
    x = 0x78,
    y = 0x79,
    z = 0x7a,
    left_tab = 0xfe20, // Shift and Tab
    backspace = 0xff08,
    tab = 0xff09,
    enter = 0xff0d,
    escape = 0xff1b,
    home = 0xff50,
    left = 0xff51,
    up = 0xff52,
    right = 0xff53,
    down = 0xff54,
    page_up = 0xff55,
    page_down = 0xff56,
    end = 0xff57,
    insert = 0xff63,
    keypad_enter = 0xff8d,
    remove = 0xffff, // Delete
};

struct KeyInput {
    Key key = Key::none;
    std::string_view text; // what it types, empty for keys such as Escape
    Modifiers modifiers;
    bool repeat = false;
};

struct ScrollInput {
    paint::Point delta; // logical pixels, down and right are positive
    // For wheels, how many notches, also fractions. For touchpads 0.
    paint::Point notches;
    // The fingers left the touchpad. Scrolling may glide on.
    bool finished = false;
};

// What happened, for a handler.
struct Event {
    enum class Phase : std::uint8_t { start, move, end };

    Prop handler{};          // such as Prop::on_click
    paint::Point position{}; // logical pixels from the top left of the element
    Button button = Button::left;
    Modifiers modifiers{};
    int clicks = 1; // on_click: 2 for the second click of a double click
    // on_drag: how far from where it started. on_scroll: how far to scroll.
    paint::Point delta{};
    paint::Point notches{};     // on_scroll, see ScrollInput
    Phase phase = Phase::start; // on_drag
    // on_key, on_key_release. Letters typed into a password entry never come here.
    Key key = Key::none;
    // on_key: what it types. on_link: where it leads. on_change and on_submit of an
    // entry: its text, which is only valid until the entry changes.
    std::string_view text{};
    bool repeat = false;
    float value = 0;       // on_change of a slider
    bool checked = false;  // on_change of a switch
    bool dragging = false; // on_change of a slider: more changes will follow
};

// What an input method needs to know. Empty unless a text entry has the focus.
struct TextInput {
    bool active = false;
    paint::Rect caret;      // logical pixels in the window
    std::string_view text;  // around the caret, at most 4000 bytes
    std::size_t cursor = 0; // byte positions in text
    std::size_t anchor = 0;
};

// Implemented by whoever shows the tree. Only handle(), request_paste() and
// closed() may change it, in any way.
class Host {
  public:
    virtual ~Host() = default;

    // Something changed or moves: call Tree::update() when the next frame may be
    // drawn. Comes once until then, or until Tree::hide(). Must not call
    // update() itself.
    virtual void request_frame() = 0;
    // Call Tree::wake() once at this time. Replaces the last request, and
    // without a time there is nothing to wait for. Must not call wake() itself.
    virtual void wake_at(std::optional<Time> time) = 0;
    // Runs a handler. For on_key and on_scroll, true means that it is dealt
    // with. Otherwise the elements around it are asked, and then it does what
    // it does by default. The node may be destroyed.
    virtual bool handle(Node &node, std::uint32_t callback, const Event &event) = 0;

    // A list needs a row: put content into this empty column. The row is
    // destroyed when it is far out of sight.
    virtual void fill_row(Node & /*list*/, std::uint32_t /*callback*/, std::size_t /*index*/,
                          Node & /*row*/) {}
    virtual void cursor_changed(Cursor /*cursor*/) {}
    // Show the tooltip of this element, or show it again because something about
    // it has changed. Null: hide it.
    virtual void tooltip_changed(Node * /*node*/) {}
    // Put this on the clipboard, or into the primary selection.
    virtual void copy(std::string_view /*text*/, bool /*primary*/) {}
    // Wants the clipboard. Answer with Tree::paste(), now or later.
    virtual void request_paste(bool /*primary*/) {}
    virtual void text_input_changed(const TextInput & /*input*/) {}
    // After Tree::close(): everything has faded out.
    virtual void closed() {}
};

// One use of an icon or picture. Destroying it gives the pixels back.
class Picture {
  public:
    virtual ~Picture() = default;
    // Null while there is nothing to draw. Stays valid until the picture is
    // reported as changed.
    virtual const paint::Image *image() const noexcept = 0;
    // The size of the file itself in its own pixels, or 0 if it is not known.
    virtual paint::Point natural_size() const noexcept = 0;
    // Only the shape counts, and it is drawn in the color of the text.
    virtual bool single_color() const noexcept = 0;
    // There will be nothing to draw, unless it is reported as changed.
    virtual bool lost() const noexcept { return false; }
};

// Icons and pictures by name. The image part does the work.
class Pictures {
  public:
    struct Request {
        // The name of an icon, the path of a file, the name of a minnow::Picture, or
        // still_prefix and the identifier of a window. For an icon there can be several, each on
        // its own line, and the first that exists is shown.
        std::string_view source;
        bool icon = false;
        // Logical pixels. 0 leaves a side of a picture free.
        int width = 0, height = 0;
        float scale = 1;
        Fit fit = Fit::contain;
        paint::Color color{}; // of the text around it, for icons that adapt to it
        // Only for windows: after how many seconds another picture is taken, or 0.
        float refresh_every = 0;
        const WindowPictureSettings *window_pictures = nullptr;
    };
    virtual ~Pictures() = default;
    // Call Context::picture_changed() with this element whenever there is
    // something new to draw, but not from inside of this function.
    virtual std::unique_ptr<Picture> request(const Request &request, Handle element) = 0;
};

using gpu::live_prefix;

// Draws what only the GPU can, on the canvas that was given to Tree::paint().
class Effects {
  public:
    virtual ~Effects() = default;
    struct Shader {
        std::string_view code;
        std::span<const ShaderInput> inputs;
        float time; // seconds since it appeared
        float opacity;
    };
    enum class Drawn : std::uint8_t {
        still,
        moving, // it depends on the time
        broken, // it has a mistake, and will not work the next time either
    };
    // Fills a rounded box.
    virtual Drawn shader(Node &node, const paint::Rect &rect, const paint::Corners &corners,
                         const Shader &shader) = 0;
    // Blurs what is there so far. See blur_reach().
    virtual void blur(const paint::Rect &rect, const paint::Corners &corners, float deviation) = 0;
    // What a window shows, in its own pixels. Null while there is nothing. Calls
    // Context::live_changed() for the element when that changes.
    struct Live {
        int width = 0, height = 0;
        const void *picture = nullptr;
        bool over = false; // there will never be one
    };
    virtual Live live(Node &node, std::string_view window) = 0;
    virtual void live(const Live &live, const paint::Rect &rect, const paint::Corners &corners,
                      float opacity) = 0;
};

// What all trees of a program share. Must outlive every element.
class Context {
  public:
    explicit Context(text::Engine &text, Pictures *pictures = nullptr);
    ~Context();
    Context(const Context &) = delete;
    Context &operator=(const Context &) = delete;

    NodePtr create(Type type) { return std::make_unique<Node>(*this, type); }
    Node *find(Handle handle) const noexcept;
    std::size_t node_count() const noexcept { return count_; }

    // No transitions, no gliding: everything jumps to where it ends.
    void set_reduced_motion(bool on);
    bool reduced_motion() const noexcept { return reduced_motion_; }

    // An icon or picture has loaded, or has other pixels now.
    void picture_changed(Handle element);
    // The window that this element shows looks different now.
    void live_changed(Handle element);
    // Whether windows can be shown live here. If not, elements do not ask for the
    // GPU because of that.
    void set_live_windows(bool on) noexcept { live_windows_ = on; }
    bool live_windows() const noexcept { return live_windows_; }
    // The same for still pictures of windows, which do not need the GPU.
    void set_window_pictures(bool on) noexcept { window_pictures_ = on; }
    bool window_pictures() const noexcept { return window_pictures_; }
    // Measures all text again, after fonts were installed or removed.
    void fonts_changed();

    text::Engine &text() const noexcept { return text_; }
    Pictures *pictures() const noexcept { return pictures_; }

  private:
    friend class Node;
    friend class Tree;
    struct Slot {
        Node *node = nullptr; // or the next free slot
        std::uint32_t generation = 1;
        std::uint32_t next_free = 0;
    };
    std::uint32_t take_slot(Node &node);
    void free_slot(std::uint32_t slot) noexcept;

    text::Engine &text_;
    Pictures *pictures_;
    std::vector<Slot> slots_;
    std::vector<Tree *> trees_;
    YGConfig *yoga_config_;
    std::uint32_t free_ = 0;
    std::size_t count_ = 0;
    bool reduced_motion_ = false;
    bool live_windows_ = false;
    bool window_pictures_ = false;
};

// The elements of one window.
class Tree {
  public:
    Tree(Context &context, Host &host);
    ~Tree();
    Tree(const Tree &) = delete;
    Tree &operator=(const Tree &) = delete;

    // A column that fills the window.
    Node &root() const noexcept { return *root_; }
    // What counts for properties that nobody set. surface: what the root is the
    // content of. Call it again when the defaults have changed.
    void use(std::shared_ptr<const Defaults> defaults, std::optional<Surface> surface);
    const std::shared_ptr<const Defaults> &defaults() const noexcept { return defaults_; }
    Node *focused() const noexcept;

    // --- Size and frames ---

    // The size of the window in real pixels, and how many there are for each
    // logical pixel, such as 1.25. around: room between the edges of the window
    // and the root in whole real pixels, for the shadow of the root.
    void resize(int width, int height, float scale, const paint::Edges &around = {});
    float scale() const noexcept { return scale_; }
    // How large the content would like to be, in logical pixels, for windows
    // that take their size from it. 0 means no limit.
    paint::Point content_size(float max_width, float max_height);
    // How far the shadow of the root reaches out of it, in whole logical pixels.
    paint::Edges shadow_reach() const noexcept;

    // Moves animations on and arranges what changed. Returns what has to be
    // drawn again since the last call. Asks for another frame if something is
    // still moving.
    const Damage &update(Time now);
    // Draws what is inside of these areas. They are cleared first. They can be
    // the damage of this frame, or more if the buffer is older.
    // effects: null if the canvas does not draw with the GPU.
    void paint(paint::Canvas &canvas, std::span<const paint::Area> areas,
               Effects *effects = nullptr);

    // Whether something on screen can only be drawn with the GPU, after update().
    bool needs_gpu() const noexcept { return needs_gpu_; }
    // What that is, and where in the config.
    std::vector<gpu::Reason> gpu_reasons() const;
    // How the config wants it to be used.
    const gpu::Settings &gpu_settings() const noexcept;
    // Without the GPU, elements that need it are in State::fallback after the next
    // update().
    void set_gpu(bool available);

    // Blur can only be drawn again together with everything it depends on, so this makes
    // areas larger. Needed again for areas that were joined after update().
    void widen(Damage &damage) const;

    // While hidden, a tree asks for no frames and frees its layout. Elements
    // stay as they are. Trees start hidden.
    void show();
    void hide();
    bool shown() const noexcept { return shown_; }
    // Lets the root fade out, if it has values for State::leave, then calls
    // Host::closed(). Follow it with hide() or show().
    void close();

    // Runs what wake_at() asked for.
    void wake(Time now);

    // --- Pointer and touch, in logical pixels from the top left of the root ---

    void pointer_move(paint::Point position, Time now);
    // Where a pointer has to go to be on a part of a text. Nothing if the part cannot be
    // seen or the text has no layout yet.
    std::optional<paint::Point> find_part(Node &node, std::size_t part);
    void pointer_leave();
    void pointer_button(Button button, bool pressed, Modifiers modifiers, Time now);
    void pointer_scroll(const ScrollInput &input, Modifiers modifiers, Time now);
    // The first finger works like a pointer that scrolls when it is dragged.
    void touch_down(int finger, paint::Point position, Time now);
    void touch_move(int finger, paint::Point position, Time now);
    void touch_up(int finger, Time now);
    void touch_cancel();
    // The topmost element at this place that reacts to the pointer, or null.
    Node *hit(paint::Point position) const noexcept;

    // --- Keyboard ---

    // The window got or lost the keyboard.
    void keyboard_enter();
    void keyboard_leave();
    // Returns whether something used the key.
    bool key_press(const KeyInput &input, Time now);
    bool key_release(const KeyInput &input, Time now);
    // To the next or previous element in the order of the tree. Goes around.
    bool focus_next(bool backwards = false);
    void clear_focus();

    // --- Text for the entry with the focus ---

    void paste(std::string_view text);
    // From an input method: text that is not final yet, with the cursor in it.
    void compose(std::string_view text, std::size_t cursor);
    void commit(std::string_view text);
    void delete_around(std::size_t before, std::size_t after);

    // Everything as JSON: type, id, position, text, states, role and label of
    // each element. Text in password entries is left out.
    std::string dump() const;

  private:
    friend class Context;
    friend class Node;
    friend struct Yoga;

    // A property on its way from one value to another.
    struct Animation {
        Node *node;
        Value from, to;
        Time start;
        float duration;
        Easing easing;
        Prop prop;
        bool started = false;
        bool find_end = false; // the end is the size that the content needs
    };
    // A button that is held down, or a finger.
    struct Press {
        Handle node;
        paint::Point start;
        Time long_press{};
        // The part of a text that is pressed, or -1, and the text at that moment.
        int part = -1;
        Value text{};
        bool active = false;
        bool dragging = false;
        bool scrolling = false; // moves the content or the scrollbar of an area
        bool used = false;      // the release does nothing more
    };

    // tree.cpp
    void request_frame();
    const Parts &parts() const noexcept { return defaults_ ? defaults_->parts : first_parts; }
    void mark(Node &node, std::uint32_t self, std::uint32_t above);
    void invalidate(Node &node, Prop prop, const Value &before);
    void forget(Node &node) noexcept;
    void forget_layout(Node &node) noexcept;
    void sync_everything(Node &node) noexcept;
    void destroy(Node &node);
    void hide_now(Node &node);
    void damage(const Node &node);
    void damage_ring(const Node &node, float width, float offset);
    void damage_everything(const Node &node);
    void damage_color(const Node &node);
    void add_damage(const paint::Area &area) noexcept;
    paint::Area drawn_area(const Node &node) const noexcept;
    paint::Area extent(const Node &node) const noexcept;
    paint::Area clip_around(const Node &node) const noexcept;
    void use_autofocus();

    // layout.cpp
    void arrange();
    void calculate();
    void sync(Node &node);
    void push_style(Node &node);
    void sync_children(Node &node);
    void check_text(Node &node);
    void place(Node &node, double x, double y, const paint::Area &clip, bool moved, bool covered);
    void place_children(Node &node, double x, double y, const paint::Area &clip, bool moved,
                        bool covered);
    void measure_ends();
    text::Style text_style(const Node &node) const;
    std::vector<text::Span> text_spans(const Node &node, const text::Style &style) const;
    std::unique_ptr<text::Layout> make_layout(const Node &node, float width) const;
    TextPart &measure_text(Node &node, float width);
    void remember(TextPart &text, std::unique_ptr<text::Layout> layout, float limit) const;
    paint::Rect content_box(const Node &node) const noexcept;
    paint::Rect text_box(const Node &node) const noexcept;
    bool uses_text(const Node &node) const noexcept;
    bool ink_stale(const Node &node) const noexcept;
    void request_picture(Node &node);
    void check_window(Node &node);
    void arrange_stack(Node &node);
    float border(float width) const noexcept;
    paint::Edges borders(const Node &node) const noexcept;
    paint::Corners corners(const Node &node) const noexcept;

    // scroll.cpp
    bool scroll_by(Node &node, paint::Point delta, bool smooth);
    bool scroll_far(Node &node, double by, bool smooth);
    // glide: how it gets there. Without a duration it jumps.
    void set_scroll(Node &node, double position, const Transition &glide = {});
    void flick(Node &node);
    bool flicks(const Node &node, Time now) const noexcept;
    static void follow_speed(Node &node, float speed, float seconds) noexcept;
    double content_length(const Node &node) const noexcept;
    void limit_scroll(Node &node, double content);
    void damage_thumb(const Node &node);
    void sync_rows(Node &list);
    void arrange_rows(Node &list, double top, const paint::Area &clip);
    NodePtr make_row(Node &list, std::size_t index);
    void advance_scrolling(Time now);
    void end_scrolling(const Node &around);
    paint::Rect scroll_thumb(const Node &node) const noexcept;

    // effects.cpp
    static unsigned usual_states(const Node &node) noexcept;
    static bool wants_still(const Node &node) noexcept;
    std::optional<gpu::Feature> need(const Node &node) const noexcept;
    bool possible(const Node &node, gpu::Feature feature) const noexcept;
    // Returns whether that changed anything.
    bool refresh_fallback();
    void refresh_effects(Time now);
    static bool visible(const Node &node) noexcept;
    paint::Area blurred_area(const Node &node) const noexcept;
    void paint_shader(Node &node, float opacity);

    // paint.cpp
    void paint_node(paint::Canvas &canvas, Node &node, const paint::Area &area);
    void paint_box(paint::Canvas &canvas, const Node &node);
    void paint_ring(paint::Canvas &canvas, const Node &node);
    // How thick the ring around an element with the focus is, in real pixels.
    float ring_width(const Node &node) const noexcept;
    // How far it reaches out of the element. Negative if it does not.
    float ring_reach(float width, float offset) const noexcept;
    void paint_content(paint::Canvas &canvas, Node &node, float opacity);
    void paint_text(paint::Canvas &canvas, Node &node, paint::Color color);
    // The layout of a text and where it is, in real pixels.
    std::pair<text::Layout *, paint::Point> place_text(Node &node);
    void find_ink(Node &node);
    void paint_picture(paint::Canvas &canvas, Node &node, float opacity);
    // Where a picture of this size goes, and whether something is cut off.
    std::pair<paint::Rect, bool> fit(const Node &node, int width, int height) const noexcept;
    void paint_graph(paint::Canvas &canvas, const Node &node, paint::Color color);
    void paint_entry(paint::Canvas &canvas, Node &node);
    // The parts of a slider or progress bar, in real pixels.
    struct Bar {
        paint::Rect track, fill, knob;
    };
    Bar bar(const Node &node) const noexcept;

    // animate.cpp
    bool animate(Node &node, Prop prop, const Value &from, const Value &to, bool always = false);
    void advance(Time now);
    void refresh_animated(Node &node) noexcept;
    void stop_animations(Node &node, bool below);
    void start_enter(Node &node);
    bool start_leave(Node &node);

    // input.cpp
    paint::Point to_pixels(paint::Point position) const noexcept;
    bool emit(Node &node, Event &event);
    bool emit(Node &node, Event &event, const Value &callback);
    bool emit(Handle node, Event event);
    void set_hover(Node *node);
    void refresh_hover();
    void follow_hover();
    void refresh_cursor();
    void press(Button button, Modifiers modifiers, Time now);
    void release(Button button, Modifiers modifiers, Time now);
    void drag(Time now);
    void click(Node &node, Modifiers modifiers);
    int part_under_pointer(Node *node);
    static bool can_click(const Node &node, const StyledPart &part) noexcept;
    void click_part(Node &node, const Value &text, int part, Modifiers modifiers);
    void cancel_press();
    void end_presses(const Node &around);
    void end_input(const Node &around);
    void run_ended();
    void activate(Node &node, Modifiers modifiers);
    // Returns false if handlers have moved the focus too often, see Node::focus().
    bool set_focus(Node *node, bool visible);
    Handle move_focus(Node *node, bool visible);
    void drop_focus();
    bool slider_key(Node &node, Key key);
    void set_slider(Node &node, float value, bool dragging);
    void refresh_timer();
    void refresh_tooltip();

    // edit.cpp
    bool edit_key(Node &node, const KeyInput &input);
    void edit_press(Node &node, int clicks, bool extend);
    void edit_changed(Node &node, bool by_user);
    text::Layout &edit_layout(Node &node);
    float edit_left(const Node &node, const text::Layout &layout) const;
    void show_caret(Node &node);
    float caret_width(const Node &node) const noexcept;
    void refresh_text_input();

    Context &context_;
    Host &host_;
    std::shared_ptr<const Defaults> defaults_; // null if there are none
    NodePtr root_;
    std::vector<Animation> animations_;
    std::vector<Handle> scrolling_; // areas that glide
    std::vector<Node *> leaving_;   // elements that fade out
    std::vector<Node *> special_;   // elements that may have to use State::fallback
    Effects *effects_ = nullptr;    // while painting
    std::optional<Time> move_time_; // for shaders with a frame rate of their own
    bool gpu_available_ = true;
    bool needs_gpu_ = false;
    Damage pending_, damage_;
    int width_ = 0, height_ = 0;
    float scale_ = 1;
    bool shown_ = false;
    bool updating_ = false;
    bool frame_requested_ = false;
    paint::Edges around_, placed_around_; // the second is from the last layout
    bool resized_ = true;
    bool autofocus_ = false;
    bool closing_ = false;
    bool content_known_ = false; // content_size_ is still right
    std::optional<Surface> surface_;
    paint::Point content_limit_, content_size_;

    Time now_{}; // of the last input or frame
    paint::Point pointer_;
    bool pointer_inside_ = false;
    bool hover_stale_ = false;
    int hover_changes_ = 0; // since the user last did something
    bool has_keyboard_ = false;
    bool focus_visible_ = false;
    // Handlers can move the focus again. This counts how often they did.
    std::uint8_t focus_moves_ = 0;
    bool uses_pointer_ = false; // the last thing the user did was not a key
    Cursor cursor_ = Cursor::default_;
    Handle hovered_; // the deepest one
    Handle focus_;
    Handle tooltip_;
    enum class Tooltip : std::uint8_t { waiting, shown, dismissed };
    Tooltip tooltip_state_ = Tooltip::waiting;
    bool tooltip_stale_ = false; // it has another text
    Time tooltip_time_{};
    std::array<Press, 6> presses_{}; // by Button
    // What ended because its element went away. Handlers can change anything, so
    // they have to wait until the change is complete.
    std::vector<std::pair<Handle, Event>> ended_;
    std::optional<int> finger_;
    Handle last_click_;
    Time last_click_time_{};
    paint::Point last_click_position_;
    int clicks_ = 0;
    std::optional<Time> timer_;
    bool text_input_active_ = false;
    bool text_input_stale_ = false;
    paint::Rect text_input_caret_;
};

} // namespace minnow::ui
