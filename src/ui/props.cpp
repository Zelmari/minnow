#include "ui/props.hpp"

#include <array>

namespace minnow::ui {
namespace {

// The names used by the columns of props.def.
namespace kinds {
constexpr std::uint32_t bit(Value::Kind kind) {
    return 1U << static_cast<unsigned>(kind);
}
constexpr auto number = bit(Value::Kind::number);
constexpr auto percent = bit(Value::Kind::percent);
constexpr auto automatic = bit(Value::Kind::automatic);
constexpr auto boolean = bit(Value::Kind::boolean);
constexpr auto color = bit(Value::Kind::color);
constexpr auto choice = bit(Value::Kind::choice);
constexpr auto callback = bit(Value::Kind::callback);
constexpr auto text = bit(Value::Kind::text);
constexpr auto edges = bit(Value::Kind::edges);
constexpr auto corners = bit(Value::Kind::corners);
constexpr auto gradient = bit(Value::Kind::gradient);
constexpr auto shadows = bit(Value::Kind::shadows);
constexpr auto transitions = bit(Value::Kind::transitions);
constexpr auto numbers = bit(Value::Kind::numbers);
constexpr auto style = PropInfo::is_style;
} // namespace kinds

namespace elements {
template <typename... T> constexpr std::uint32_t of(T... types) {
    return ((1U << static_cast<unsigned>(types)) | ...);
}
constexpr std::uint32_t all = (1U << type_count) - 1;
constexpr std::uint32_t scrollers = of(Type::scroll, Type::list);
constexpr std::uint32_t containers =
    of(Type::row, Type::column, Type::box, Type::button) | scrollers;
constexpr std::uint32_t labels = of(Type::text, Type::button);
constexpr std::uint32_t bars = of(Type::progress, Type::slider);
constexpr std::uint32_t meters = bars | of(Type::ring);
} // namespace elements

constexpr std::string_view without_underscore(std::string_view name) {
    return name.ends_with('_') ? name.substr(0, name.size() - 1) : name;
}

constexpr PropInfo table[] = {
#define PROPERTY(name, kind, initial, effect, types, low, high, choices)                           \
    {without_underscore(#name),                                                                    \
     [] {                                                                                          \
         using namespace kinds;                                                                    \
         return kind;                                                                              \
     }(),                                                                                          \
     [] {                                                                                          \
         using namespace elements;                                                                 \
         return types;                                                                             \
     }(),                                                                                          \
     low,                                                                                          \
     high,                                                                                         \
     Effect::effect,                                                                               \
     Choices::choices},
#include "ui/props.def"
};

constinit const Value initial_values[] = {
#define PROPERTY(name, kinds, initial, ...) initial,
#include "ui/props.def"
};

constexpr Prop props[] = {
#define PROPERTY(name, ...) Prop::name,
#include "ui/props.def"
};

constexpr Type types[] = {
#define ELEMENT(name) Type::name,
#include "ui/props.def"
};

constexpr std::string_view type_names[] = {
#define ELEMENT(name) without_underscore(#name),
#include "ui/props.def"
};

constexpr std::string_view choice_lists[] = {
    "",
#define CHOICES(name, ...) #__VA_ARGS__,
#include "ui/props.def"
};

// Takes the first word off a list such as "a, b_, c".
constexpr std::string_view next_word(std::string_view &list) {
    const std::size_t comma = list.find(',');
    const std::string_view word = list.substr(0, comma);
    list = comma == std::string_view::npos ? ""
                                           : list.substr(list.find_first_not_of(" \n", comma + 1));
    return without_underscore(word);
}

template <typename T> constexpr unsigned number_of(T value) {
    return static_cast<unsigned>(value);
}

} // namespace

const PropInfo &info(Prop prop) noexcept {
    return table[number_of(prop)];
}

const Prop *find_prop(std::string_view name) noexcept {
    for (const Prop &prop : props) {
        if (info(prop).name == name) {
            return &prop;
        }
    }
    return nullptr;
}

std::string_view name(Type type) noexcept {
    return type_names[number_of(type)];
}

const Type *find_type(std::string_view name) noexcept {
    for (const Type &type : types) {
        if (type_names[number_of(type)] == name) {
            return &type;
        }
    }
    return nullptr;
}

std::string_view choice_name(Choices choices, std::uint32_t index) noexcept {
    std::string_view list = choice_lists[number_of(choices)];
    std::string_view word = next_word(list);
    for (; index != 0 && !word.empty(); --index) {
        word = next_word(list);
    }
    return word;
}

int find_choice(Choices choices, std::string_view name) noexcept {
    std::string_view list = choice_lists[number_of(choices)];
    for (int i = 0; !list.empty(); ++i) {
        if (next_word(list) == name) {
            return i;
        }
    }
    return -1;
}

const Value &initial_value(Type type, Prop prop) noexcept {
    static constinit const Value zero = Value::number(0);
    static constinit const Value one = Value::number(1);
    static constinit const Value no = Value::boolean(false);
    static constinit const Value yes = Value::boolean(true);
    static constinit const Value centered = Value::choice(Align::center);
    static constinit const Value stretched = Value::choice(Align::stretch);
    static constinit const Value middle = Value::choice(Justify::center);
    static constinit const Value begin = Value::choice(Justify::start);
    static constinit const Value text_size = Value::number(13);
    static constinit const Value icon_size = Value::number(16);
    static constinit const Value hairline = Value::number(1);
    static constinit const Value bar = Value::number(4);
    static constinit const Value knob = Value::number(14);
    static constinit const Value blue = Value::color({72, 132, 240, 255});

    switch (prop) {
    case Prop::fill_color:
        // The knob is white, as text usually is.
        return type == Type::switch_ ? blue : initial_values[number_of(prop)];
    case Prop::grow:
        return type == Type::spacer ? one : zero;
    case Prop::shrink:
        switch (type) {
        case Type::icon:
        case Type::image:
        case Type::separator:
        case Type::ring:
        case Type::switch_:
            return zero;
        default:
            return one;
        }
    case Prop::align:
        return type == Type::button || type == Type::row ? centered : stretched;
    case Prop::justify:
        return type == Type::button ? middle : begin;
    case Prop::size:
        return type == Type::icon ? icon_size : text_size;
    case Prop::thickness:
        return type == Type::separator || type == Type::graph ? hairline : bar;
    case Prop::knob_size:
        return knob;
    case Prop::focusable:
        return type == Type::button || type == Type::slider || type == Type::switch_ ||
                       type == Type::entry
                   ? yes
                   : no;
    case Prop::role: {
        static constinit const Value roles[] = {
            Value::choice(Role::none),    Value::choice(Role::button),
            Value::choice(Role::list),    Value::choice(Role::text),
            Value::choice(Role::image),   Value::choice(Role::separator),
            Value::choice(Role::slider),  Value::choice(Role::progress),
            Value::choice(Role::switch_), Value::choice(Role::text_entry),
        };
        switch (type) {
        case Type::button:
            return roles[1];
        case Type::list:
            return roles[2];
        case Type::text:
            return roles[3];
        case Type::icon:
        case Type::image:
        case Type::graph:
            return roles[4];
        case Type::separator:
            return roles[5];
        case Type::slider:
            return roles[6];
        case Type::progress:
        case Type::ring:
            return roles[7];
        case Type::switch_:
            return roles[8];
        case Type::entry:
            return roles[9];
        default:
            return roles[0];
        }
    }
    default:
        return initial_values[number_of(prop)];
    }
}

bool inherited(Prop prop) noexcept {
    return (prop >= Prop::color && prop <= Prop::text_align) || prop == Prop::cursor;
}

bool allowed_in(Prop prop, State state) noexcept {
    if (state == State::normal) {
        return true;
    }
    if (prop == Prop::visible) {
        // Hiding ends the others, which would show it again at once.
        return state == State::disabled;
    }
    switch (info(prop).effect) {
    case Effect::none:
        return prop == Prop::transition;
    case Effect::input:
        return prop == Prop::cursor || prop == Prop::tooltip;
    default:
        return prop != Prop::password && prop != Prop::count;
    }
}

bool animatable(Prop prop) noexcept {
    if (prop == Prop::checked) {
        return true;
    }
    const PropInfo &row = info(prop);
    constexpr std::uint32_t smooth = kinds::number | kinds::percent | kinds::color | kinds::edges |
                                     kinds::corners | kinds::gradient | kinds::shadows;
    return (row.kinds & smooth) != 0 && row.effect != Effect::none && row.effect != Effect::input &&
           prop != Prop::count && prop != Prop::row_height && prop != Prop::max_lines;
}

} // namespace minnow::ui
