#pragma once

#include <string_view>

namespace minnow::gpu {

// About how many words and signs a shader has once its macros are expanded. Macros that
// use each other can turn a few lines into millions, which keep the compiler busy for
// minutes. The result may be too high if a macro has several definitions. It is infinite
// if macros are nested more than a hundred deep.
double expanded_size(std::string_view source);

} // namespace minnow::gpu
