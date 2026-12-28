#pragma once

#include "paint/canvas.hpp"

#include <array>
#include <concepts>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

namespace minnow::ui {

enum class Prop : std::uint8_t;

// The state in which a value counts. If several do, the last one here wins.
enum class State : std::uint8_t {
    normal,
    fallback, // it needs the GPU, but has to do without
    hover,    // the pointer is over it or something inside it
    focused,
    pressed,
    disabled,
    enter, // where it starts when it appears
    leave, // where it goes before it disappears
    // Never counts for the element itself, but for the box of its tooltip. The number
    // before it is `running` in parts.hpp.
    tooltip = 9,
};
inline constexpr std::size_t state_count = 8; // that an element can be in

// A CSS cubic-bezier() curve.
struct Easing {
    float x1 = 0.25f, y1 = 0.1f, x2 = 0.25f, y2 = 1;
    bool operator==(const Easing &) const = default;
    // The progress from 0 to 1 at a time from 0 to 1. Curves may overshoot.
    float at(float time) const noexcept;
};

namespace easing {
inline constexpr Easing linear{0, 0, 1, 1};
inline constexpr Easing ease{0.25f, 0.1f, 0.25f, 1};
inline constexpr Easing ease_in{0.42f, 0, 1, 1};
inline constexpr Easing ease_out{0, 0, 0.58f, 1};
inline constexpr Easing ease_in_out{0.42f, 0, 0.58f, 1};
// The curve called "linear", "ease", "ease_in" and so on, or null.
const Easing *find(std::string_view name) noexcept;
} // namespace easing

// How a property gets from its old value to a new one.
struct Transition {
    float duration = 0; // seconds
    float delay = 0;
    Easing easing;
    Prop prop{};
    bool all = true; // counts for all properties that have no transition of their own
};

// How far a shadow can be moved, blurred or spread, in logical pixels.
inline constexpr float farthest_shadow = 1000;

// A piece of a text that differs from the text around it. What is not set is as there.
struct StyledPart {
    std::uint32_t begin = 0, end = 0; // bytes of the whole text
    std::uint32_t on_click = 0;       // as in Value::callback(), or 0
    std::optional<paint::Color> color, background;
    std::optional<float> size, letter_spacing, weight;
    std::optional<bool> italic, underline, strikethrough;
    std::optional<std::uint8_t> cursor; // a Cursor
    std::string_view font, link;        // empty if there is none
    bool operator==(const StyledPart &) const = default;
};

// A number or a color for a shader. Without gaps, so that values can be compared
// byte by byte.
struct ShaderInput {
    std::array<char, 32> name{}; // ends with a 0
    float number = 0;
    paint::Color color{0, 0, 0, 0};
    std::uint32_t is_color = 0;
    std::string_view called() const noexcept { return name.data(); }
};

// A value for a property. Small, and cheap to copy: long ones are shared.
class Value {
  public:
    enum class Kind : std::uint8_t {
        none, // not set
        number,
        percent, // 0 to 100, of the size of the parent
        automatic,
        boolean,
        color,
        choice,   // a word from CHOICES in props.def
        callback, // a number that means something to whoever set it, never 0
        // The ones below share a block of memory between copies.
        text,
        edges,
        corners,
        gradient,
        shadows,
        transitions,
        numbers,
        parts, // a text with pieces that have a style of their own
        inputs,
    };

    constexpr Value() noexcept = default;
    constexpr Value(const Value &other) noexcept
        : kind_(other.kind_), prop_(other.prop_), state_(other.state_), data_(other.data_) {
        if (shared()) {
            retain();
        }
    }
    constexpr Value(Value &&other) noexcept
        : kind_(other.kind_), prop_(other.prop_), state_(other.state_), data_(other.data_) {
        other.kind_ = Kind::none;
        other.data_ = {};
    }
    Value &operator=(const Value &other) noexcept {
        Value copy(other);
        swap(copy);
        return *this;
    }
    Value &operator=(Value &&other) noexcept {
        Value moved(static_cast<Value &&>(other));
        swap(moved);
        return *this;
    }
    constexpr ~Value() {
        if (shared()) {
            release();
        }
    }

