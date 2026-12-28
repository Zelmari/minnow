#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace minnow::image {

// Follows a path and calls `enter` for each drive on the way, before anything on
// it is touched. So it is known which drive does not answer, even if everything
// after that waits forever. A drive is the number of a mount, as in
// /proc/self/mountinfo. Stops and returns false once `enter` does.
bool approach(const std::string &path, const std::function<bool(std::uint32_t drive)> &enter);

} // namespace minnow::image
