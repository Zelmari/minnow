#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace minnow::image {

// Follows a path and calls `enter` for each drive on the way, before anything on
// it is touched. So it is known which drive does not answer, even if everything
// after that waits forever. A drive is the number of a mount, as in
// /proc/self/mountinfo. Stops and returns false once `enter` does.
bool approach(const std::string &path, const std::function<bool(std::uint32_t drive)> &enter);

// Those that do not lie on disks of this computer, as far as they exist. No other
// drive is touched to find out. FUSE counts as another one.
std::vector<std::string> not_on_local_disks(std::vector<std::string> paths);

} // namespace minnow::image
