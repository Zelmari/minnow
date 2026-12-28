#include "script/sandbox.hpp"

#include "base/errand.hpp"
#include "base/fd.hpp"
#include "base/loop.hpp"
#include "base/pack.hpp"
#include "base/short_text.hpp"
#include "script/engine.hpp"
#include "script/suggest.hpp"
#include "script/watchdog.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <sys/stat.h>
#include <unistd.h>

namespace minnow::script {

namespace {

struct Hint {
    ShortText<14> name;
    ShortText<80> text;
};

constexpr std::array hints{
    Hint{"os.exit", "To stop Minnow, call quit() from require(\"minnow\")."},
    Hint{"os.execute", "To run a program, use run or launch from require(\"minnow.process\")."},
    Hint{"os.setlocale", "Minnow always uses the same formats."},
    Hint{"os.tmpname", "Keep values in minnow.state, or files in a folder of your own."},
    Hint{"io.popen", "To read what a program prints, use run from require(\"minnow.process\")."},
    Hint{"io.read", "To read a file, use io.open. A desktop shell has no keyboard input here."},
    Hint{"io.stdin", "A desktop shell has no keyboard input here."},
    Hint{"io.write", "To write a message, use print. To write a file, use io.open."},
    Hint{"io.stdout", "To write a message, use print."},
    Hint{"io.stderr", "To write a message, use print."},
    Hint{"io.tmpfile", "Keep values in minnow.state, or files in a folder of your own."},
    Hint{"string.dump", "Compiled Lua code cannot be loaded."},
    Hint{"math.pow", "Write x ^ y instead."},
    Hint{"table.getn", "Write #t instead."},
    Hint{"dofile", "Use require. It finds files in the config folder."},
    Hint{"loadfile", "Use require. It finds files in the config folder."},
    Hint{"loadstring", "Use load."},
    Hint{"package", "require finds files in the config folder. There is nothing to set up."},
    Hint{"debug", "To write a message, use print."},
    Hint{"collectgarbage", "Minnow does this by itself."},
    Hint{"unpack", "Use table.unpack."},
    Hint{"module", "Return a table at the end of the file, and load it with require."},
    Hint{"setfenv", "Use local variables."},
    Hint{"bit", "Lua has operators for this: & | ~ << >>."},
    Hint{"bit32", "Lua has operators for this: & | ~ << >>."},
    Hint{"jit", "Minnow uses the standard Lua 5.5."},
    Hint{"continue", "Lua has no continue. Use goto, or put the rest in an if."},
    Hint{"null", "Lua's word for no value is nil."},
    Hint{"None", "Lua's word for no value is nil."},
    Hint{"undefined", "Lua's word for no value is nil."},
    Hint{"True", "Write true."},
    Hint{"False", "Write false."},
};

int print(lua_State *state) {
    std::string text;
    const int count = lua_gettop(state);
    for (int i = 1; i <= count; ++i) {
        std::size_t size = 0;
        const char *part = luaL_tolstring(state, i, &size);
        text += i > 1 ? "\t" : "";
        text.append(part, size);
        lua_pop(state, 1);
    }
    Engine::from(state).log(Engine::Level::info, text);
    return 0;
}

// load() without compiled code. The original is an upvalue.
int load_text(lua_State *state) {
    lua_settop(state, std::max(lua_gettop(state), 3));
    lua_pushliteral(state, "t");
    lua_replace(state, 3);
    lua_pushvalue(state, lua_upvalueindex(1));
    lua_insert(state, 1);
    lua_call(state, lua_gettop(state) - 1, LUA_MULTRET);
    return lua_gettop(state);
}

int set_metatable(lua_State *state) {
    if (lua_istable(state, 2)) {
        lua_pushliteral(state, "__gc");
        if (lua_rawget(state, 2) != LUA_TNIL) {
            raise(state,
                  {.message =
                       "__gc is not available: nothing could stop such a function if it hangs"});
        }
        lua_pop(state, 1);
    }
    lua_pushvalue(state, lua_upvalueindex(1));
    lua_insert(state, 1);
    lua_call(state, lua_gettop(state) - 1, 1);
    return 1;
}

// Userdata have functions for the garbage collector there, which it runs
// without hooks.
int get_metatable(lua_State *state) {
    luaL_checkany(state, 1);
    if (lua_isuserdata(state, 1)) {
        if (luaL_getmetafield(state, 1, "__metatable") == LUA_TNIL) {
            lua_pushboolean(state, 0);
        }
        return 1;
    }
    lua_pushvalue(state, lua_upvalueindex(1));
    lua_insert(state, 1);
    lua_call(state, lua_gettop(state) - 1, 1);
    return 1;
}

// xpcall. Lua calls the function for errors while the hook that stops a script
// is still running, and without hooks nothing could stop that function.
int protected_call(lua_State *state) {
    luaL_checktype(state, 2, LUA_TFUNCTION);
    lua_pushvalue(state, 2);
    lua_pushcclosure(
        state,
        [](lua_State *failed) {
            if (watchdog::expired()) {
                return 1; // the message as it is
            }
            lua_pushvalue(failed, lua_upvalueindex(1));
            lua_insert(failed, 1);
            lua_call(failed, lua_gettop(failed) - 1, 1);
            return 1;
        },
        1);
    lua_replace(state, 2);
    lua_pushvalue(state, lua_upvalueindex(1));
    lua_insert(state, 1);
    const auto finish = [](lua_State *done, int, lua_KContext) { return lua_gettop(done); };
    lua_callk(state, lua_gettop(state) - 1, LUA_MULTRET, 0, finish);
    return lua_gettop(state);
}

// Returns the number of results, or -1 with an error on the stack.
int resume(lua_State *state, lua_State *coroutine, int arguments) {
    if (!lua_checkstack(coroutine, arguments)) {
        lua_pushliteral(state, "too many arguments");
        return -1;
    }
    lua_xmove(state, coroutine, arguments);
    int results = 0;
    int status;
    {
        const watchdog::Coroutine guard(coroutine);
        status = lua_resume(coroutine, state, arguments, &results);
    }
    if (status != LUA_OK && status != LUA_YIELD) {
        lua_xmove(coroutine, state, 1);
        return -1;
    }
    if (!lua_checkstack(state, results + 1)) {
        lua_pop(coroutine, results);
        lua_pushliteral(state, "too many results");
        return -1;
    }
    lua_xmove(coroutine, state, results);
    return results;
}

int coroutine_resume(lua_State *state) {
    auto *coroutine = lua_tothread(state, 1);
    luaL_argexpected(state, coroutine, 1, "coroutine");
    const int results = resume(state, coroutine, lua_gettop(state) - 1);
    lua_pushboolean(state, results >= 0);
    lua_insert(state, results >= 0 ? -(results + 1) : -2);
    return results >= 0 ? results + 1 : 2;
}

// Closing a coroutine runs the __close functions of its variables.
int coroutine_close(lua_State *state) {
    auto *coroutine = lua_tothread(state, 1);
    std::optional<watchdog::Coroutine> guard;
    if (coroutine && coroutine != state) {
        guard.emplace(coroutine);
    }
    lua_pushvalue(state, lua_upvalueindex(1));
    lua_insert(state, 1);
    lua_call(state, lua_gettop(state) - 1, LUA_MULTRET);
    return lua_gettop(state);
}

int coroutine_wrap(lua_State *state) {
    luaL_checktype(state, 1, LUA_TFUNCTION);
    auto *coroutine = lua_newthread(state);
    lua_pushvalue(state, 1);
    lua_xmove(state, coroutine, 1);
    lua_pushcclosure(
        state,
        [](lua_State *caller) {
            auto *wrapped = lua_tothread(caller, lua_upvalueindex(1));
            const int results = resume(caller, wrapped, lua_gettop(caller));
            if (results < 0) {
                const int status = lua_status(wrapped);
                if (status != LUA_OK && status != LUA_YIELD) {
                    const watchdog::Coroutine guard(wrapped);
                    lua_closethread(wrapped, caller);
                    lua_pop(caller, 1);
                    lua_xmove(wrapped, caller, 1); // the error, or a later one
                }
                return lua_error(caller);
            }
            return results;
        },
        1);
    return 1;
}

bool writes(const char *mode) {
    return std::strpbrk(mode, "wa+") != nullptr;
}

Error no_answer(const char *path, const Error &error) {
    return {std::string(path) + (error.code == EAGAIN
                                     ? ": its disk takes too long to answer. Try again in a moment"
                                     : ": its drive does not answer"),
            error.code};
}

std::string folder_of(std::string path) {
    while (path.size() > 1 && path.ends_with('/')) {
        path.pop_back();
    }
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? "." : path.substr(0, std::max<std::size_t>(slash, 1));
}

// Whether changing a file, or making it, needs a drive that may not answer. The
// kernel can remember that there is no such file on a drive that is gone.
bool needs_drive(const std::string &path) {
    const auto where = reach(path, false);
    return where == Reach::away ||
           (where == Reach::nothing && reach(folder_of(path)) == Reach::away);
}

// Waits until the drive itself has said something about the file or its folder,
// whatever the kernel remembers. Only for errands.
void wait_for_drive(const std::string &path) {
    struct statx info{};
    if (statx(AT_FDCWD, path.c_str(), AT_SYMLINK_NOFOLLOW | AT_STATX_FORCE_SYNC, STATX_BASIC_STATS,
              &info) != 0) {
        static_cast<void>(statx(AT_FDCWD, folder_of(path).c_str(), AT_STATX_FORCE_SYNC,
                                STATX_BASIC_STATS, &info));
    }
}

// Why io.open and io.lines may not have a file: pipes and devices could block,
// and so could a drive that does not answer. Once a file is open, nothing can
// help any more if its drive goes away.
std::optional<Error> reason_against(const char *path, bool writing = false) {
    const auto regular = [&] {
        struct stat info{};
        return stat(path, &info) != 0 || S_ISREG(info.st_mode);
    };
    std::string found;
    const auto where = reach(path);
    // Where a new file would be, also if a link leads there.
    const auto target = writing && where == Reach::nothing ? destination(path).path : "";
    const bool makes_far = !target.empty() && needs_drive(target);
    if (where != Reach::away && !makes_far) {
        found = regular() ? "" : "no";
    } else if (const auto answer = Errand::ask(makes_far ? target : path, [&] {
                   if (makes_far) {
                       wait_for_drive(target);
                   }
                   if (!regular()) {
                       return "no";
                   }
                   // The drive may remember what the file is, but not what is in it.
                   const Fd file(::open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK));
                   char byte = 0;
                   static_cast<void>(!read(file.get(), &byte, 1));
                   return "";
               })) {
        found = *answer;
    } else {
        return no_answer(path, answer.error());
    }
    return found.empty()
               ? std::nullopt
               : std::optional<Error>({std::string(path) + ": it is not a regular file", EINVAL});
}

// What io and os functions return if something fails.
int push_error(lua_State *state, const Error &error) {
    luaL_pushfail(state);
    lua_pushlstring(state, error.message.data(), error.message.size());
    lua_pushinteger(state, error.code);
    return 3;
}

int open_file(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    const bool writing = writes(luaL_optstring(state, 2, "r"));
    if (const auto reason = reason_against(path, writing)) {
        return push_error(state, *reason);
    }
    if (Engine::from(state).simulated() && writing) {
        lua_pushliteral(state, "/dev/null");
        lua_replace(state, 1);
    }
    lua_pushvalue(state, lua_upvalueindex(1));
    lua_insert(state, 1);
    lua_call(state, lua_gettop(state) - 1, LUA_MULTRET);
    return lua_gettop(state);
}

int read_lines(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    if (const auto reason = reason_against(path)) {
        raise(state, {.message = reason->message});
    }
    lua_pushvalue(state, lua_upvalueindex(1));
    lua_insert(state, 1);
    lua_call(state, lua_gettop(state) - 1, LUA_MULTRET);
    return lua_gettop(state);
}

// Renames a file, or removes it if there is no new name.
int change_file(lua_State *state, const char *path, const char *new_path) {
    // They do nothing while a config is only checked.
    if (Engine::from(state).simulated()) {
        lua_pushboolean(state, 1);
        return 1;
    }
    const auto change = [&] {
        const int result = new_path ? std::rename(path, new_path) : std::remove(path);
        return result == 0 ? 0 : errno;
    };
    const char *away = nullptr;
    for (const char *name : {path, new_path}) {
        // A link itself is changed, and not what it leads to.
        if (!name || !needs_drive(name)) {
            continue;
        }
        away = name;
        // If this fails, nothing has been changed, and nothing will be later, when
        // there may be another file with that name.
        const auto answer = Errand::ask(name, [&] {
            wait_for_drive(name);
            return "";
        });
        if (!answer) {
            return push_error(state, no_answer(name, answer.error()));
        }
    }
    int error = 0;
    if (!away) {
        error = change();
    } else if (const auto done = Errand::ask(away, [&] { return Packer().add(change()).take(); })) {
        error = Unpacker(*done).number<int>();
    } else {
        auto problem = no_answer(away, done.error());
        problem.message += ". It has begun and may still happen";
        return push_error(state, problem);
    }
    errno = error;
    return luaL_fileresult(state, error == 0, new_path ? nullptr : path);
}

int remove_file(lua_State *state) {
    return change_file(state, luaL_checkstring(state, 1), nullptr);
}

int rename_file(lua_State *state) {
    const char *path = luaL_checkstring(state, 1);
    return change_file(state, path, luaL_checkstring(state, 2));
}

// os.date and os.time without a given time. In a function that runs again when
// something changes they would show an old time forever. Elsewhere they get the exact
// time: Lua's own lags behind, and at a full minute it would be the one before.
int read_clock(lua_State *state, int time_argument, const char *message) {
    if (lua_isnoneornil(state, time_argument)) {
        if (Reactor::current()) {
            raise(state, {.message = message});
        }
        if (time_argument == 1) {
            lua_pushinteger(state, wall_time());
            return 1;
        }
        lua_settop(state, time_argument - 1);
        lua_pushinteger(state, wall_time());
    }
    lua_pushvalue(state, lua_upvalueindex(1));
    lua_insert(state, 1);
    lua_call(state, lua_gettop(state) - 1, LUA_MULTRET);
    return lua_gettop(state);
}

int read_date(lua_State *state) {
    return read_clock(state, 2,
                      "os.date does not update what is shown. Use time.format from "
                      "require(\"minnow.time\")");
}

int read_time(lua_State *state) {
    return read_clock(state, 1,
                      "os.time does not update what is shown. Use the fields of "
                      "require(\"minnow.time\")");
}

// For names a library does not have. Its name is an upvalue.
int missing_function(lua_State *state) {
    const auto library = std::string(lua_tostring(state, lua_upvalueindex(1)));
    if (lua_type(state, 2) != LUA_TSTRING) {
        return 0;
    }
    const std::string name = lua_tostring(state, 2);
    const auto full = library + "." + name;
    if (const auto hint = Sandbox::hint(full); !hint.empty()) {
        raise(state, {.message = full + " is not available. " + std::string(hint), .word = name});
    }
    Suggestion suggestion(name);
    for (lua_pushnil(state); lua_next(state, 1) != 0; lua_pop(state, 1)) {
        if (lua_type(state, -2) == LUA_TSTRING) {
            suggestion.consider(lua_tostring(state, -2));
        }
    }
    raise(state, {.message = "there is no '" + full + "'." + suggestion.question(),
                  .word = name,
                  .suggestion = std::string(suggestion.best())});
}

struct Replacement {
    const char *name;
    lua_CFunction function; // null: remove it
};

void open_library(lua_State *state, const char *name, lua_CFunction open,
                  std::initializer_list<Replacement> replacements) {
    luaL_requiref(state, name, open, 1);
    for (const auto &[key, function] : replacements) {
        if (function) {
            lua_getfield(state, -1, key);
            lua_pushcclosure(state, function, 1);
        } else {
            lua_pushnil(state);
        }
        lua_setfield(state, -2, key);
    }
    if (std::string_view(name) != LUA_GNAME) {
        lua_createtable(state, 0, 1);
        lua_pushstring(state, name);
        lua_pushcclosure(state, missing_function, 1);
        lua_setfield(state, -2, "__index");
        lua_setmetatable(state, -2);
    }
    lua_pop(state, 1);
}

} // namespace

