#pragma once

#include <string_view>

namespace minnow::lock {

// Messages for whoever started the lock screen. Perhaps nobody reads them: the
// pipe of a program that hangs is full, and Ctrl+S stops a terminal. Then they
// are lost, because the lock screen must never wait for anybody.

// The same for everything else that writes to the standard error output, also in
// programs that this one starts. Call it first. Whoever shares the output does
// not notice.
void never_wait_for_readers() noexcept;

void complain(std::string_view message);

} // namespace minnow::lock
