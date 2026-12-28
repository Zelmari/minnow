#include "ui/defaults.hpp"

#include "ui/parts.hpp"

#include <algorithm>
#include <utility>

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

bool Defaults::set(Group group, Prop prop, Value value, State state) {
    const PropInfo &row = info(prop);
    if (!is_common(prop) || !allowed_in(prop, state)) {
        return false;
    }
    if (state == State::tooltip) {
        if (!for_tooltip(prop)) {
            return false;
        }
    } else if (group.number() < type_count && !row.accepts(static_cast<Type>(group.number()))) {
        return false;
    }
    if (value && (!row.accepts(value.kind()) || !tidy(row, value))) {
        return false;
    }
    auto &values = values_[group.number()];
    std::erase_if(values, [&](const Value &old) {
        return old.prop_ == prop && old.state_ == static_cast<std::uint8_t>(state);
    });
    if (value) {
        value.prop_ = prop;
        value.state_ = static_cast<std::uint8_t>(state);
        values.push_back(std::move(value));
    }
    if (prop == Prop::blur) {
        blurs_ = std::ranges::any_of(values_, [](const auto &group_values) {
            return std::ranges::any_of(group_values, [](const Value &one) {
                return one.prop_ == Prop::blur && one.number() > 0;
            });
        });
    }
    return true;
}

const Value *Defaults::find(Group group, Prop prop, unsigned states) const noexcept {
    const Value *best = nullptr;
    for (const Value &value : values_[group.number()]) {
        if (value.prop_ == prop && (states >> value.state_ & 1U) != 0 &&
            (best == nullptr || value.state_ > best->state_)) {
            best = &value;
        }
    }
    return best;
}

} // namespace minnow::ui
