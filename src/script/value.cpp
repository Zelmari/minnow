#include "script/value.hpp"

#include "script/binding.hpp"
#include "script/element.hpp"
#include "script/state.hpp"
#include "script/suggest.hpp"
#include "script/text_parts.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <vector>

namespace minnow::script {
namespace {

using Kind = ui::Value::Kind;
using Read = std::expected<ui::Value, ValueError>;

constexpr std::size_t max_items = 10000;

std::unexpected<ValueError> wrong(std::string message, std::string word = {},
                                  std::string suggestion = {}) {
    return std::unexpected(ValueError{std::move(message), std::move(word), std::move(suggestion)});
}

// What a shadow, a gradient or a transition is like if it does not say.
const ui::Parts &parts(lua_State *state) {
    const auto *elements = Engine::from(state).elements();
    return elements && elements->defaults() ? elements->defaults()->parts : ui::first_parts;
}

// Colors people write by name, and what they mean.
constexpr std::string_view named_colors =
    "black=#000000|white=#ffffff|red=#ff0000|green=#008000|blue=#0000ff|yellow=#ffff00|"
    "orange=#ffa500|purple=#800080|pink=#ffc0cb|cyan=#00ffff|magenta=#ff00ff|gray=#808080|"
    "grey=#808080|brown=#a52a2a|silver=#c0c0c0|gold=#ffd700|lime=#00ff00|navy=#000080|"
    "teal=#008080|transparent=#00000000|none=#00000000|";

std::string_view color_by_name(std::string_view name) {
    for (auto rest = named_colors; !rest.empty(); rest.remove_prefix(rest.find('|') + 1)) {
        const auto entry = rest.substr(0, rest.find('|'));
        if (entry.substr(0, entry.find('=')) == name) {
            return entry.substr(entry.find('=') + 1);
        }
    }
    return {};
}

std::unexpected<ValueError> wrong_color(std::string_view text) {
    const std::string shown(text.substr(0, 40));
    if (const auto meant = color_by_name(text); !meant.empty()) {
        return wrong("must be written like \"#ff8800\", got '" + shown + "'. Did you mean '" +
                         std::string(meant) + "'?",
                     shown, std::string(meant));
    }
    return wrong("must be a color such as \"#ff8800\" or \"#ff880080\", got '" + shown + "'",
                 shown);
}

// Reads the entries of one table. It keeps the first mistake.
class TableReader {
  public:
    TableReader(lua_State *state, int index) : state_(state), top_(lua_gettop(state)) {
        state::push_contents(state, index);
        table_ = lua_gettop(state);
        size_ = std::min<std::size_t>(lua_rawlen(state, table_), max_items);
    }
    ~TableReader() { lua_settop(state_, top_); }
    TableReader(const TableReader &) = delete;
    TableReader &operator=(const TableReader &) = delete;

