#pragma once

#include "base/fd.hpp"

namespace minnow {

// Opens a path, only to look at it, if the kernel remembers the way. If not, errno is
// EAGAIN, or ENOENT if the kernel remembers that there is nothing. Never waits. Without
// follow, it opens a link and not what the link leads to.
Fd open_remembered(const char *path, bool follow = true);

} // namespace minnow
