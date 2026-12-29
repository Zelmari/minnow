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
constexpr auto parts = bit(Value::Kind::parts);
constexpr auto part_style = parts; // no text, and one part that says how others look
constexpr auto inputs = bit(Value::Kind::inputs);
constexpr auto style = PropInfo::is_style;
constexpr auto object = PropInfo::is_object;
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

consteval ShortText<20> table_name(std::string_view name) {
    return ShortText<20>(without_underscore(name));
}

constexpr PropInfo table[] = {
#define PROPERTY(name, kind, effect, types, low, high, choices)                                    \
    {[] {                                                                                          \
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
     Choices::choices,                                                                             \
     table_name(#name)},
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

constexpr ShortText<20> type_names[] = {
#define ELEMENT(name) table_name(#name),
#include "ui/props.def"
};

constexpr Surface surfaces[] = {
#define WINDOW(name) Surface::name,
#include "ui/props.def"
};

constexpr ShortText<20> surface_names[] = {
#define WINDOW(name) #name,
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

std::string_view name(Surface surface) noexcept {
    return surface_names[number_of(surface)];
}

const Surface *find_surface(std::string_view name) noexcept {
    for (const Surface &surface : surfaces) {
        if (surface_names[number_of(surface)] == name) {
            return &surface;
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

bool inherited(Prop prop) noexcept {
    return (prop >= Prop::color && prop <= Prop::text_align) || prop == Prop::cursor;
}

bool allowed_in(Prop prop, State state) noexcept {
    if (state == State::normal) {
        return true;
    }
    if (prop == Prop::visible) {
        // Hiding ends the others, which would show it again at once.
        return state == State::disabled || state == State::fallback;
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

bool is_common(Prop prop) noexcept {
    switch (prop) {
    case Prop::visible:
    case Prop::text:
    case Prop::name:
    case Prop::source:
    case Prop::value:
    case Prop::points:
    case Prop::checked:
    case Prop::placeholder:
    case Prop::password:
    case Prop::count:
    case Prop::enabled:
    case Prop::autofocus:
    case Prop::tooltip:
    case Prop::id:
    case Prop::label:
    case Prop::code:
    case Prop::inputs:
    case Prop::place:
        return false;
    default:
        return !info(prop).accepts(Value::Kind::callback) &&
               (info(prop).kinds & (PropInfo::is_style | PropInfo::is_object)) == 0;
    }
}

bool breaks_lines(Prop prop) noexcept {
    return prop == Prop::wrap || prop == Prop::max_lines || prop == Prop::shorten ||
           prop == Prop::shorten_text;
}

bool for_tooltip(Prop prop) noexcept {
    return breaks_lines(prop) || (is_common(prop) && allowed_in(prop, State::tooltip) &&
                                  info(prop).accepts(Type::column));
}

bool animatable(Prop prop) noexcept {
    if (prop == Prop::checked) {
        return true;
    }
    const PropInfo &row = info(prop);
    constexpr std::uint32_t smooth = kinds::number | kinds::percent | kinds::color | kinds::edges |
                                     kinds::corners | kinds::gradient | kinds::shadows |
                                     kinds::inputs;
    return (row.kinds & smooth) != 0 && row.effect != Effect::none && row.effect != Effect::input &&
           prop != Prop::count && prop != Prop::row_height && prop != Prop::max_lines &&
           prop != Prop::frame_rate && prop != Prop::period;
}

} // namespace minnow::ui
