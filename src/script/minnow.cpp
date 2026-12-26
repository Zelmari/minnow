// The functions of the module "minnow", see api/minnow.toml, and require().

#include "api/minnow.hpp"
#include "script/binding.hpp"
#include "script/state.hpp"
#include "script/suggest.hpp"
#include "script/types.hpp"

#include <algorithm>
#include <array>
#include <new>
#include <tuple>

namespace minnow::script {

namespace {

constexpr char loaded_key = 0, computed_key = 0;

// ------------------------------------------------------------------- computed

class LuaComputed final : public Computed {
  public:
    LuaComputed(Engine &engine, lua_State *state) : engine_(engine) {
        std::tie(file_, line_) = engine.place(state);
        lua_pushvalue(state, 1);
        function_ = Reference(state);
        lua_pushnil(state);
        value_ = Reference(state);
    }
    ~LuaComputed() override {
        function_.release(engine_.state());
        value_.release(engine_.state());
        self_.release(engine_.state());
    }

    // Called by the function that a config has. The value ends up on the stack.
    void get(lua_State *state) {
        if (engine_.simulated()) {
            engine_.note_read("computed " + std::to_string(file_) + ":" + std::to_string(line_));
        }
        if (!refresh()) {
            raise(state, {.message = "this computed value needs itself"});
        }
        if (!self_) {
            // While it has readers it must hear about changes, even if the
            // config has no way to call it any more.
            lua_pushvalue(state, lua_upvalueindex(1));
            self_ = Reference(state);
        }
        if (failed_) {
            raise(state, {.message = "a computed value failed", .silent = true});
        }
        value_.push(state);
    }

  private:
    bool compute() override {
        const Engine::ReadOnly read_only(engine_);
        auto *state = engine_.state();
        lua_checkstack(state, 4);
        function_.push(state);
        failed_ = !engine_.call(
            0, 1, {.role = "minnow.computed", .file = file_, .line = line_, .repeats = true});
        if (failed_) {
            lua_pushnil(state);
        }
        value_.push(state);
        const bool same = !failed_ && lua_rawequal(state, -1, -2) != 0;
        lua_pop(state, 1);
        value_.replace(state);
        return !same;
    }
    void stop() noexcept override {
        Computed::stop();
        self_.release(engine_.state());
    }

    Engine &engine_;
    Reference function_, value_, self_;
    std::uint16_t file_ = 0;
    std::uint32_t line_ = 0;
    bool failed_ = false;
};

// ---------------------------------------------------------------------- watch

class Watch final : public Effect {
  public:
    // Takes the functions at 1 and 2 of the stack.
    Watch(Engine &engine, lua_State *state)
        : Effect(Phase::watch), engine_(engine), scope_(engine.scope()) {
        std::tie(file_, line_) = engine.place(state);
        lua_pushvalue(state, 1);
        read_ = Reference(state);
        if (!lua_isnoneornil(state, 2)) {
            lua_pushvalue(state, 2);
            react_ = Reference(state);
            lua_pushnil(state);
            value_ = Reference(state);
        }
    }
    ~Watch() override {
        read_.release(engine_.state());
        react_.release(engine_.state());
        value_.release(engine_.state());
    }

  private:
    Origin origin() const {
        return {.role = "minnow.watch", .file = file_, .line = line_, .repeats = true};
    }

    void run() override {
        auto *state = engine_.state();
        lua_checkstack(state, 6);
        const Engine::InScope scope(engine_, scope_);
        read_.push(state);
        if (!react_) {
            engine_.call(0, 0, origin());
            return;
        }
        {
            const Engine::ReadOnly read_only(engine_);
            if (!engine_.call(0, 1, origin())) {
                return;
            }
        }
        // For a list from minnow.state, any change in it counts.
        const bool list = state::is_state(state, -1);
        if (list) {
            lua_pushcfunction(state, [](lua_State *from) {
                state::push_contents(from, 1);
                return 0;
            });
            lua_pushvalue(state, -2);
            if (!engine_.call(1, 0, origin())) {
                lua_pop(state, 1);
                return;
            }
        }
        value_.push(state);
        const bool same = !list && lua_rawequal(state, -1, -2) != 0;
        if (std::exchange(first_, false) || same) {
            lua_pop(state, 1);
            value_.replace(state);
            return;
        }
        lua_pushvalue(state, -2);
        value_.replace(state);
        const Untracked untracked;
        react_.push(state);
        lua_insert(state, -3);
        engine_.call(2, 0, origin());
    }