    std::size_t size() const noexcept { return size_; }
    int entry(std::size_t position) {
        lua_rawgeti(state_, table_, static_cast<lua_Integer>(position));
        return lua_gettop(state_);
    }
    bool has(const char *name) {
        lua_pushstring(state_, name);
        const bool there = lua_rawget(state_, table_) != LUA_TNIL;
        lua_pop(state_, 1);
        return there;
    }
    // Leaves value as it is if there is no such entry.
    void number(const char *name, float &value) { number_at(push(name), name, value); }
    void number(std::size_t position, float &value) {
        number_at(entry(position), "entry " + std::to_string(position), value);
    }
    void boolean(const char *name, bool &value) {
        const int index = push(name);
        if (lua_isboolean(state_, index)) {
            value = lua_toboolean(state_, index) != 0;
        } else if (!lua_isnil(state_, index)) {
            fail(std::string("has a wrong '") + name + "', which must be true or false", name);
        }
    }
    void color(const char *name, paint::Color &value) { color_at(push(name), value); }
    void color_at(int index, paint::Color &value) {
        if (lua_isnil(state_, index)) {
            return;
        }
        if (lua_type(state_, index) != LUA_TSTRING) {
            return fail("must have colors such as \"#ff8800\"");
        }
        const std::string_view text = lua_tostring(state_, index);
        if (const auto color = parse_color(text)) {
            value = *color;
        } else if (!error_) {
            error_ = wrong_color(text).error();
        }
    }
    std::string_view text(const char *name) {
        const int index = push(name);
        if (lua_isnil(state_, index)) {
            return {};
        }
        if (lua_type(state_, index) != LUA_TSTRING) {
            fail(std::string("has a wrong '") + name + "', which must be a string", name);
            return {};
        }
        return lua_tostring(state_, index);
    }
    // Refuses names that are not in a list such as "x|y|".
    void only(std::string_view names) {
        for (lua_pushnil(state_); lua_next(state_, table_) != 0; lua_pop(state_, 1)) {
            if (lua_type(state_, -2) != LUA_TSTRING) {
                continue;
            }
            const std::string name = lua_tostring(state_, -2);
            if (("|" + std::string(names)).find("|" + name + "|") == std::string::npos) {
                Suggestion suggestion(name);
                suggestion.consider_all(names);
                fail("has an unknown entry '" + name + "'." + suggestion.question(), name,
                     std::string(suggestion.best()));
            }
        }
    }
    void fail(std::string message, std::string word = {}, std::string suggestion = {}) {
        if (!error_) {
            error_ = {std::move(message), std::move(word), std::move(suggestion)};
        }
    }
    int push(const char *name) {
        lua_pushstring(state_, name);
        lua_rawget(state_, table_);
        return lua_gettop(state_);
    }
    lua_State *state() const noexcept { return state_; }
    int table() const noexcept { return table_; }
    Read finish(ui::Value value) {
        if (error_) {
            return std::unexpected(std::move(*error_));
        }
        return value;
    }
    const std::optional<ValueError> &error() const noexcept { return error_; }

  private:
    void number_at(int index, const std::string &name, float &value) {
        if (lua_isnil(state_, index)) {
            return;
        }
        const double number = lua_tonumber(state_, index);
        if (lua_type(state_, index) != LUA_TNUMBER || !std::isfinite(number)) {
            return fail("has a wrong '" + name + "', which must be a number", name);
        }
        // Beyond what a float can hold, the nearest limit is meant.
        value = static_cast<float>(std::clamp(number, -1e30, 1e30));
    }

