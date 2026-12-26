#include "ui/defaults.hpp"

#include <array>
#include <cstdint>
#include <iterator>

namespace minnow::ui {
namespace {

#include "ui/defaults.inc"

const Value &value_at(std::uint8_t number) noexcept {
    return number < std::size(plain_values) ? plain_values[number]
                                            : shared_value(number - std::size(plain_values));
}

} // namespace

constinit const Parts first_parts = initial_parts;

const Value &initial_value(Type type, Prop prop) noexcept {
    return value_at(element_values[static_cast<std::size_t>(type)][static_cast<std::size_t>(prop)]);
}

const Value &initial_value(Surface surface, Prop prop) noexcept {
    return value_at(
        window_values[static_cast<std::size_t>(surface)][static_cast<std::size_t>(prop)]);
}

} // namespace minnow::ui
