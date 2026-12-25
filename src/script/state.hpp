#pragma once

#include <lua.hpp>

// Tables from minnow.state.
//
// minnow.state{} moves the contents of a table into a hidden one, and gives the
// table that everybody holds a metatable that reads and writes there. So the
// table is the same one as before, tables inside it work the same way, and
// Lua's table functions work on it. What an effect needs to hear about changes
// is only created when an effect reads the table.
namespace minnow::script::state {

// Creates the metatable and replaces next and ipairs with ones that know these
// tables. Called once for each Lua state.
void open(lua_State *state);

// Turns the plain table at an index, and those in it, into a state table.
// Other values and tables with a metatable stay as they are.
void convert(lua_State *state, int index);

// Pushes a table that lua_next and lua_rawlen can read: the contents if it is
// a state table, or else the value itself. Remembers for the running effect
// that it depends on everything in it.
void push_contents(lua_State *state, int index);
bool is_state(lua_State *state, int index);

} // namespace minnow::script::state