std::string Sandbox::open(lua_State *state) {
    open_library(state, LUA_GNAME, luaopen_base,
                 {{"print", print},
                  {"load", load_text},
                  {"getmetatable", get_metatable},
                  {"setmetatable", set_metatable},
                  {"xpcall", protected_call},
                  {"dofile", nullptr},
                  {"loadfile", nullptr},
                  {"collectgarbage", nullptr},
                  {"warn", nullptr}});
    open_library(
        state, LUA_COLIBNAME, luaopen_coroutine,
        {{"close", coroutine_close}, {"resume", coroutine_resume}, {"wrap", coroutine_wrap}});
    open_library(state, LUA_TABLIBNAME, luaopen_table, {});
    open_library(state, LUA_STRLIBNAME, luaopen_string, {{"dump", nullptr}});
    open_library(state, LUA_MATHLIBNAME, luaopen_math, {});
    open_library(state, LUA_UTF8LIBNAME, luaopen_utf8, {});
    open_library(state, LUA_OSLIBNAME, luaopen_os,
                 {{"date", read_date},
                  {"time", read_time},
                  {"remove", remove_file},
                  {"rename", rename_file},
                  {"execute", nullptr},
                  {"exit", nullptr},
                  {"setlocale", nullptr},
                  {"tmpname", nullptr}});
    luaL_requiref(state, LUA_IOLIBNAME, luaopen_io, 1);
    lua_pop(state, 1);
    open_library(state, LUA_IOLIBNAME, luaopen_io,
                 {{"open", open_file},
                  {"lines", read_lines},
                  {"close", nullptr},
                  {"flush", nullptr},
                  {"input", nullptr},
                  {"output", nullptr},
                  {"popen", nullptr},
                  {"read", nullptr},
                  {"tmpfile", nullptr},
                  {"write", nullptr},
                  {"stdin", nullptr},
                  {"stdout", nullptr},
                  {"stderr", nullptr}});
    // luaL_requiref keeps a second list of libraries, which nothing reads here.
    lua_pushnil(state);
    lua_setfield(state, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);

    std::string names(globals());
    std::ranges::replace(names, '|', ',');
    return names;
}

std::string_view Sandbox::globals() noexcept {
    return "_G|_VERSION|assert|coroutine|error|getmetatable|io|ipairs|load|math|next|os|pairs|"
           "pcall|print|rawequal|rawget|rawlen|rawset|require|select|setmetatable|string|table|"
           "tonumber|tostring|type|utf8|xpcall";
}

std::string_view Sandbox::hint(std::string_view name) noexcept {
    const auto found =
        std::ranges::find_if(hints, [&](const Hint &hint) { return hint.name == name; });
    return found == hints.end() ? std::string_view{} : found->text;
}

} // namespace minnow::script
