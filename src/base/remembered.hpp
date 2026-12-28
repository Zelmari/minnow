#pragma once

#include "base/fd.hpp"

#include <cstddef>
#include <functional>

namespace minnow {

// Opens a path, only to look at it, if the kernel remembers the way. If not, errno is
// EAGAIN, or ENOENT if the kernel remembers that there is nothing. Never waits. Without
// follow, it opens a link and not what the link leads to.
Fd open_remembered(const char *path, bool follow = true);

// The same for any other way to open something with RESOLVE_CACHED. If somebody mounts
// something at that moment, wherever that is, the kernel says EAGAIN although it remembers
// the way. This tries again until that is no accident. names: how many the path has.
Fd try_remembered(std::size_t names, const std::function<Fd()> &open);

} // namespace minnow
