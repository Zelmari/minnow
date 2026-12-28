#include "script/state.hpp"

#include "base/reactive.hpp"
#include "script/engine.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <lua-minnow.hpp>
#if !defined(LUA_MINNOW_VERSION) || LUA_MINNOW_VERSION != 4
#error "Delete the folder subprojects/lua-5.5.1, which is from an older version, and build again."
#endif
#include <new>

namespace minnow::script::state {

namespace {

// Keys that no config can have, because they are addresses in here.
constexpr char contents_key = 0, source_key = 0, metatable_key = 0;

// Fields of the source. Keys of the table have higher numbers.
constexpr Source::Field length_field = 1, everything_field = 2, first_key = 16;

// The number of a key. Two keys may share one, which only causes a needless
// run. It must depend on the contents of a string, because the same string can
// have another address later.
Source::Field field_of(lua_State *state, int index) {
    std::uint64_t hash = 0xcbf29ce484222325U;
    const auto add = [&](const char *data, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) {
            hash = (hash ^ static_cast<unsigned char>(data[i])) * 0x100000001b3U;
        }
    };
    if (lua_type(state, index) == LUA_TSTRING) {
        std::size_t size = 0;
        const char *text = lua_tolstring(state, index, &size);
        add(text, size);
    } else if (int is_integer = 0; lua_type(state, index) == LUA_TNUMBER) {
        const auto number = lua_tointegerx(state, index, &is_integer); // 1.0 is the same key as 1
        const auto fraction = lua_tonumber(state, index);
        is_integer != 0 ? add(reinterpret_cast<const char *>(&number), sizeof(number))
                        : add(reinterpret_cast<const char *>(&fraction), sizeof(fraction));
    } else if (lua_isboolean(state, index)) {
        hash = lua_toboolean(state, index) != 0 ? 1 : 0;
    } else {
        const void *address = lua_topointer(state, index);
        add(reinterpret_cast<const char *>(&address), sizeof(address));
    }
    constexpr std::uint64_t range = (std::uint64_t{1} << 31) - first_key;
    return static_cast<Source::Field>((hash ^ (hash >> 32)) % range) + first_key;
}

Source *source_of(lua_State *state, int index) {
    lua_rawgetp(state, index, &source_key);
    auto *source = static_cast<Source *>(lua_touserdata(state, -1));
    lua_pop(state, 1);
    return source;
}

// Tells the running effect that it depends on a field.
void track(lua_State *state, int index, Source::Field field) {
    if (!Reactor::current()) {
        return;
    }
    auto *source = source_of(state, index);
    if (!source) {
        index = lua_absindex(state, index);
        source = new (lua_newuserdatauv(state, sizeof(Source), 0)) Source;
        lua_rawgetp(state, LUA_REGISTRYINDEX, &source_key);
        lua_setmetatable(state, -2);
        lua_rawsetp(state, index, &source_key);
    }
    source->read(field);
}

// Warns if this is a slow way to use the value.
void check_read(lua_State *state, const char *name) {
    if (auto &engine = Engine::from(state); engine.simulated()) {
        engine.check_read(state, name ? "'" + std::string(name) + "'" : "a list from minnow.state",
                          false);
    }
}

int read(lua_State *state) {
    track(state, 1, field_of(state, 2));
    check_read(state, lua_type(state, 2) == LUA_TSTRING ? lua_tostring(state, 2) : nullptr);
    lua_rawgetp(state, 1, &contents_key);
    lua_pushvalue(state, 2);
    lua_rawget(state, -2);
    return 1;
}

int write(lua_State *state) {
    Engine::from(state).check_may_change(state);
    convert(state, 3);
    lua_settop(state, 3);
    lua_rawgetp(state, 1, &contents_key);
    lua_pushvalue(state, 2);
    lua_rawget(state, 4);
    if (lua_rawequal(state, 3, 5) != 0) {
        return 0;
    }
    const auto length = lua_rawlen(state, 4);
    lua_pushvalue(state, 2);
    lua_pushvalue(state, 3);
    lua_rawset(state, 4);
    if (auto *source = source_of(state, 1)) {
        source->changed(field_of(state, 2));
        source->changed(everything_field);
        if (lua_rawlen(state, 4) != length) {
            source->changed(length_field);
        }
    }
    return 0;
}

int length(lua_State *state) {
    track(state, 1, length_field);
    lua_rawgetp(state, 1, &contents_key);
    lua_pushinteger(state, static_cast<lua_Integer>(lua_rawlen(state, -1)));
    return 1;
}

// next() for both kinds of tables.
int next(lua_State *state) {
    luaL_checktype(state, 1, LUA_TTABLE);
    lua_settop(state, 2);
    push_contents(state, 1);
    lua_replace(state, 1);
    if (lua_next(state, 1) != 0) {
        return 2;
    }
    lua_pushnil(state);
    return 1;
}

int pairs(lua_State *state) {
    lua_pushcfunction(state, next);
    lua_pushvalue(state, 1);
    lua_pushnil(state);
    return 3;
}

int next_index(lua_State *state) {
    const auto index =
        static_cast<lua_Integer>(static_cast<lua_Unsigned>(luaL_checkinteger(state, 2)) + 1);
    lua_pushinteger(state, index);
    if (is_state(state, 1)) {
        lua_rawgetp(state, 1, &contents_key);
        return lua_rawgeti(state, -1, index) == LUA_TNIL ? 1 : (lua_remove(state, -2), 2);
    }
    return lua_geti(state, 1, index) == LUA_TNIL ? 1 : 2;
}

int ipairs(lua_State *state) {
    luaL_checkany(state, 1);
    if (is_state(state, 1)) {
        track(state, 1, everything_field);
        check_read(state, nullptr);
    }
    lua_pushcfunction(state, next_index);
    lua_pushvalue(state, 1);
    lua_pushinteger(state, 0);
    return 3;
}

} // namespace

