#pragma once

#include "paint/canvas.hpp"
#include "text/text.hpp"
#include "ui/damage.hpp"
#include "ui/node.hpp"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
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
namespace minnow::ui {

using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;

enum class Button : std::uint8_t { left, right, middle, back, forward, other };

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

    Prop handler{};        // such as Prop::on_click
    paint::Point position; // logical pixels from the top left of the element
    Button button = Button::left;
    Modifiers modifiers;
    int clicks = 1; // on_click: 2 for the second click of a double click
    // on_drag: how far from where it started. on_scroll: how far to scroll.
    paint::Point delta;
    paint::Point notches;       // on_scroll, see ScrollInput
    Phase phase = Phase::start; // on_drag
    // on_key, on_key_release. Letters typed into a password entry never come here.
    Key key = Key::none;
    std::string_view text; // on_key: what it types. on_change, on_submit of an entry: its text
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

// Implemented by whoever shows the tree. Every function may change the tree,
// unless it says otherwise.
class Host {
  public:
    virtual ~Host() = default;

    // Something changed or moves: call Tree::update() when the next frame may be
    // drawn. Comes once until then. Must not call update() itself.
    virtual void request_frame() = 0;
    // Call Tree::wake() at this time. Replaces the last request, and without a
    // time there is nothing to wait for. Must not call wake() itself.
    virtual void wake_at(std::optional<Time> time) = 0;
    // Runs a handler. For on_key and on_scroll, true means that it is dealt
    // with. Otherwise the elements around it are asked, and then it does what
    // it does by default.
    virtual bool handle(Node &node, std::uint32_t callback, const Event &event) = 0;

    // A list needs a row: put content into this empty column. The row is
    // destroyed when it is far out of sight. May not change anything else.
    virtual void fill_row(Node & /*list*/, std::uint32_t /*callback*/, std::size_t /*index*/,
                          Node & /*row*/) {}
    virtual void cursor_changed(Cursor /*cursor*/) {}
    // Show this text next to the element, or hide the tooltip if it is null.
    virtual void tooltip_changed(Node * /*node*/, std::string_view /*text*/) {}
    // Put this on the clipboard, or into the primary selection.
    virtual void copy(std::string_view /*text*/, bool /*primary*/) {}
    // Wants the clipboard. Answer with Tree::paste(), now or later.
    virtual void request_paste(bool /*primary*/) {}
    virtual void text_input_changed(const TextInput & /*input*/) {}
    // After Tree::close(): everything has faded out.
    virtual void closed() {}
};

// Icons and pictures by name. The image part implements this.
class Pictures {
  public:
    struct Request {
        std::string_view name; // of an icon, or the path of a picture
        bool icon = false;
        // Real pixels. 0 for a picture means its own size.
        int width = 0, height = 0;
        float scale = 1;
    };
    struct Picture {
        paint::Image image;
        // A picture in one color, which is drawn in the color of the text.
        bool single_color = false;
    };
    virtual ~Pictures() = default;
    // Null if it is not there yet or cannot be loaded. If it arrives later,
    // the element is told with Context::picture_ready(). Whatever is returned
    // stays valid while someone holds it.
    virtual std::shared_ptr<const Picture> find(const Request &request, Handle element) = 0;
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

    void picture_ready(Handle element);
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
    void *yoga_config_ = nullptr;
    std::uint32_t free_ = 0;
    std::size_t count_ = 0;
    bool reduced_motion_ = false;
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
    Node *focused() const noexcept;

    // --- Size and frames ---

    // The size of the window in real pixels, and how many there are for each
    // logical pixel, such as 1.25.
    void resize(int width, int height, float scale);
    float scale() const noexcept { return scale_; }
    // How large the content would like to be, in logical pixels, for windows
    // that take their size from it. 0 means no limit.
    paint::Point content_size(float max_width, float max_height);

    // Moves animations on and arranges what changed. Returns what has to be
    // drawn again since the last call. Asks for another frame if something is
    // still moving.
    const Damage &update(Time now);
    // Draws what is inside of these areas. They are cleared first. They can be
    // the damage of this frame, or more if the buffer is older.
    void paint(paint::Canvas &canvas, std::span<const paint::Area> areas);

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

    // --- Pointer and touch, in logical pixels from the top left ---

    void pointer_move(paint::Point position, Time now);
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

    Context &context_;
    Host &host_;
    NodePtr root_;
    float scale_ = 1;
    bool shown_ = false;
};

} // namespace minnow::ui
