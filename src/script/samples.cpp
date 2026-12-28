#include "script/samples.hpp"

#include "script/binding.hpp"

namespace minnow::script {
namespace {

// Checks the entries of a table, which are fields of a module or of a sample
// object, and makes objects of tables where the API has objects.
void read_fields(lua_State *state, int table, const Type &type, unsigned which,
                 const std::string &name);

// Lists are easier to write without an id for each entry, but ui.each needs
// different ones. Without this, the fourth window would be the first one again.
void give_id(lua_State *state, int entry, int model, lua_Integer number) {
    const auto object = sample_object_at(state, model);
    if (object.type && !std::string_view(object.type->members).starts_with("=id|")) {
        return;
    }
    lua_getfield(state, entry, "id");
    lua_getfield(state, model, "id");
    if (lua_isnil(state, -2) && !lua_isnil(state, -1)) {
        if (lua_isinteger(state, -1)) {
            lua_pushinteger(state, number);
        } else {
            lua_pushfstring(state, "%s-%I", lua_tostring(state, -1), number);
        }
        lua_setfield(state, entry, "id");
    }
    lua_pop(state, 2);
}

// Takes a value and the usual sample in its place from the stack, and pushes what
// to use. entry: it is in a list, so a table there has fixed names.
void adapt(lua_State *state, const std::string &name, bool entry) {
    luaL_checkstack(state, 8, nullptr);
    const int model = lua_gettop(state), value = model - 1;
    const auto need_table = [&] {
        if (!lua_istable(state, value)) {
            raise(state,
                  {.message = name + " must be a table, got " + luaL_typename(state, value)});
        }
    };
    if (const auto object = sample_object_at(state, model); object.type) {
        if (lua_toboolean(state, value) == 0) {
            lua_pushlightuserdata(state, nullptr);
        } else {
            need_table();
            read_fields(state, value, *object.type, object.which, name);
            lua_pushvalue(state, value);
            push_changed_sample(state, object);
        }
    } else if (lua_isboolean(state, value) && !lua_toboolean(state, value) &&
               !lua_isboolean(state, model)) {
        lua_pushlightuserdata(state, nullptr);
    } else if (const auto usual = lua_istable(state, model) ? luaL_len(state, model) : 0;
               usual > 0) {
        need_table();
        const auto count = luaL_len(state, value);
        for (lua_Integer i = 1; i <= count; ++i) {
            lua_geti(state, value, i);
            lua_geti(state, model, (i - 1) % usual + 1);
            if (i > usual && lua_istable(state, -2) && !lua_isstring(state, -1)) {
                give_id(state, lua_gettop(state) - 1, lua_gettop(state), i);
            }
            adapt(state, name + "[" + std::to_string(i) + "]", true);
            lua_seti(state, value, i);
        }
        lua_pushvalue(state, value);
    } else if (entry && lua_istable(state, model)) {
        need_table();
        for (lua_pushnil(state); lua_next(state, value) != 0; lua_pop(state, 1)) {
            lua_pushvalue(state, -2);
            if (lua_rawget(state, model) == LUA_TNIL) {
                raise(state,
                      {.message = name + " has no '" + luaL_tolstring(state, -3, nullptr) + "'"});
            }
            lua_pop(state, 1);
        }
        for (lua_pushnil(state); lua_next(state, model) != 0;) {
            lua_pushvalue(state, -2); // the name, the usual value, the name
            if (lua_rawget(state, value) == LUA_TNIL) {
                lua_pop(state, 1);
            } else {
                lua_insert(state, -2);
                adapt(state, name + "." + lua_tostring(state, -3), false);
                if (lua_islightuserdata(state, -1)) {
                    lua_pop(state, 1);
                    lua_pushnil(state);
                }
            }
            lua_pushvalue(state, -2);
            lua_insert(state, -2);
            lua_rawset(state, value);
        }
        lua_pushvalue(state, value);
    } else {
        if (!lua_isnil(state, model) && lua_type(state, value) != lua_type(state, model)) {
            raise(state, {.message = name + " must be a " + luaL_typename(state, model) + ", got " +
                                     luaL_typename(state, value)});
        }
        lua_pushvalue(state, value);
    }
    lua_replace(state, value);
    lua_settop(state, value);
}

void read_fields(lua_State *state, int table, const Type &type, unsigned which,
                 const std::string &name) {
    for (lua_pushnil(state); lua_next(state, table) != 0;) {
        const int value = lua_gettop(state), key = value - 1;
        // Every module can be missing, also one that does not tell the config.
        if (type.module && lua_isboolean(state, value) && lua_type(state, key) == LUA_TSTRING &&
            lua_tostring(state, key) == std::string_view("available")) {
            lua_settop(state, key);
            continue;
        }
        const auto member = need_member(state, type, key);
        const auto path = name + "." + lua_tostring(state, key);
        lua_pushvalue(state, key);
        lua_pushvalue(state, value);
        if (member.kind != function_mark) {
            type.sample(state, member.number, which + (type.module ? 0 : 1));
            adapt(state, path, false);
        } else if (!type.module || !lua_isfunction(state, value)) {
            raise(state,
                  {.message = path + " is a function, so " +
                              (type.module ? "it needs another one" : "samples cannot change it")});
        }
        lua_rawset(state, table);
        lua_settop(state, key);
    }
}

} // namespace

bool use_samples(Engine &engine, const std::string &text, const std::string &name) {
    engine.add_text(text, name);
    bool worked = false;
    engine.protect({}, [&](lua_State *state) {
        engine.push_file(state, name);
        lua_call(state, 0, 1);
        const int all = lua_gettop(state);
        if (!lua_istable(state, all)) {
            raise(state, {.message = name + " must return a table: return { battery = { percent = "
                                            "5 } }"});
        }
        for (lua_pushnil(state); lua_next(state, all) != 0; lua_pop(state, 1)) {
            const std::string module = luaL_tolstring(state, -2, nullptr);
            lua_pop(state, 1);
            const auto *type = engine.options().modules->find(module);
            if (!type || module != type->name || type->always_real) {
                raise(state, {.message = name + ": there are no samples for '" + module + "'"});
            }
            if (!lua_istable(state, -1)) {
                raise(state, {.message = name + ": " + module + " must be a table"});
            }
            read_fields(state, lua_gettop(state), *type, 0, module);
        }
        lua_pushvalue(state, all);
        lua_rawsetp(state, LUA_REGISTRYINDEX, &own_samples_key);
        worked = true;
    });
    return worked;
}

} // namespace minnow::script
