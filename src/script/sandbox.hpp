#pragma once

#include <lua.hpp>
#include <string>
#include <string_view>

namespace minnow::script {

// The parts of Lua's standard library that a config can use.
//
// Left out is what could block or end Minnow, load compiled code, or start
// programs without Minnow knowing. Using such a name gives an error that says
// what to use instead.
struct Sandbox {
    // Creates the globals. Returns their names, separated by commas.
    static std::string open(lua_State *state);
    // What to use instead of a name that other Lua programs have, or nothing.
    static std::string_view hint(std::string_view name) noexcept;
    // The names of all globals, separated by "|".
    static std::string_view globals() noexcept;
};

} // namespace minnow::script
