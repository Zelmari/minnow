#pragma once

#include "ui/edit_buffer.hpp"
#include "ui/node.hpp"
#include "ui/tree.hpp"

#include <yoga/Yoga.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// Shared by the files that implement Node and Tree. Not for other parts.
namespace minnow::ui {

// Bits of Node::flags_.
namespace flag {
inline constexpr std::uint32_t placed = 1U << 0;       // box_ is what is on screen
inline constexpr std::uint32_t style = 1U << 1;        // layout properties changed
inline constexpr std::uint32_t children = 1U << 2;     // the list of children changed
inline constexpr std::uint32_t text = 1U << 3;         // the text has to be shaped again
inline constexpr std::uint32_t inside = 1U << 4;       // one of these is set further down
inline constexpr std::uint32_t moved = 1U << 5;        // has to be placed again
inline constexpr std::uint32_t moved_inside = 1U << 6; // something further down has to be
inline constexpr std::uint32_t interactive = 1U << 7;  // reacts to the pointer
inline constexpr std::uint32_t leaving = 1U << 8;      // removed, but still fading out
inline constexpr std::uint32_t hiding = 1U << 9;       // visible = false, but still fading out
inline constexpr std::uint32_t entered = 1U << 10;     // has done its State::enter
inline constexpr std::uint32_t animated = 1U << 11;    // has running values
inline constexpr std::uint32_t stacked = 1U << 12;     // a box that uses its StackPart
inline constexpr std::uint32_t special = 1U << 13; // may need State::fallback, see Tree::special_
inline constexpr std::uint32_t failed = 1U
                                        << 14; // the GPU cannot draw it, or a window has no picture
inline constexpr std::uint32_t to_sync = style | children | text | inside;
} // namespace flag

// Where the current values of transitions are kept, above every State.
inline constexpr std::uint8_t running = state_count;
static_assert(running < static_cast<std::uint8_t>(State::tooltip));

struct Part {
    virtual ~Part() = default;
};

struct TextPart : Part {
    // The shaped text. Labels only have it while they are measured or drawn: the
    // text engine remembers the glyphs, and making the layout again takes less
    // than a microsecond. Long texts keep it.
    std::unique_ptr<text::Layout> layout;
    float limit = 0; // the width it was made for, 0 for any
    float width = 0, height = 0, baseline = 0;
    bool measured = false; // whether all of these are right
    bool shortened = false;
    bool one_line = false;
    // Letters may stick out of their line, such as an italic f. This is where
    // they are drawn, from the top left of the element.
    bool ink_stale = true;
    void drop_layout(std::string_view content) noexcept {
        if (one_line && content.size() <= 128) {
            layout.reset();
        }
    }
    int ink_width = 0, ink_height = 0; // the box it was found out for
    paint::Area ink;
};

// Flexbox cannot put children on top of each other and still take their size.
// So each child gets a root of its own, and the box measures all of them.
struct StackPart : Part {
    std::vector<YGNodeRef> holders;
    bool busy = false; // the holders are being changed by us
    ~StackPart() override {
        for (const YGNodeRef holder : holders) {
            YGNodeFree(holder);
        }
    }
};

struct PicturePart : Part {
    std::unique_ptr<Picture> picture;
    std::unique_ptr<Picture> next; // another one, or in another size, that is loading
    // A window without a picture, while the fallback is shown. It may get one later.
    std::unique_ptr<Picture> window;
    bool asked = false; // for the current source, in this size and color
    int width = 0, height = 0;
    paint::Color color;
    float refresh_every = 0;
};

struct ShaderPart : Part {
    Time start{};       // when it appeared
    Time drawn{};       // the last time
    bool moves = false; // it uses the time
};

// Positions are logical pixels, so they survive a change of the scale. Lists
// can be so long that a float would not tell neighbouring pixels apart.
struct ScrollPart : Part {
    double position = 0;
    double content = 0;  // the size of everything inside
    double viewport = 0; // how much of it can be seen
    double from = 0, to = 0;
    float duration = 0, delay = 0;
    Easing easing;
    float speed = 0; // logical pixels in a second, while fingers move
    Time last_move{};
    Time start{};
    bool gliding = false;
    bool started = false;

