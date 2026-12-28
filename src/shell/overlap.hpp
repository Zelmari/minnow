#pragma once

#include "ui/tree.hpp"

#include <optional>
#include <string>

namespace minnow::shell {

// Whether something in a row or column is larger than the room it got and lies
// on top of what is next to it, such as an icon on a title. Names the first two
// elements like that. Everything that a config does on purpose does not count:
// boxes, position, negative margins and translate. Only for `minnow shot`.
std::optional<std::string> find_overlap(const ui::Node &root);

} // namespace minnow::shell
