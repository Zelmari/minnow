#pragma once

#include "base/error.hpp"

#include <string>
#include <string_view>
#include <vector>

// The commands that help to write a config: "minnow doc" and "minnow init".
//
// data: the installed folder share/minnow, with reference.md, AGENTS.md, starter
// and library.
namespace minnow::script {

// The part of the reference about a name: "battery", "ui.text", "timer:stop",
// "gap" or "Looks". Everything without a name. If nothing fits, the error suggests
// a name.
Result<std::string> find_doc(const std::string &data, std::string_view name);
// The same for a text that has the format of reference.md.
Result<std::string> find_in_reference(std::string_view reference, std::string_view name);

// Fills a config folder with a config to start from, AGENTS.md and settings for
// the Lua language server. Files that are there already are kept. Returns what it
// did, one line for each file.
Result<std::vector<std::string>> init_config(const std::string &data, const std::string &folder);

} // namespace minnow::script