    double limit() const noexcept { return std::fmax(content - viewport, 0.0); }
};

// The rows that exist are the children of the list, starting with row `first`.
struct ListPart : ScrollPart {
    struct Row {
        double top, height; // logical pixels from the top of the content
    };
    std::vector<Row> rows;
    std::size_t first = 0;
    double average = 0; // the height of the rows that have been seen
    std::size_t seen = 0;
    // The height that the last layout was asked for, in real pixels.
    float natural = std::numeric_limits<float>::infinity();
    std::ptrdiff_t wanted = -1; // scroll here after the next layout
    int tries = 0;
    bool refill = false;

    // From one row to the next. Never 0, or there would be no end to them.
    double pitch(const Node &node) const noexcept;
    // The height of all rows, as far as it is known.
    double length(const Node &node) const noexcept;
};

struct EditPart : Part {
    EditBuffer buffer;
    std::string composition; // text of an input method that is not final yet
    std::size_t composition_cursor = 0;
    std::unique_ptr<text::Layout> layout; // of what is shown, or of the placeholder
    float offset = 0;                     // how far the text is scrolled, in real pixels
    bool stale = true;                    // the layout has to be made again
    bool placeholder = false;             // the layout shows the placeholder
};

// In a button, `justify` places the text as it would place an element.
text::Align text_alignment(const Node &node) noexcept;

// Moves numbers into the range of the property. Returns false for values that
// make no sense, such as NaN.
bool tidy(const PropInfo &row, Value &value);

template <typename Function> void Node::each_value(Function function) const {
    if (tree_ != nullptr && tree_->defaults_ != nullptr) {
        if (const auto own = group()) {
            if (parent_ != nullptr) {
                std::ranges::for_each(tree_->defaults_->values(Defaults::Group::all()), function);
            }
            std::ranges::for_each(tree_->defaults_->values(*own), function);
        }
    }
    std::ranges::for_each(values_, function);
}

// The transition that a value says for a property, or nothing if there is none.
std::optional<Transition> transition_of(const Value &value, Prop prop, const Parts &parts);

inline bool is_scroller(Type type) noexcept {
    return type == Type::scroll || type == Type::list;
}
inline bool holds_children(Type type) noexcept {
    return type <= Type::scroll;
}

// Whether this is what a window shows right now, and not a file.
inline bool is_live(std::string_view source) noexcept {
    return source.starts_with(live_prefix);
}

// Whether this is what a window looked like at one moment.
inline bool is_still(std::string_view source) noexcept {
    return source.starts_with(still_prefix);
}

// Whether a node is the other one, or somewhere inside of it.
inline bool is_part_of(const Node *node, const Node &outer) noexcept {
    while (node != nullptr && node != &outer) {
        node = node->parent();
    }
    return node != nullptr;
}

// Real pixels. Halves go down and right, and noise from adding up is ignored,
// so elements that touch stay together at any scale.
inline double round_pixel(double value) noexcept {
    return std::floor((std::floor(value * 64 + 0.5) + 32) / 64);
}
inline int to_pixel(double value) noexcept {
    // Far outside of any window it does not matter where.
    return static_cast<int>(std::fmax(std::fmin(round_pixel(value), 1e8), -1e8));
}

inline paint::Rect to_rect(const paint::Area &area) noexcept {
    return {static_cast<float>(area.x), static_cast<float>(area.y), static_cast<float>(area.width),
            static_cast<float>(area.height)};
}

inline bool contains(const paint::Area &area, int x, int y) noexcept {
    return x >= area.x && y >= area.y && x < area.x + area.width && y < area.y + area.height;
}

} // namespace minnow::ui