    static constexpr Value number(float number) noexcept {
        return Value(Kind::number, {.number = number});
    }
    static constexpr Value percent(float number) noexcept {
        return Value(Kind::percent, {.number = number});
    }
    static constexpr Value automatic() noexcept { return Value(Kind::automatic, {}); }
    static constexpr Value boolean(bool on) noexcept {
        return Value(Kind::boolean, {.index = on ? 1U : 0U});
    }
    static constexpr Value color(paint::Color color) noexcept {
        return Value(Kind::color, {.color = color});
    }
    // One of the enums from props.def, or its position in the list of words.
    template <typename T>
        requires std::is_enum_v<T> || std::unsigned_integral<T>
    static constexpr Value choice(T choice) noexcept {
        return Value(Kind::choice, {.index = static_cast<std::uint32_t>(choice)});
    }
    static constexpr Value callback(std::uint32_t id) noexcept {
        return id != 0 ? Value(Kind::callback, {.index = id}) : Value();
    }
    static Value text(std::string_view text);
    // Top, right, bottom, left.
    static Value edges(const paint::Edges &edges);
    static Value corners(const paint::Corners &corners);
    // The angle is only used by linear and conic gradients.
    static Value gradient(paint::Fill::Kind kind, float angle, std::span<const paint::Stop> stops);
    // The first one is drawn on top, as in CSS. No number in it may be beyond
    // farthest_shadow.
    static Value shadows(std::span<const paint::Shadow> shadows);
    static Value transitions(std::span<const Transition> transitions);
    static Value numbers(std::span<const float> numbers);
    // The parts must be in the order of the text and not overlap. Numbers move into
    // the range of their property. Without parts, it is a plain text.
    static Value parts(std::string_view text, std::span<const StyledPart> parts);
    static Value inputs(std::span<const ShaderInput> inputs);

    constexpr Kind kind() const noexcept { return kind_; }
    constexpr explicit operator bool() const noexcept { return kind_ != Kind::none; }
    bool operator==(const Value &other) const noexcept;

    // Each of these returns something empty if the value is of another kind.
    constexpr float number() const noexcept {
        return kind_ == Kind::number || kind_ == Kind::percent ? data_.number : 0;
    }
    constexpr bool boolean() const noexcept { return kind_ == Kind::boolean && data_.index != 0; }
    constexpr paint::Color color() const noexcept {
        return kind_ == Kind::color ? data_.color : paint::Color{0, 0, 0, 0};
    }
    constexpr std::uint32_t index() const noexcept {
        return kind_ == Kind::choice || kind_ == Kind::callback ? data_.index : 0;
    }
    template <typename T> constexpr T choice() const noexcept { return static_cast<T>(index()); }
    // All of it, also if it has parts.
    std::string_view text() const noexcept;
    // Also turn a single number into four equal ones.
    paint::Edges edges() const noexcept;
    paint::Corners corners() const noexcept;
    std::span<const paint::Shadow> shadows() const noexcept;
    std::span<const Transition> transitions() const noexcept;
    std::span<const float> numbers() const noexcept;
    std::span<const StyledPart> parts() const noexcept;
    std::span<const ShaderInput> inputs() const noexcept;
    // A color or a gradient, ready to draw. Valid as long as this value.
    paint::Fill fill() const noexcept;

  private:
    friend class Defaults;
    friend class Node;
    friend class Tree;
    struct Block;
    union Data {
        const Block *block = nullptr;
        float number;
        paint::Color color;
        std::uint32_t index;
    };

    constexpr Value(Kind kind, Data data) noexcept : kind_(kind), data_(data) {}
    static Value make(Kind kind, const void *head, std::size_t head_size, const void *items,
                      std::size_t items_size);
    constexpr bool shared() const noexcept { return kind_ >= Kind::text; }
    void retain() const noexcept;
    void release() const noexcept;
    void swap(Value &other) noexcept;
    template <typename T> std::span<const T> items(Kind kind) const noexcept;

    Kind kind_ = Kind::none;
    // What a node uses this value for. Kept here because the bytes are free.
    Prop prop_{};
    std::uint8_t state_ = 0;
    Data data_{};
};

static_assert(sizeof(Value) == 16);

} // namespace minnow::ui
