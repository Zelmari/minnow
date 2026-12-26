#pragma once

#include <lua.hpp>

extern "C" void lua_swaptables(lua_State *L, int first, int second);
