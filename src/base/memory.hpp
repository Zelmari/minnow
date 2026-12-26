#pragma once

#include <cstddef>
#include <malloc.h>

namespace minnow {

// Call this after something large was freed. The C library may keep up to 64 MiB
// for later instead of giving it back to the system. Small sizes do nothing.
inline void return_memory(std::size_t freed) noexcept {
    if (freed >= std::size_t{1} << 20) {
        malloc_trim(0);
    }
}

} // namespace minnow