    lua_State *state_;
    int top_, table_ = 0;
    std::size_t size_ = 0;
    std::optional<ValueError> error_;
};

// { 4, 8 } or { 1, 2, 3, 4 } clockwise, or by name, where x is left and right.
Read read_edges(lua_State *state, int index) {
    TableReader reader(state, index);
    paint::Edges edges{};
    switch (reader.size()) {
    case 0:
        reader.only("x|y|top|right|bottom|left|");
        reader.number("x", edges.right);
        reader.number("y", edges.top);
        edges = {edges.top, edges.right, edges.top, edges.right};
        reader.number("top", edges.top);
        reader.number("right", edges.right);
        reader.number("bottom", edges.bottom);
        reader.number("left", edges.left);
        break;
    case 1:
        reader.number(1, edges.top);
        edges = {edges.top, edges.top, edges.top, edges.top};
        break;
    case 2:
        reader.number(1, edges.top);
        reader.number(2, edges.right);
        edges = {edges.top, edges.right, edges.top, edges.right};
        break;
    case 3:
        reader.number(1, edges.top);
        reader.number(2, edges.right);
        reader.number(3, edges.bottom);
        edges.left = edges.right;
        break;
    case 4:
        reader.number(1, edges.top);
        reader.number(2, edges.right);
        reader.number(3, edges.bottom);
        reader.number(4, edges.left);
        break;
    default:
        return wrong("must have 2 numbers for top and bottom, then left and right, or 4 clockwise "
                     "from the top");
    }
    return reader.finish(ui::Value::edges(edges));
}

Read read_corners(lua_State *state, int index) {
    TableReader reader(state, index);
    paint::Corners corners{};
    if (reader.size() == 0) {
        reader.only("top_left|top_right|bottom_right|bottom_left|");
        reader.number("top_left", corners.top_left);
        reader.number("top_right", corners.top_right);
        reader.number("bottom_right", corners.bottom_right);
        reader.number("bottom_left", corners.bottom_left);
    } else if (reader.size() == 4) {
        reader.number(1, corners.top_left);
        reader.number(2, corners.top_right);
        reader.number(3, corners.bottom_right);
        reader.number(4, corners.bottom_left);
    } else {
        return wrong("must have 4 numbers, clockwise from the top left");
    }
    return reader.finish(ui::Value::corners(corners));
}

void read_kind(TableReader &reader, paint::Fill::Kind &kind) {
    if (const std::string word(reader.text("kind")); word == "radial") {
        kind = paint::Fill::Kind::radial;
    } else if (word == "conic") {
        kind = paint::Fill::Kind::conic;
    } else if (word == "linear") {
        kind = paint::Fill::Kind::linear;
    } else if (!word.empty()) {
        reader.fail("has an unknown 'kind', which can be 'linear', 'radial' or 'conic'", word);
    }
}

// Where a gradient goes or begins if neither it nor the config says.
float plain_angle(paint::Fill::Kind kind) noexcept {
    return kind == ui::first_parts.gradient ? ui::first_parts.angle : 0;
}

Read read_gradient(lua_State *state, int index) {
    TableReader reader(state, index);
    reader.only("angle|kind|");
    const auto count = reader.size();
    if (count < 2 || count > 64) {
        return wrong("must be a color, or a gradient with 2 or more colors such as { \"#ff0000\", "
                     "\"#0000ff\", angle = 90 }");
    }
    auto kind = parts(state).gradient;
    read_kind(reader, kind);
    float angle = kind == parts(state).gradient ? parts(state).angle : plain_angle(kind);
    reader.number("angle", angle);
    std::vector<paint::Stop> stops;
    for (std::size_t i = 0; i < count; ++i) {
        auto position = 100 * static_cast<float>(i) / static_cast<float>(count - 1);
        paint::Stop stop{};
        const int entry = reader.entry(i + 1);
        if (lua_istable(state, entry)) {
            TableReader pair(state, entry);
            pair.color_at(pair.entry(1), stop.color);
            pair.number(2, position);
            if (pair.error()) {
                return std::unexpected(*pair.error());
            }
        } else {
            reader.color_at(entry, stop.color);
        }
        stop.position = std::clamp(position / 100, stops.empty() ? 0 : stops.back().position, 1.0F);
        stops.push_back(stop);
        lua_settop(state, entry - 1);
    }
    return reader.finish(ui::Value::gradient(kind, angle, stops));
}

std::optional<ValueError> read_shadow(lua_State *state, int index, paint::Shadow &shadow,
                                      From from) {
    TableReader reader(state, index);
    reader.only("x|y|blur|spread|color|inside|");
    shadow = parts(state).shadow;
    const auto number = [&](const char *name, float &value, float low) {
        reader.number(name, value);
        const float nearest = std::clamp(value, low, ui::farthest_shadow);
        if (from == From::config && nearest != value) {
            std::array<char, 80> message;
            std::snprintf(message.data(), message.size(),
                          "has a wrong '%s', which must be from %g to %g", name,
                          static_cast<double>(low), static_cast<double>(ui::farthest_shadow));
            reader.fail(message.data(), name);
        }
        value = nearest;
    };
    number("x", shadow.x, -ui::farthest_shadow);
    number("y", shadow.y, -ui::farthest_shadow);
    number("blur", shadow.blur, 0);
    number("spread", shadow.spread, -ui::farthest_shadow);
    reader.color("color", shadow.color);
    reader.boolean("inside", shadow.inside);
    return reader.error();
}

Read read_shadows(lua_State *state, int index, From from) {
    TableReader reader(state, index);
    std::vector<paint::Shadow> shadows(
        std::min<std::size_t>(std::max<std::size_t>(reader.size(), 1), 16));
    if (reader.size() == 0) {
        if (auto error = read_shadow(state, index, shadows[0], from)) {
            return std::unexpected(std::move(*error));
        }
    }
    for (std::size_t i = 0; i < reader.size() && i < shadows.size(); ++i) {
        const int entry = reader.entry(i + 1);
        if (!lua_istable(state, entry)) {
            return wrong("must be a table such as { y = 2, blur = 8 }, or a list of them");
        }
        if (auto error = read_shadow(state, entry, shadows[i], from)) {
            return std::unexpected(std::move(*error));
        }
    }
    return ui::Value::shadows(shadows);
}

void read_easing(TableReader &reader, ui::Easing &into) {
    auto *state = reader.state();
    const int easing = reader.push("easing");
    if (lua_istable(state, easing)) {
        TableReader curve(state, easing);
        for (const auto &[position, value] : {std::pair{1, &into.x1}, std::pair{2, &into.y1},
                                              std::pair{3, &into.x2}, std::pair{4, &into.y2}}) {
            curve.number(static_cast<std::size_t>(position), *value);
        }
        into.x1 = std::clamp(into.x1, 0.0F, 1.0F);
        into.x2 = std::clamp(into.x2, 0.0F, 1.0F);
        if (curve.size() != 4) {
            reader.fail("has an 'easing' that must have 4 numbers", "easing");
        } else if (curve.error()) {
            reader.fail(curve.error()->message, "easing");
        }
    } else if (!lua_isnil(state, easing)) {
        const std::string name(reader.text("easing"));
        if (const auto *known = ui::easing::find(name)) {
            into = *known;
        } else {
            Suggestion suggestion(name);
            suggestion.consider_all("linear|ease|ease_in|ease_out|ease_in_out");
            reader.fail("has an unknown easing '" + name + "'." + suggestion.question(), name,
                        std::string(suggestion.best()));
        }
    }
}

// 0.2, or { duration = 0.2, easing = "ease_out", delay = 0.1 }
std::optional<ValueError> read_transition(lua_State *state, int index, ui::Transition &transition) {
    transition.delay = parts(state).delay;
    transition.easing = parts(state).easing;
    if (lua_type(state, index) == LUA_TNUMBER) {
        transition.duration = static_cast<float>(lua_tonumber(state, index));
    } else if (lua_istable(state, index)) {
        TableReader reader(state, index);
        reader.only("duration|delay|easing|");
        reader.number("duration", transition.duration);
        reader.number("delay", transition.delay);
        read_easing(reader, transition.easing);
        if (reader.error()) {
            return reader.error();
        }
    } else {
        return ValueError{"must have times in seconds, such as { color = 0.2 }"};
    }
    if (!std::isfinite(transition.duration) || !std::isfinite(transition.delay) ||
        transition.duration < 0 || transition.duration > 60 || transition.delay < 0 ||
        transition.delay > 60) {
        return ValueError{"must have times from 0 to 60 seconds"};
    }
    return std::nullopt;
}

Read read_transitions(lua_State *state, int index) {
    std::vector<ui::Transition> transitions;
    TableReader reader(state, index);
    if (reader.has("duration") || reader.has("easing")) {
        ui::Transition all;
        if (auto error = read_transition(state, index, all)) {
            return std::unexpected(std::move(*error));
        }
        transitions.push_back(all);
        return ui::Value::transitions(transitions);
    }
    for (lua_pushnil(state); lua_next(state, reader.table()) != 0; lua_pop(state, 1)) {
        if (lua_type(state, -2) != LUA_TSTRING) {
            return wrong("must name the options that change slowly, such as { color = 0.2 }");
        }
        const std::string name = lua_tostring(state, -2);
        const auto *prop = ui::find_prop(name);
        ui::Transition transition;
        if (name != "all" && (!prop || !ui::animatable(*prop))) {
            Suggestion suggestion(name);
            for (std::size_t i = 0; i < ui::prop_count; ++i) {
                if (ui::animatable(static_cast<ui::Prop>(i))) {
                    suggestion.consider(ui::info(static_cast<ui::Prop>(i)).name);
                }
            }
            return wrong(prop ? "cannot change '" + name + "' slowly"
                              : "names an unknown option '" + name + "'." + suggestion.question(),
                         name, prop ? "" : std::string(suggestion.best()));
        }
        if (auto error = read_transition(state, lua_gettop(state), transition)) {
            return std::unexpected(std::move(*error));
        }
        if (name != "all") {
            transition.prop = *prop;
            transition.all = false;
        }
        transitions.push_back(transition);
    }
    return ui::Value::transitions(transitions);
}

Read read_numbers(lua_State *state, int index) {
    TableReader reader(state, index);
    std::vector<float> numbers(reader.size());
    for (std::size_t i = 0; i < numbers.size(); ++i) {
        reader.number(i + 1, numbers[i]);
        lua_pop(state, 1);
    }
    return reader.finish(ui::Value::numbers(numbers));
}

// { strength = 0.5, tint = "#5080d0" }
Read read_inputs(lua_State *state, int index) {
    TableReader reader(state, index);
    std::vector<ui::ShaderInput> inputs;
    for (lua_pushnil(state); lua_next(state, reader.table()) != 0; lua_pop(state, 1)) {
        ui::ShaderInput input;
        if (lua_type(state, -2) != LUA_TSTRING) {
            return wrong("must have names, such as { strength = 0.5 }");
        }
        const std::string_view name = lua_tostring(state, -2);
        if (name.empty() || name.size() >= input.name.size() || inputs.size() >= 64) {
            return wrong("can have 64 names with up to 31 letters");
        }
        std::ranges::copy(name, input.name.begin());
        const int value = lua_gettop(state);
        if (lua_type(state, value) == LUA_TSTRING) {
            input.is_color = 1;
            reader.color_at(value, input.color);
        } else if (lua_isboolean(state, value)) {
            input.number = lua_toboolean(state, value) != 0 ? 1 : 0;
        } else if (const double number = lua_tonumber(state, value);
                   lua_type(state, value) == LUA_TNUMBER && std::isfinite(number)) {
            input.number = static_cast<float>(std::clamp(number, -1e30, 1e30));
        } else {
            return wrong("must have numbers and colors, but '" + std::string(name) + "' is " +
                             shown_value(state, value),
                         std::string(name));
        }
        inputs.push_back(input);
    }
    // Lua has no order, and the same table should give the same value.
    std::ranges::sort(inputs, {}, &ui::ShaderInput::name);
    return reader.finish(ui::Value::inputs(inputs));
}

struct Entry {
    const char *name;
    float &value;
    float low, high;
};
constexpr float day = 86400;

// Also adds their names to the list.
void read_numbers(TableReader &reader, std::string &names, std::initializer_list<Entry> entries) {
    for (const Entry &entry : entries) {
        names += std::string(entry.name) + "|";
        reader.number(entry.name, entry.value);
        if (!(entry.value >= entry.low && entry.value <= entry.high)) {
            std::array<char, 100> message;
            std::snprintf(message.data(), message.size(),
                          "has a wrong '%s', which must be from %g to %g", entry.name,
                          static_cast<double>(entry.low), static_cast<double>(entry.high));
            reader.fail(message.data(), entry.name);
        }
    }
}

} // namespace

std::optional<ValueError> read_parts(lua_State *state, int index, std::string_view table,
                                     ui::Parts &parts) {
    if (table == "shadow") {
        return read_shadow(state, index, parts.shadow, From::config);
    }
    TableReader reader(state, index);
    if (table == "gradient") {
        reader.only("kind|angle|");
        const auto before = parts.gradient;
        read_kind(reader, parts.gradient);
        if (parts.gradient != before) {
            parts.angle = plain_angle(parts.gradient);
        }
        reader.number("angle", parts.angle);
    } else if (table == "gpu") {
        std::string names = "enabled|";
        read_numbers(reader, names,
                     {
                         Entry{"unload_after", parts.gpu.unload_after, 0, day},
                         Entry{"unload_after_at_most", parts.gpu.unload_after_at_most, 0, day},
                         Entry{"rest_after", parts.gpu.rest_after, 0, day},
                         Entry{"resets", parts.gpu.resets, 1, 1000},
                         Entry{"texture_memory", parts.gpu.texture_memory, 1, 65536},
                         Entry{"shader_size", parts.gpu.shader_size, 1, 1e6F},
                     });
        reader.boolean("enabled", parts.gpu.enabled);
        reader.only(names);
    } else if (table == "window_pictures") {
        std::string names;
        read_numbers(reader, names,
                     {
                         Entry{"memory", parts.window_pictures.memory, 0, 1024},
                         Entry{"at_once", parts.window_pictures.at_once, 1, 100},
                         Entry{"patience", parts.window_pictures.patience, 0.1F, day},
                     });
        reader.only(names);
    } else {
        reader.only("easing|delay|");
        read_easing(reader, parts.easing);
        reader.number("delay", parts.delay);
        if (parts.delay < 0 || parts.delay > 60) {
            reader.fail("has a wrong 'delay', which must be from 0 to 60 seconds", "delay");
        }
    }
    return reader.error();
}

std::string shown_value(lua_State *state, int index) {
    switch (lua_type(state, index)) {
    case LUA_TNIL:
        return "nil";
    case LUA_TSTRING:
        return "'" + std::string(lua_tostring(state, index)).substr(0, 60) + "'";
    case LUA_TNUMBER:
        if (std::isnan(lua_tonumber(state, index))) {
            return "nan, which is not a number";
        }
        [[fallthrough]];
    case LUA_TBOOLEAN: {
        std::string text = luaL_tolstring(state, index, nullptr);
        lua_pop(state, 1);
        return text;
    }
    default:
        return std::string("a ") + luaL_typename(state, index);
    }
}

namespace {

Read read_string(std::string_view text, const ui::PropInfo &info) {
    if (info.accepts(Kind::color)) {
        const auto color = parse_color(text);
        return color ? Read(ui::Value::color(*color)) : wrong_color(text);
    }
    if (info.accepts(Kind::text)) {
        return ui::Value::text(text);
    }
    if (info.accepts(Kind::automatic) && text == "auto") {
        return ui::Value::automatic();
    }
    if (info.accepts(Kind::percent) && text.ends_with('%')) {
        float number = 0;
        const auto *end = text.data() + text.size() - 1;
        const auto [rest, error] = std::from_chars(text.data(), end, number);
        if (error == std::errc{} && rest == end && std::isfinite(number)) {
            return ui::Value::percent(number);
        }
    }
    if (info.accepts(Kind::choice)) {
        if (const int choice = ui::find_choice(info.choices, text); choice >= 0) {
            return ui::Value::choice(static_cast<std::uint32_t>(choice));
        }
        Suggestion suggestion(text);
        std::string_view word;
        for (std::uint32_t i = 0; !(word = ui::choice_name(info.choices, i)).empty(); ++i) {
            suggestion.consider(word);
        }
        return wrong({}, std::string(text), std::string(suggestion.best()));
    }
    return wrong({});
}

// Names of icons, the best one first. They become one text with a line for each. A
// config need not check whether an app has an icon, so entries without a name are skipped.
Read read_names(lua_State *state, int index) {
    constexpr std::size_t most = 16;
    TableReader reader(state, index);
    std::string names;
    for (std::size_t i = 1; i <= std::min(reader.size(), most); ++i) {
        const int entry = reader.entry(i);
        if (lua_type(state, entry) == LUA_TSTRING) {
            std::size_t size = 0;
            const char *text = lua_tolstring(state, entry, &size);
            names += (names.empty() || size == 0 ? "" : "\n") + std::string(text, size);
        } else if (lua_toboolean(state, entry) != 0) {
            return wrong("must have names of icons, got " + shown_value(state, entry));
        }
        lua_pop(state, 1);
    }
    return ui::Value::text(names);
}

Read read_table(lua_State *state, int index, const ui::PropInfo &info, From from) {
    if (info.accepts(Kind::edges)) {
        return read_edges(state, index);
    }
    if (info.accepts(Kind::corners)) {
        return read_corners(state, index);
    }
    if (info.accepts(Kind::gradient)) {
        return read_gradient(state, index);
    }
    if (info.accepts(Kind::shadows)) {
        return read_shadows(state, index, from);
    }
    if (info.accepts(Kind::transitions)) {
        return read_transitions(state, index);
    }
    if (info.accepts(Kind::numbers)) {
        return read_numbers(state, index);
    }
    if (info.accepts(Kind::parts) && !info.accepts(Kind::text)) {
        return read_link_style(state, index, from);
    }
    if (info.accepts(Kind::inputs)) {
        return read_inputs(state, index);
    }
    return wrong({});
}

} // namespace

std::optional<paint::Color> parse_color(std::string_view text) noexcept {
    if (!text.starts_with('#')) {
        return std::nullopt;
    }
    text.remove_prefix(1);
    std::uint32_t value = 0;
    const auto *end = text.data() + text.size();
    const auto [rest, error] = std::from_chars(text.data(), end, value, 16);
    if (error != std::errc{} || rest != end) {
        return std::nullopt;
    }
    const auto byte = [&](unsigned shift) { return static_cast<std::uint8_t>(value >> shift); };
    const auto digit = [&](unsigned shift) {
        return static_cast<std::uint8_t>((value >> shift & 0xFU) * 17);
    };
    switch (text.size()) {
    case 3:
        return paint::Color{digit(8), digit(4), digit(0), 255};
    case 4:
        return paint::Color{digit(12), digit(8), digit(4), digit(0)};
    case 6:
        return paint::Color{byte(16), byte(8), byte(0), 255};
    case 8:
        return paint::Color{byte(24), byte(16), byte(8), byte(0)};
    default:
        return std::nullopt;
    }
}

std::string accepted_values(ui::Prop prop) {
    const auto &info = ui::info(prop);
    std::vector<std::string> parts;
    const auto add = [&](Kind kind, const char *words) {
        if (info.accepts(kind)) {
            parts.emplace_back(words);
        }
    };
    add(Kind::number, "a number");
    add(Kind::percent, "a part such as \"50%\"");
    add(Kind::automatic, "\"auto\"");
    add(Kind::boolean, "true or false");
    add(Kind::color, "a color such as \"#ff8800\"");
    add(Kind::text, prop == ui::Prop::name ? "the name of an icon or a list of names" : "a string");
    add(Kind::edges, "a list such as { 4, 8 }");
    add(Kind::corners, "a list of 4 numbers");
    add(Kind::gradient, "a gradient");
    add(Kind::shadows, "a table such as { y = 2, blur = 8 }");
    add(Kind::transitions, "a table such as { color = 0.2 }");
    add(Kind::numbers, "a list of numbers");
    if (!info.accepts(Kind::text)) {
        add(Kind::parts, "a table such as { underline = true }");
    }
    add(Kind::inputs, "a table such as { strength = 0.5 }");
    add(Kind::callback, "a function");
    if (info.accepts(Kind::choice)) {
        std::string_view word;
        for (std::uint32_t i = 0; !(word = ui::choice_name(info.choices, i)).empty(); ++i) {
            parts.push_back("'" + std::string(word) + "'");
        }
    }
    std::string result;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        result += (i == 0 ? "" : i + 1 == parts.size() ? " or " : ", ") + parts[i];
    }
    return result;
}

