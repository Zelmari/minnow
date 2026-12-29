#pragma once

#include "api/lock.hpp"
#include "service/screen_lock.hpp"

#include <memory>

namespace minnow {

// minnow.lock. It asks logind about nothing unless a config wants that.
std::unique_ptr<api::Lock> make_lock_module(Loop &loop, ScreenLock::Options options);

} // namespace minnow