    void endless() noexcept override {
        engine_.report({.file = std::string(engine_.file_name(file_)),
                        .line = static_cast<int>(line_),
                        .message =
                            "this minnow.watch changes a value that it reads itself, directly "
                            "or through another one, so it would never end",
                        .suggestion = {},
                        .trace = {}});
    }

    Engine &engine_;
    Scope &scope_;
    Reference read_, react_, value_;
    std::uint16_t file_ = 0;
    std::uint32_t line_ = 0;
    bool first_ = true;
};

// --------------------------------------------------------------------- timers

// Lives until its scope goes away. The config has a handle.
class LuaTimer final : public Owned, public api::Timer {
  public:
    LuaTimer(Engine &engine, lua_State *state, double seconds, bool repeat)
        : engine_(engine), scope_(engine.scope()), timer_(engine.loop(), [this] { ring(); }),
          repeat_(repeat) {
        std::tie(file_, line_) = engine.place(state);
        // More than a year makes no sense and would not fit.
        length_ =
            std::chrono::duration_cast<Loop::Duration>(std::chrono::duration<double>(seconds));
        lua_pushvalue(state, 2);
        function_ = Reference(state);
        start();
    }
    ~LuaTimer() override { function_.release(engine_.state()); }

    bool running() override { return timer_.running() || paused_; }
    void stop() override {
        paused_ = false;
        timer_.stop();
        changed(running_field);
    }
    void restart() override {
        start();
        changed(running_field);
    }

  private:
    void start() {
        auto length = length_;
        chain_ = length < shortest_repeat ? chain + 1 : 0;
        if (chain_ > longest_chain) {
            length = shortest_repeat;
        }
        // Being a little late lets timers share a wakeup.
        timer_.start(length, std::min<Loop::Duration>(length / 20, std::chrono::seconds(1)));
    }
    void ring() {
        chain = std::max(chain, chain_);
        if (repeat_) {
            start();
        } else {
            changed(running_field);
        }
        const auto holding = std::exchange(ringing_, true);
        auto *state = engine_.state();
        const Untracked untracked;
        const Engine::InScope scope(engine_, engine_.config_scope());
        lua_checkstack(state, 4);
        function_.push(state);
        engine_.call(0, 0,
                     {.role = repeat_ ? "minnow.every" : "minnow.after",
                      .file = file_,
                      .line = line_,
                      .repeats = repeat_});
        ringing_ = holding;
        // Later, because what watches the values that the function changed runs
        // before that and belongs to the chain.
        engine_.loop().defer([number = ++rings] {
            if (number == rings) {
                chain = 0;
            }
        });
        if (!held()) {
            let_go();
        }
    }
    // Nobody can start it again, so it may go once it has run.
    void let_go() noexcept override {
        if (!running() && !ringing_ && !retired_) {
            scope_.remove(*this);
        }
    }
    void pause() noexcept override {
        paused_ = timer_.running();
        timer_.stop();
    }
    void resume() override {
        if (std::exchange(paused_, false)) {
            start();
        }
    }
    void retire() noexcept override {
        paused_ = false;
        retired_ = true;
        timer_.stop();
    }

    // Short timers that start each other would keep the processor busy.
    static constexpr auto shortest_repeat = std::chrono::milliseconds(100);
    static constexpr int longest_chain = 10;
    static inline int chain = 0; // that the running code belongs to
    static inline unsigned rings = 0;

