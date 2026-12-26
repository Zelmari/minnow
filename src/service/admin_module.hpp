#pragma once

#include "api/admin.hpp"
#include "service/admin.hpp"

#include <memory>

namespace minnow {

// The module minnow.admin. Tests must give it a helper of their own: polkit's real
// one would count their passwords as wrong and might lock the user out.
std::unique_ptr<api::Admin> make_admin(Loop &loop, Admin::Options options);

} // namespace minnow
