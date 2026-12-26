#pragma once

#include <lua.hpp>

// Counts up when the patch or an addition changes. Meson keeps an old copy of Lua in subprojects.
#define LUA_MINNOW_VERSION 3

extern "C" void lua_swaptables(lua_State *L, int first, int second);