    Engine &engine_;
    Scope &scope_;
    Loop::Timer timer_;
    Loop::Duration length_{};
    Reference function_;
    std::uint32_t line_ = 0;
    int chain_ = 0;
    std::uint16_t file_ = 0;
    bool repeat_, paused_ = false, ringing_ = false, retired_ = false;
};

// Remembers a callback without arguments, to try it while checking a config.
void rehearse(lua_State *state, int index, std::string_view role) {
    Engine::from(state).rehearse([callback = std::make_shared<Callback>(state, index, role)] {
        callback->call([](lua_State *) { return 0; });
    });
}

int add_timer(lua_State *state, bool repeat) {
    check_count(state, 2);
    const double seconds = number_argument(
        state, 1, {.name = "seconds", .low = repeat ? 0.1 : 0, .high = 31536000}, false);
    if (!lua_isfunction(state, 2)) {
        wrong_type(state, 2, {.name = "run"}, "a function");
    }
    auto &engine = Engine::from(state);
    engine.check_may_change(state);
    auto &timer = engine.scope().add<LuaTimer>(engine, state, seconds, repeat);
    if (engine.simulated()) {
        timer.stop();
        rehearse(state, 2, repeat ? "minnow.every" : "minnow.after");
    }
    push_object(state, Timer_type, &timer);
    return 1;
}

} // namespace

// ------------------------------------------------------------------ functions

namespace custom {

int minnow_state(lua_State *state) {
    check_count(state, 1);
    if (!lua_istable(state, 1)) {
        raise(state, {.message = "minnow.state needs a table with values, such as "
                                 "minnow.state { open = false }"});
    }
    if (!state::is_state(state, 1) && luaL_getmetafield(state, 1, "__index") != LUA_TNIL) {
        raise(state, {.message = "minnow.state needs a plain table, not one with a metatable"});
    }
    state::convert(state, 1);
    lua_settop(state, 1);
    return 1;
}

int minnow_computed(lua_State *state) {
    check_count(state, 1);
    if (!lua_isfunction(state, 1)) {
        wrong_type(state, 1, {.name = "work_out"}, "a function");
    }
    auto &engine = Engine::from(state);
    // First what can fail, because only the metatable destroys it.
    if (lua_rawgetp(state, LUA_REGISTRYINDEX, &computed_key) == LUA_TNIL) {
        lua_pop(state, 1);
        lua_createtable(state, 0, 1);
        lua_pushcfunction(state, [](lua_State *from) {
            static_cast<LuaComputed *>(lua_touserdata(from, 1))->~LuaComputed();
            return 0;
        });
        lua_setfield(state, -2, "__gc");
        lua_pushvalue(state, -1);
        lua_rawsetp(state, LUA_REGISTRYINDEX, &computed_key);
    }
    auto *memory = lua_newuserdatauv(state, sizeof(LuaComputed), 0);
    lua_insert(state, -2);
    new (memory) LuaComputed(engine, state);
    lua_setmetatable(state, -2);
    lua_pushcclosure(
        state,
        [](lua_State *from) {
            static_cast<LuaComputed *>(lua_touserdata(from, lua_upvalueindex(1)))->get(from);
            return 1;
        },
        1);
    return 1;
}

int minnow_watch(lua_State *state) {
    check_count(state, 2);
    if (!lua_isfunction(state, 1)) {
        wrong_type(state, 1, {.name = "read"}, "a function that returns the value to watch");
    }
    if (!lua_isnoneornil(state, 2) && !lua_isfunction(state, 2)) {
        wrong_type(state, 2, {.name = "react"}, "a function");
    }
    auto &engine = Engine::from(state);
    engine.check_may_change(state);
    lua_settop(state, 2);
    engine.scope().add<Watch>(engine, state);
    if (engine.simulated() && !lua_isnil(state, 2)) {
        // Tries it with the value there is now.
        engine.rehearse([read = std::make_shared<Callback>(state, 1, "minnow.watch"),
                         react = std::make_shared<Callback>(state, 2, "minnow.watch")] {
            react->call([&](lua_State *to) {
                read->push(to);
                lua_call(to, 0, 1);
                lua_pushvalue(to, -1);
                return 2;
            });
        });
    }
    return 0;
}

int minnow_after(lua_State *state) {
    return add_timer(state, false);
}

int minnow_every(lua_State *state) {
    return add_timer(state, true);
}

int minnow_command(lua_State *state) {
    check_count(state, 2);
    const auto name = argument<std::string>(state, 1, {.name = "name"});
    if (!lua_isfunction(state, 2)) {
        wrong_type(state, 2, {.name = "run"}, "a function");
    }
    const bool valid = !name.empty() && std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '-' || c == '_';
    });
    if (!valid) {
        raise(state,
              {.message = "the name of a command can have letters, digits, '-' and '_', got '" +
                          name + "'"});
    }
    auto &engine = Engine::from(state);
    if (!engine.add_command(name, state)) {
        raise(state, {.message = "there is already a command called '" + name + "'"});
    }
    if (engine.simulated()) {
        rehearse(state, 2, "minnow.command");
    }
    return 0;
}

