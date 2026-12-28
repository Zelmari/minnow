#pragma once

#include "base/error.hpp"
#include "base/fd.hpp"

#include <string>
#include <string_view>

// What the programs of Minnow on one Wayland display know about each other.
namespace minnow {

// A file for this display in the folder of the user that is logged in, such as
// "/run/user/1000/minnow/wayland-1.sock".
Result<std::string> display_file(std::string_view suffix);

// For minnow-lock: tells others that the screen of this display is locked, until the
// descriptor is closed. That also happens when the program crashes. Empty if there is
// no place for it.
Fd announce_lock();

// For everybody else: a descriptor if minnow-lock has locked the screen, or an empty
// one. It hangs up (EPOLLHUP) when that is over.
Fd find_lock();

// The file that is replaced each time minnow-lock has locked the screen. That it
// exists means nothing.
Result<std::string> lock_file();

} // namespace minnow
