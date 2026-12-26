#pragma once

#include "script/check.hpp"

#include <string>
#include <vector>

namespace minnow::script {

// A block of Lua from the docs, see tools/api/examples.py.
struct Example {
    std::string place; // "docs/styling.md:12"
    std::string code;
    std::vector<SourceFile> files;
    bool wrong; // it shows a mistake
};
const std::vector<Example> &examples();

} // namespace minnow::script
