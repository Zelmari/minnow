#pragma once

#include "ui/props.hpp"
#include "ui/value.hpp"

// What counts if nobody set a property. Minnow's own values are all in
// defaults.toml, and a config can put others on top of them with ui.defaults.
namespace minnow::ui {

const Value &initial_value(Type type, Prop prop) noexcept;
// For the column that has the content of a window. Empty if it is like any other
// column.
const Value &initial_value(Surface surface, Prop prop) noexcept;

// What a shadow, a gradient or a transition is like if it does not say.
struct Parts {
    paint::Shadow shadow;
    paint::Fill::Kind gradient;
    float angle; // of linear gradients
    float delay;
    Easing easing;
};
extern const Parts first_parts;

} // namespace minnow::ui
