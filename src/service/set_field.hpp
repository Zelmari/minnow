#pragma once

#include "base/reactive.hpp"

#include <type_traits>
#include <utility>

namespace minnow {

// Stores a value and tells the readers of its field, but only if it is new.
template <typename Value>
void set_field(Source &source, Source::Field field, Value &value,
               std::type_identity_t<Value> next) {
    if (value != next) {
        value = std::move(next);
        source.changed(field);
    }
}

} // namespace minnow
