#pragma once

#include "script/engine.hpp"

#include <string>

namespace minnow::script {

// Gives a simulated config other sample values, for "minnow shot --samples FILE".
// The text is Lua and returns a table with modules and their fields:
//     return { battery = { available = false }, windows = { all = { { title = "x" } } } }
// What an object or an entry of a list does not say, it has from the samples in
// api/. Such lists can have any length. false stands for nil. Instead of a
// function of a module there can be another one. Call it before the config runs.
// False: it reported a problem.
bool use_samples(Engine &engine, const std::string &text, const std::string &name);

} // namespace minnow::script