Read read_value(lua_State *state, int index, ui::Prop prop, From from) {
    index = lua_absindex(state, index);
    const auto &info = ui::info(prop);
    const auto type = lua_type(state, index);
    if (from == From::function && info.accepts(Kind::boolean) && !info.accepts(Kind::choice)) {
        return ui::Value::boolean(lua_toboolean(state, index) != 0);
    }
    Read result = wrong({});
    if (type == LUA_TNIL) {
        return ui::Value();
    }
    if (type == LUA_TBOOLEAN && info.accepts(Kind::boolean)) {
        return ui::Value::boolean(lua_toboolean(state, index) != 0);
    }
    if (type == LUA_TNUMBER && info.accepts(Kind::number)) {
        const double number = lua_tonumber(state, index);
        if (std::isfinite(number)) {
            if (from == From::config && (number < static_cast<double>(info.low) ||
                                         number > static_cast<double>(info.high))) {
                std::array<char, 80> range;
                std::snprintf(range.data(), range.size(), "must be from %g to %g",
                              static_cast<double>(info.low), static_cast<double>(info.high));
                return wrong(range.data() + (", got " + shown_value(state, index)));
            }
            // Beyond what a float can hold, the nearest limit is meant.
            return ui::Value::number(static_cast<float>(std::clamp(number, -1e30, 1e30)));
        }
    } else if (type == LUA_TNUMBER && info.accepts(Kind::text)) {
        lua_pushvalue(state, index);
        std::size_t size = 0;
        const char *text = lua_tolstring(state, -1, &size);
        auto value = ui::Value::text({text, size});
        lua_pop(state, 1);
        return value;
    } else if (type == LUA_TSTRING) {
        std::size_t size = 0;
        const char *text = lua_tolstring(state, index, &size);
        result = read_string({text, size}, info);
    } else if (type == LUA_TTABLE) {
        result = prop == ui::Prop::name ? read_names(state, index)
                                        : read_table(state, index, info, from);
    }
    if (!result && result.error().message.empty()) {
        auto &error = result.error();
        error.message = "must be " + accepted_values(prop) + ", got " + shown_value(state, index);
        if (!error.suggestion.empty()) {
            error.message += ". Did you mean '" + error.suggestion + "'?";
        }
    }
    return result;
}

