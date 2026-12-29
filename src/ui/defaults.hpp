#pragma once

#include "base/gpu_reason.hpp"
#include "base/picture.hpp"
#include "ui/props.hpp"
#include "ui/value.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// What counts if nobody set a property. Minnow's own values are all in
// defaults.toml, and a config can put others on top of them with ui.defaults.
namespace minnow::ui {

const Value &initial_value(Type type, Prop prop) noexcept;
// For the column that has the content of a window. Empty if it is like any other
// column.
const Value &initial_value(Surface surface, Prop prop) noexcept;

// What a shadow, a gradient or a transition is like if it does not say, and how the
// GPU and still pictures of windows are used.
struct Parts {
    paint::Shadow shadow;
    paint::Fill::Kind gradient;
    float angle; // of gradients of this kind
    float delay;
    Easing easing;
    gpu::Settings gpu;
    WindowPictureSettings window_pictures;
};
extern const Parts first_parts;

// The defaults of one config. Trees that use them have to be told about changes
// with Tree::use().
class Defaults {
  public:
    // A kind of element, a kind of window, or every element.
    class Group {
      public:
        constexpr Group(Type type) noexcept : number_(static_cast<std::uint8_t>(type)) {}
        constexpr Group(Surface surface) noexcept
            : number_(static_cast<std::uint8_t>(type_count + static_cast<std::size_t>(surface))) {}
        static constexpr Group all() noexcept { return Group(type_count + surface_count); }
        constexpr std::size_t number() const noexcept { return number_; }
        // Empty if it is not for a kind of element.
        constexpr std::optional<Type> type() const noexcept {
            return number_ < type_count ? std::optional(static_cast<Type>(number_)) : std::nullopt;
        }
        constexpr bool operator==(const Group &) const noexcept = default;

      private:
        constexpr explicit Group(std::size_t number) noexcept
            : number_(static_cast<std::uint8_t>(number)) {}
        std::uint8_t number_;
    };

    // Returns false and changes nothing if the value makes no sense, see
    // Node::set(), or if the property is for one element alone, see is_common().
    // An empty value takes the default away.
    bool set(Group group, Prop prop, Value value, State state = State::normal);
    // The one for the last of these states, or null. One bit for each state.
    const Value *find(Group group, Prop prop, unsigned states) const noexcept;

    Parts parts = first_parts;
    // Whether an element can need the GPU because of them, and the place in the config
    // that says so.
    bool blurs() const noexcept { return blurs_; }
    std::string blur_place;

  private:
    friend class Node;
    std::span<const Value> values(Group group) const noexcept { return values_[group.number()]; }

    std::array<std::vector<Value>, type_count + surface_count + 1> values_;
    bool blurs_ = false;
};

} // namespace minnow::ui