bool is_state(lua_State *state, int index) {
    if (lua_type(state, index) != LUA_TTABLE || !lua_getmetatable(state, index)) {
        return false;
    }
    lua_rawgetp(state, LUA_REGISTRYINDEX, &metatable_key);
    const bool same = lua_rawequal(state, -1, -2) != 0;
    lua_pop(state, 2);
    return same;
}

void push_contents(lua_State *state, int index) {
    if (is_state(state, index)) {
        track(state, index, everything_field);
        lua_rawgetp(state, index, &contents_key);
    } else {
        lua_pushvalue(state, index);
    }
}

namespace {

bool is_plain_table(lua_State *state, int index) {
    if (lua_type(state, index) != LUA_TTABLE) {
        return false;
    }
    if (lua_getmetatable(state, index)) {
        lua_pop(state, 1);
        return false;
    }
    return true;
}

// Turns the plain table on top into a state table and replaces it with its contents.
void make_state(lua_State *state) {
    if (!lua_checkstack(state, 8)) {
        raise(state, {.message = "tables are nested too deeply"});
    }
    const int table = lua_gettop(state);
    lua_createtable(state, 0, 2);
    lua_swaptables(state, table, -1);
    lua_pushvalue(state, -1);
    lua_rawsetp(state, table, &contents_key);
    lua_rawgetp(state, LUA_REGISTRYINDEX, &metatable_key);
    lua_setmetatable(state, table);
    lua_replace(state, table);
}

} // namespace

void convert(lua_State *state, int index) {
    if (!is_plain_table(state, index)) {
        return;
    }
    // Without recursion, so that deep tables cannot use up the C stack. Each
    // level keeps its contents and the key it has reached on the Lua stack.
    const int bottom = lua_gettop(state);
    lua_pushvalue(state, index);
    make_state(state);
    lua_pushnil(state);
    while (lua_gettop(state) > bottom) {
        if (lua_next(state, -2) == 0) {
            lua_pop(state, 1);
        } else if (is_plain_table(state, -1)) {
            // A table that contains itself has a metatable by now, which ends this.
            make_state(state);
            lua_pushnil(state);
        } else {
            lua_pop(state, 1);
        }
    }
}

void open(lua_State *state) {
    lua_createtable(state, 0, 5);
    const luaL_Reg functions[] = {{"__index", read},
                                  {"__newindex", write},
                                  {"__len", length},
                                  {"__pairs", pairs},
                                  {nullptr, nullptr}};
    luaL_setfuncs(state, functions, 0);
    lua_pushliteral(state, "state");
    lua_setfield(state, -2, "__metatable");
    lua_rawsetp(state, LUA_REGISTRYINDEX, &metatable_key);

    lua_createtable(state, 0, 1);
    lua_pushcfunction(state, [](lua_State *from) {
        static_cast<Source *>(lua_touserdata(from, 1))->~Source();
        return 0;
    });
    lua_setfield(state, -2, "__gc");
    lua_rawsetp(state, LUA_REGISTRYINDEX, &source_key);

    lua_pushcfunction(state, next);
    lua_setglobal(state, "next");
    lua_pushcfunction(state, ipairs);
    lua_setglobal(state, "ipairs");
}

} // namespace minnow::script::state