int minnow_log(lua_State *state) {
    check_count(state, 2);
    const auto level =
        lua_isnoneornil(state, 2)
            ? 0U
            : choice_argument(state, 2, {.name = "level"}, "log level", "info|warning|error");
    constexpr std::array levels{Engine::Level::info, Engine::Level::warning, Engine::Level::error};
    std::size_t size = 0;
    const char *text = luaL_tolstring(state, 1, &size);
    Engine::from(state).log(levels[level], {text, size});
    return 0;
}

int minnow_reload(lua_State *state) {
    const auto &engine = Engine::from(state);
    if (!engine.simulated() && engine.options().reload) {
        engine.options().reload();
    }
    return 0;
}

int minnow_quit(lua_State *state) {
    const auto &engine = Engine::from(state);
    if (!engine.simulated() && engine.options().quit) {
        engine.options().quit();
    }
    return 0;
}

} // namespace custom

// -------------------------------------------------------------------- require

namespace {

int require(lua_State *state) {
    auto &engine = Engine::from(state);
    const auto name = argument<std::string>(state, 1, {.name = "name"});
    if (name == "minnow" || name.starts_with("minnow.")) {
        const auto *modules = engine.options().modules;
        const auto *type = modules ? modules->find(name) : nullptr;
        if (!type || name != type->module) {
            Suggestion suggestion(name);
            const auto names = modules ? modules->names() : std::string{};
            suggestion.consider_all(names);
            raise(state, {.message = "there is no module '" + name + "'." + suggestion.question(),
                          .suggestion = std::string(suggestion.best())});
        }
        modules->required(*type);
        push_module(state, *type);
        return 1;
    }

    auto path = name;
    std::ranges::replace(path, '.', '/');
    const bool valid = !path.empty() && path.front() != '/' && path.back() != '/' &&
                       path.find("//") == std::string::npos && path.find('\0') == std::string::npos;
    if (!valid) {
        raise(state, {.message = "'" + name +
                                 "' is not a name for require. Write \"bar\" for bar.lua, "
                                 "or \"widgets.clock\" for widgets/clock.lua"});
    }
    if (lua_rawgetp(state, LUA_REGISTRYINDEX, &loaded_key) == LUA_TNIL) {
        lua_newtable(state);
        lua_pushvalue(state, -1);
        lua_rawsetp(state, LUA_REGISTRYINDEX, &loaded_key);
    }
    const int loaded = lua_gettop(state);
    if (lua_getfield(state, loaded, path.c_str()) == LUA_TLIGHTUSERDATA) {
        raise(state, {.message = "'" + name +
                                 "' is still being loaded: two files require each other. "
                                 "Move what both need into a third file"});
    }
    if (!lua_isnil(state, -1)) {
        return 1;
    }
    auto file = path + ".lua";
    if (!engine.has_file(file) && engine.has_file(path + "/init.lua")) {
        file = path + "/init.lua";
    }
    lua_pushlightuserdata(state, nullptr);
    lua_setfield(state, loaded, path.c_str());
    const auto forget = [&] {
        lua_pushnil(state);
        lua_setfield(state, loaded, path.c_str());
    };
    if (!engine.has_file(file)) {
        forget();
        std::string hint;
        if (const auto *type =
                engine.options().modules ? engine.options().modules->find(name) : nullptr) {
            hint = std::string(". Did you mean require(\"") + type->module + "\")?";
        }
        raise(state, {.message = "there is no file " + file + " in the config folder" + hint});
    }
    // An error in the other file goes on as it is, after forgetting the file.
    lua_pushcfunction(state, Engine::handle_error);
    lua_pushcfunction(state, [](lua_State *from) {
        Engine::from(from).push_file(from, lua_tostring(from, 1));
        lua_call(from, 0, 1);
        return 1;
    });
    lua_pushstring(state, file.c_str());
    if (lua_pcall(state, 1, 1, -3) != LUA_OK) {
        forget();
        return lua_error(state);
    }
    if (lua_isnil(state, -1)) {
        lua_pushboolean(state, 1);
        lua_replace(state, -2);
    }
    lua_pushvalue(state, -1);
    lua_setfield(state, loaded, path.c_str());
    return 1;
}

} // namespace

void open_require(lua_State *state) {
    lua_pushcfunction(state, require);
    lua_setglobal(state, "require");
}

} // namespace minnow::script
