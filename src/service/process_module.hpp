#pragma once

#include "api/process.hpp"

#include <functional>
#include <memory>
#include <string>

namespace minnow {

// What api::Process::create() returns, but launch() gives programs a token that
// lets them bring their window to the front. activation_token: returns one, or an
// empty text. Asked each time a program is launched.
std::unique_ptr<api::Process> make_process_module(Loop &loop,
                                                  std::function<std::string()> activation_token);

} // namespace minnow
