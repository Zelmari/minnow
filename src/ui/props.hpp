#pragma once

#include "base/short_text.hpp"
#include "ui/value.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>

// The property table from props.def as C++ enums and functions.
namespace minnow::ui {

#define CHOICES(name, ...) enum class name : std::uint8_t { __VA_ARGS__ };
#include "ui/props.def"

enum class Type : std::uint8_t {
#define ELEMENT(name) name,
#include "ui/props.def"
};

// What the root of a tree can be the content of.
enum class Surface : std::uint8_t {
#define WINDOW(name) name,
#include "ui/props.def"
};

enum class Prop : std::uint8_t {
#define PROPERTY(name, ...) name,
#include "ui/props.def"
};

inline constexpr std::size_t type_count = 0
#define ELEMENT(name) +1
#include "ui/props.def"
    ;
inline constexpr std::size_t surface_count = 0
#define WINDOW(name) +1
#include "ui/props.def"
    ;
inline constexpr std::size_t prop_count = 0
#define PROPERTY(...) +1
#include "ui/props.def"
    ;

// Which list of words a property accepts.
enum class Choices : std::uint8_t {
    none,
#define CHOICES(name, ...) name,
#include "ui/props.def"
};

enum class Effect : std::uint8_t { none, input, paint, color, place, text, layout };

struct PropInfo {
    std::uint32_t kinds = 0; // one bit for each Value::Kind, is_style and is_object
    std::uint32_t types = 0; // one bit for each Type
    float low = 0, high = 0; // both 0: does not take numbers
    Effect effect = Effect::none;
    Choices choices = Choices::none;
    ShortText<20> name;

    // A table of other properties, such as hover. It is not a Value.
    static constexpr std::uint32_t is_style = 1U << 31;
    // An object of a module, which only the script part knows. It is not a Value.
    static constexpr std::uint32_t is_object = 1U << 30;

    constexpr bool accepts(Value::Kind kind) const noexcept {
        return (kinds >> static_cast<unsigned>(kind) & 1U) != 0;
    }
    constexpr bool accepts(Type type) const noexcept {
        return (types >> static_cast<unsigned>(type) & 1U) != 0;
    }
};

const PropInfo &info(Prop prop) noexcept;
// Null if there is no property with this name.
const Prop *find_prop(std::string_view name) noexcept;

std::string_view name(Type type) noexcept;
const Type *find_type(std::string_view name) noexcept;

std::string_view name(Surface surface) noexcept;
const Surface *find_surface(std::string_view name) noexcept;

// The words of a list, in the order of its enum. Empty after the last one.
std::string_view choice_name(Choices choices, std::uint32_t index) noexcept;
// The position of a word, or -1.
int find_choice(Choices choices, std::string_view name) noexcept;

// Whether elements inside use the value too, unless they have their own.
bool inherited(Prop prop) noexcept;
// Whether it can have another value in this state, such as hover. Handlers
// cannot, nor what decides about the state itself.
bool allowed_in(Prop prop, State state) noexcept;
// Whether it can have a default for all elements of a kind. The others say what
// one element shows or does, such as its text.
bool is_common(Prop prop) noexcept;
// Whether it says how a text is broken into lines and cut off.
bool breaks_lines(Prop prop) noexcept;
// Whether the box around a tooltip can have it.
bool for_tooltip(Prop prop) noexcept;
// Whether a transition can go through values in between.
bool animatable(Prop prop) noexcept;

} // namespace minnow::ui