api::Edges Convert<api::Edges>::get(lua_State *state, int index, const Expected &expected) {
    if (lua_type(state, index) == LUA_TNUMBER) {
        const auto all = number_argument(state, index, expected, false);
        return {all, all, all, all};
    }
    if (!lua_istable(state, index)) {
        wrong_type(state, index, expected, "a number or a list such as { 4, 8 }");
    }
    const auto value = read_edges(state, lua_absindex(state, index));
    if (!value) {
        const auto &error = value.error();
        raise(state, {.message = "'" + std::string(expected.name) + "' " + error.message,
                      .word = error.word,
                      .suggestion = error.suggestion});
    }
    const auto edges = value->edges();
    return {static_cast<double>(edges.top), static_cast<double>(edges.right),
            static_cast<double>(edges.bottom), static_cast<double>(edges.left)};
}

api::Length Convert<api::Length>::get(lua_State *state, int index, const Expected &expected) {
    if (lua_type(state, index) == LUA_TSTRING &&
        lua_tostring(state, index) == std::string("fill")) {
        return {.fill = true};
    }
    if (lua_type(state, index) != LUA_TNUMBER) {
        wrong_type(state, index, expected, "a number or \"fill\"");
    }
    auto range = expected;
    range.low = 1;
    range.high = 16384;
    return {.pixels = number_argument(state, index, range, false)};
}

api::MonitorChoice Convert<api::MonitorChoice>::get(lua_State *state, int index,
                                                    const Expected &expected) {
    if (lua_type(state, index) != LUA_TSTRING && !lua_istable(state, index)) {
        wrong_type(
            state, index, expected,
            "\"all\", \"focused\", the name of a monitor such as \"DP-1\", or a list of names");
    }
    api::MonitorChoice choice{.kind = api::MonitorChoice::named,
                              .names = argument<std::vector<std::string>>(state, index, expected)};
    if (choice.names.size() == 1 && (choice.names[0] == "all" || choice.names[0] == "focused")) {
        choice.kind =
            choice.names[0] == "all" ? api::MonitorChoice::all : api::MonitorChoice::focused;
        choice.names.clear();
    }
    return choice;
}

} // namespace minnow::script
