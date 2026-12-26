#pragma once

#include "base/error.hpp"

#include <cstdio>

namespace minnow {

// For problems that no config asked about, such as a file that cannot be saved.
inline void log_problem(const Error &error) {
    std::fprintf(stderr, "minnow: %s\n", error.message.c_str());
}

} // namespace minnow
