#pragma once

#include "base/error.hpp"
#include "ui/defaults.hpp"

#include <lua.hpp>
#include <optional>
#include <string>
#include <string_view>

// Turns what a config writes, such as "#ff0000" or { 4, 8 }, into values for
// elements.
namespace minnow::script {

// Whether a value was written in the config or came from a function. A function
// may return any number, and the element uses the nearest one that makes sense.
// For something that is on or off, nil and false mean off, and the rest on.
enum class From : std::uint8_t { config, function };

// The value at an index for a property. An error is the end of a sentence that
// begins with its name: "must be a number, got 'x'".
struct ValueError {
    std::string message;
    std::string word{}; // what to point at, if not the name
    std::string suggestion{};
};
std::expected<ui::Value, ValueError> read_value(lua_State *state, int index, ui::Prop prop,
                                                From from);

// For the tables "shadow", "gradient" and "change" of ui.defaults: what these
// values are like where a config does not say.
std::optional<ValueError> read_parts(lua_State *state, int index, std::string_view table,
                                     ui::Parts &parts);

// "#rgb", "#rgba", "#rrggbb" or "#rrggbbaa"
std::optional<paint::Color> parse_color(std::string_view text) noexcept;

// The value at an index, for an error message: "'top'", "5" or "a table".
std::string shown_value(lua_State *state, int index);
// "a number", "'top' or 'bottom'" and so on, for an error message.
std::string accepted_values(ui::Prop prop);

} // namespace minnow::script
