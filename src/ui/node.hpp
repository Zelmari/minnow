#pragma once

#include "paint/canvas.hpp"
#include "ui/defaults.hpp"
#include "ui/props.hpp"
#include "ui/value.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct YGNode;

namespace minnow::ui {

class Context;
class Node;
class Tree;
struct Part;

// Refers to an element without keeping it alive. Context::find() returns null
// once the element is gone, also if its memory has been reused.
struct Handle {
    std::uint32_t slot = 0;
    std::uint32_t generation = 0; // 0 is never an element
    explicit operator bool() const noexcept { return generation != 0; }
    bool operator==(const Handle &) const = default;
};

using NodePtr = std::unique_ptr<Node>;

// How deep elements can be nested, with the root. This only stops mistakes.
inline constexpr std::size_t max_depth = 256;

// One element. It is owned by its parent, or by whoever holds its NodePtr.
//
// Changing an element only notes what has to be done. Nothing is measured,
// arranged or drawn before Tree::update(), and nothing at all in a hidden tree.
class Node {
  public:
    Node(Context &context, Type type);
    ~Node();
    Node(const Node &) = delete;
    Node &operator=(const Node &) = delete;

    Type type() const noexcept { return type_; }
    Handle handle() const noexcept;
    Context &context() const noexcept { return context_; }
    Node *parent() const noexcept { return parent_; }
    // The tree it is part of, or null.
    Tree *tree() const noexcept { return tree_; }

    // Sets a property, for a state such as State::hover if you name one.
    // Returns false and changes nothing if this type of element does not accept
    // the property or this kind of value, or if it has no states. Rows cannot
    // be hidden, as they belong to their list. Numbers that are too large or too
    // small are moved to the nearest allowed one. Runs the property's
    // transition if the element is on screen.
    bool set(Prop prop, Value value, State state = State::normal);
    // Back to the default, see defaults.hpp.
    void unset(Prop prop, State state = State::normal);
    // What counts right now: with states, inheritance and running transitions.
    const Value &get(Prop prop) const noexcept;
    // Like get(), but where running transitions are going.
    const Value &target(Prop prop) const noexcept;

    // Children. Elements that are fading out after remove() do not count.
    std::size_t child_count() const noexcept;
    Node *child(std::size_t index) const noexcept;
    // Positions past the end mean the end. Returns null and destroys the child
    // if this type has no children or the nesting would be deeper than max_depth.
    Node *insert(NodePtr child, std::size_t index);
    Node *append(NodePtr child) { return insert(std::move(child), child_count()); }
    // Moves this element to another position among its siblings.
    void move_to(std::size_t index);
    // Destroys this element and everything in it. If it has values for
    // State::leave, it fades out first, but handles no longer find it. Does
    // nothing for the root of a tree, for elements without a parent, and for rows,
    // which belong to their list.
    void remove();
    void remove_children();

    // Where it is, in logical pixels from the top left of the tree. Empty
    // before the first Tree::update() and while it is not visible.
    paint::Rect box() const noexcept;
    // Itself and everything around it are visible = true and part of a tree
    // that is shown.
    bool shown() const noexcept;
    // Itself and everything around it are enabled = true.
    bool enabled() const noexcept { return !has_state(State::disabled); }
    bool has_state(State state) const noexcept {
        return (states_ >> static_cast<unsigned>(state) & 1U) != 0;
    }

    // Gives the box of its tooltip the looks that this element wants for it. Call
    // Tree::use() for the tooltip afterwards.
    void style_tooltip(Node &box) const;
    // Whether anybody said what this property is: the element or a default of the
    // config. Then Minnow must not choose anything itself.
    bool is_set(Prop prop) const noexcept { return configured(prop, states_) != nullptr; }

    // Shows where the focus is, unless the user used the pointer last.
    // Handlers of on_focus and on_blur can take the focus from each other without
    // an end. After a few times the focus stays, and this returns false.
    bool focus();
    // Scrolls the areas around it until it can be seen.
    void scroll_into_view();

    // Scroll areas and lists: where they are, in logical pixels.
    double scroll_position() const noexcept;
    void scroll_to(double position);
    // Lists: makes a row visible. Takes positions from 0 to count - 1.
    void scroll_to_row(std::size_t row);
    // Lists: fills all rows again, because what they show has changed.
    void refresh_rows();

    // Text entries. While password is true, text() is empty and only secret()
    // has the bytes, in memory that is never swapped out and is wiped after use.
    // It is valid until the next change.
    std::string_view text() const noexcept;
    std::span<const char> secret() const noexcept;
    void select_all();
    // Deletes the text and the history of changes.
    void clear();

  private:
    friend class Tree;
    friend class Context;
    friend struct Yoga;
    using Flags = std::uint32_t;

    // Its own value.
    const Value *effective(Prop prop, unsigned states) const noexcept;
    bool inherits(Prop prop) const noexcept;
    bool has_fixed_look(Prop prop) const noexcept;
    // Its own value, or the default of the config for one of these states.
    const Value *given(Prop prop, unsigned states) const noexcept;
    // Decides between two properties for the same thing: how near to the element
    // the value is that counts for this one.
    int nearness(Prop prop) const noexcept;
    // What the config says for this element or for its kind, or null.
    const Value *special(Prop prop, unsigned states) const noexcept;
    // What the config says in any way, or null.
    const Value *configured(Prop prop, unsigned states) const noexcept;
    const Value &resolved(Prop prop, unsigned states) const noexcept;
    // Calls it with every default of the config and then every value of its own.
    // If two are for the same property and state, the later one counts.
    template <typename Function> void each_value(Function function) const;
    bool has_values_for(State state) const noexcept;
    std::optional<Defaults::Group> group() const noexcept;
    void store(Prop prop, std::uint8_t state, Value value);
    bool discard(Prop prop, std::uint8_t state) noexcept;
    void set_state(State state, bool on);
    // The ring that shows the focus: its width, and how far it is from the edge.
    struct Ring {
        float width = 0, offset = 0;
        bool operator==(const Ring &) const = default;
    };
    Ring ring() const noexcept;
    void refresh_ring(const Ring &before);
    void refresh_tooltip(State state);
    void changed(Prop prop, const Value &before);
    void follow(Prop prop);
    void leave_layout() noexcept;
    void refresh_input() noexcept;
    void refresh_enabled();
    void refresh_gpu();
    bool has(Flags flags) const noexcept { return (flags_ & flags) != 0; }
    bool gone() const noexcept;
    void enter_tree(Tree *tree);
    std::size_t raw_index(std::size_t index) const noexcept;
    std::size_t height() const noexcept;
    void erase(const Node &child);
    template <typename T> T &part() const noexcept { return static_cast<T &>(*part_); }

    Context &context_;
    Tree *tree_ = nullptr;
    Node *parent_ = nullptr;
    YGNode *yoga_ = nullptr; // only while it takes part in the layout
    std::vector<NodePtr> children_;
    std::vector<Value> values_;
    std::unique_ptr<Part> part_; // what only this type of element needs
    paint::Area box_;            // real pixels from the top left of the tree
    std::uint32_t slot_ = 0;
    Flags flags_ = 0;
    Type type_;
    std::uint16_t states_ = 1; // one bit for each State
};

} // namespace minnow::ui
