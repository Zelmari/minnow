#pragma once

#include <string_view>

namespace minnow::gpu {

// About how many words and signs a shader has once its macros are expanded and the bodies
// of functions are where they are called, as drivers do it. A few lines can become
// millions that way, which keep the compiler busy for minutes. Words in functions count
// less, because they take less time. The result may be too high
// if there are several macros or functions with the same name. It is infinite if macros
// are nested more than a hundred deep, contain each other, or hand on the name of a macro
// with arguments.
double expanded_size(std::string_view source);

} // namespace minnow::gpu
