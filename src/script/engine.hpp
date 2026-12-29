#pragma once

#include "base/error.hpp"
#include "base/object.hpp"
#include "base/reactive.hpp"
#include "script/problem.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <lua.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace minnow::ui {
class Context;
}

namespace minnow::script {

class Elements;
class Modules;
class WindowHost;
struct Type;

// Where a function came from, for error messages. Costs nothing until needed.
struct Origin {
    std::string_view role = {};    // "on_click", or "text"
    std::string_view element = {}; // "ui.button"
    std::uint16_t file = 0;        // a number from Engine::file_number()
    std::uint32_t line = 0;
    bool repeats = false; // runs by itself, so the same problem is only reported once
    bool event = false;   // can come very often, so the same problem waits a while
    std::string text(const class Engine &engine) const;
};

// Throws a Lua error at the line of the config that called the binding.
struct Fault {
    std::string message;
    std::string word = {};       // what to point at
    std::string suggestion = {}; // the word to use instead
    std::string call = {};       // whose option the word is: "text" for ui.text { ... }
    bool silent = false;         // the cause has been reported already
};
[[noreturn]] void raise(lua_State *state, Fault fault);

// Keeps a Lua value alive until it is released.
class Reference {
  public:
    Reference() noexcept = default;
    // Takes the value on top of the stack.
    explicit Reference(lua_State *state) {
        hide_nil(state);
        number_ = luaL_ref(state, LUA_REGISTRYINDEX);
    }
    void push(lua_State *state) const {
        if (lua_rawgeti(state, LUA_REGISTRYINDEX, number_) == LUA_TLIGHTUSERDATA) {
            lua_pop(state, 1);
            lua_pushnil(state);
        }
    }
    // Takes the value on top of the stack instead of the one before.
    void replace(lua_State *state) const {
        hide_nil(state);
        lua_rawseti(state, LUA_REGISTRYINDEX, number_);
    }
    // Small on purpose, so the owner passes the state and must call this.
    void release(lua_State *state) noexcept {
        luaL_unref(state, LUA_REGISTRYINDEX, std::exchange(number_, LUA_NOREF));
    }
    explicit operator bool() const noexcept { return number_ >= 0; }

  private:
    // Lua would take an entry with nil for a free one.
    static void hide_nil(lua_State *state) {
        if (lua_isnil(state, -1)) {
            lua_pop(state, 1);
            lua_pushlightuserdata(state, nullptr);
        }
    }
    int number_ = LUA_NOREF;
};

// One Lua state with a config in it. A reload makes a new one. Lua is built as
// C++, so an error in a binding runs destructors on its way out: bindings can
// use strings and vectors freely.
class Engine {
  public:
    enum class Level : std::uint8_t { error, warning, info };
    struct Options {
        // Where require() looks. Nothing outside of it is loaded.
        std::string folder = {};
        // What require("minnow...") finds. It must be there and outlive the engine.
        Modules *modules = nullptr;
        // What elements are made with, and who shows windows. Without them, a
        // config with windows only gets an error.
        ui::Context *elements = nullptr;
        WindowHost *windows = nullptr;
        // Shows sample values instead of real ones and does nothing that has an
        // effect outside of Minnow. For checking and drawing a config.
        bool simulate = false;
        // Besides, tries every handler and both sides of each condition, to find
        // their mistakes. This changes the state of the config as if somebody had
        // used everything, so what it shows then means nothing.
        bool rehearse = false;
        // Which sample values are nil or empty, to find what a config forgets.
        enum class Missing : std::uint8_t {
            nothing,
            modules, // there is no battery, no network and no window
            details, // there are windows, but they have no icon and so on
        } missing = Missing::nothing;
        // The config is about to read this file from its folder. Whoever starts to
        // watch the file now misses no change.
        std::function<void(const std::string &name)> reading = {};
        // Everything the config does wrong ends up here, and nothing is thrown.
        std::function<void(const Problem &)> problem = {};
        // How long the same problem of a handler is not reported again.
        std::chrono::milliseconds same_problem = std::chrono::seconds(5);
        // What print() and minnow.log() write.
        std::function<void(Level, std::string_view)> log = {};
        // What minnow.reload() and minnow.quit() do. They run inside Lua, so they
        // must only plan it.
        std::function<void()> reload = {};
        std::function<void()> quit = {};
        std::size_t memory_limit = std::size_t{64} << 20;
        // Of processor time. Lua is stopped after one to two times this long.
        std::chrono::milliseconds time_limit{500};
    };

    static Result<std::unique_ptr<Engine>> create(Options options);
    ~Engine();
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;
    static Engine &from(lua_State *state) noexcept {
        return **static_cast<Engine **>(lua_getextraspace(state));
    }

    // Runs a file from the config folder. False: it reported a problem.
    bool run_file(const std::string &name);
    // The same for a text, which gets a file name for messages.
    bool run_text(std::string_view text, const std::string &name);
    // Lets require() find a text as if it was a file.
    void add_text(std::string_view text, const std::string &name);

    // Calls the function under its arguments, like lua_pcall. Problems are
    // reported, and then nothing is on the stack. Returns whether it worked.
    // Bindings that run a callback use this, so one broken callback stops
    // nothing else.
    bool call(int arguments, int results, const Origin &origin);
    // The message handler it uses, which remembers where an error came from.
    static int handle_error(lua_State *state);
    // The same for C++ code that uses Lua without having been called by it.
    bool protect(const Origin &origin, const std::function<void(lua_State *)> &work);
    // Runs C++ code that may raise an error, and returns the error instead of
    // reporting it.
    std::optional<Fault> attempt(const std::function<void(lua_State *)> &work);

    lua_State *state() const noexcept { return state_; }
    // Null if there are no windows.
    Elements *elements() const noexcept { return elements_.get(); }
    bool simulated() const noexcept { return options_.simulate; }
    bool rehearses() const noexcept { return options_.rehearse; }
    const Options &options() const noexcept { return options_; }

    // Effects and timers that the running code creates belong to this scope:
    // that of the element being built, or that of the whole config.
    Scope &scope() noexcept { return *scope_; }
    class InScope {
      public:
        InScope(Engine &engine, Scope &scope) noexcept
            : engine_(engine), previous_(std::exchange(engine.scope_, &scope)) {}
        ~InScope() { engine_.scope_ = previous_; }
        InScope(const InScope &) = delete;
        InScope &operator=(const InScope &) = delete;

      private:
        Engine &engine_;
        Scope *previous_;
    };
    Scope &config_scope() noexcept { return config_scope_; }
    Loop &loop() const noexcept;

    void report(Problem problem);
    // The same, unless this problem was reported before. For code that repeats by itself.
    void report_once(Problem problem);
    // Reports a mistake that need not stop anything, such as an unknown option.
    void complain(const Origin &origin, Fault fault,
                  Problem::Severity severity = Problem::Severity::error);
    // While checking a config, some of it is tried although it would not run
    // now. Then only mistakes in the use of Minnow count, but not that something
    // is nil.
    class Doubt {
      public:
        explicit Doubt(Engine &engine) noexcept
            : engine_(engine), previous_(std::exchange(engine.doubt_, true)) {}
        ~Doubt() { engine_.doubt_ = previous_; }
        Doubt(const Doubt &) = delete;
        Doubt &operator=(const Doubt &) = delete;

      private:
        Engine &engine_;
        bool previous_;
    };
    void log(Level level, std::string_view text) const;

    // What the config added with minnow.command().
    Result<std::string> run_command(std::string_view name,
                                    const std::vector<std::string> &arguments);
    std::vector<std::string> command_names() const;
    // Takes the function at 2 of the stack. False: the name is taken.
    bool add_command(const std::string &name, lua_State *state);

    // While checking a config: warns if a value is read where it does not stay
    // up to date, or where a change makes a whole window again.
    void check_read(lua_State *state, const std::string &name, bool from_module);
    // The function for the content of a window is running.
    class MakesContent {
      public:
        explicit MakesContent(Engine &engine) noexcept
            : engine_(engine), previous_(std::exchange(engine.maker_, Reactor::current())) {}
        ~MakesContent() { engine_.maker_ = previous_; }
        MakesContent(const MakesContent &) = delete;
        MakesContent &operator=(const MakesContent &) = delete;

      private:
        Engine &engine_;
        const Effect *previous_;
    };
    // The last sample value that was left out, see Options::missing.
    void left_out(std::string name) { left_out_ = std::move(name); }

    // Files that were loaded, so that an element can remember its place in a
    // few bytes. Number 0 is no file.
    std::uint16_t file_number(std::string_view name);
    bool has_file(const std::string &name) const;
    // Pushes a file as a function, or raises an error.
    void push_file(lua_State *state, const std::string &name);
    std::string_view file_name(std::uint16_t number) const noexcept;
    // "bar.lua:12"
    std::string place_name(std::uint16_t file, std::uint32_t line) const;
    const std::vector<std::string> &files() const noexcept { return files_; }
    // The place in the config that is calling a binding right now.
    std::pair<std::uint16_t, std::uint32_t> place(lua_State *state);
    // Where the function on top of the stack was written.
    std::pair<std::uint16_t, std::uint32_t> place_of_function(lua_State *state);

    // The config has set a field that has a default.
    void remember_setting(const Type &type, unsigned member, Source &source);
    // After a reload: what the previous config has set, and this one has not,
    // goes back to its default. Call it while both are there.
    void reset_settings_of(const Engine &previous) const;

    // Property functions may only read, because they run at any time and as
    // often as needed. Raises an error if one is running.
    void check_may_change(lua_State *state) const;
    class ReadOnly {
      public:
        explicit ReadOnly(Engine &engine) noexcept
            : engine_(engine), previous_(std::exchange(engine.read_only_, true)) {}
        ~ReadOnly() { engine_.read_only_ = previous_; }
        ReadOnly(const ReadOnly &) = delete;
        ReadOnly &operator=(const ReadOnly &) = delete;

      private:
        Engine &engine_;
        bool previous_;
    };

    // Remembers a callback, to try it out after loading. See Options::rehearse.
    void rehearse(std::function<void()> callback) {
        if (options_.rehearse) {
            rehearsals_.push_back(std::move(callback));
        }
    }
    std::vector<std::function<void()>> take_rehearsals() { return std::exchange(rehearsals_, {}); }
    // Runs those that were remembered after there were this many.
    void rehearse_since(std::size_t count);
    std::size_t rehearsal_count() const noexcept { return rehearsals_.size(); }

    // Points to this, and to null once it is gone.
    std::shared_ptr<Engine *> self();

    std::size_t memory() const noexcept { return memory_; }
    // Frees what loading left behind.
    void collect_garbage();

  private:
    friend void raise(lua_State *state, Fault fault);
    explicit Engine(Options options) noexcept;

    static void *allocate(void *engine, void *block, std::size_t old_size,
                          std::size_t new_size) noexcept;
    void finish(int status, const Origin &origin, std::string message);
    bool is_new(const Problem &problem);
    bool was_recent(const Problem &problem);
    // A file of the config.
    Result<std::string> read(const std::string &name) const;
    bool run(std::string_view text, const std::string &name);
    // Leaves the function or an error on the stack. An empty error has been
    // reported already.
    int load(lua_State *state, std::string_view text, const std::string &name);
    std::string source(const std::string &file) const;
    void explain(Problem &problem, std::string_view source) const;

    Options options_;
    lua_State *state_ = nullptr;
    std::size_t memory_ = 0;
    Scope config_scope_;
    Scope *scope_ = &config_scope_;
    std::vector<std::string> files_{""};
    std::string globals_; // a declaration that goes before every file
    std::vector<std::pair<std::string, std::string>> texts_; // from run_text()
    // The error being thrown. Its message is what Lua code can see of it.
    std::unique_ptr<Fault> fault_;
    std::string traced_message_, last_message_;
    std::string syntax_message_; // of the last file that is no Lua, for require
    std::vector<std::string> trace_;
    struct Command {
        std::string name;
        Reference function;
        std::uint16_t file;
        std::uint32_t line;
    };
    std::vector<Command> commands_;
    struct Setting {
        const Type *type;
        unsigned member;
        Source *module;
        // Instead of a module. It may be gone.
        Object::Handle object;
        Source *source() const noexcept { return module ? module : object.get(); }
    };
    Setting *find_setting(const Type &type, unsigned member, const Source &source) const noexcept;
    std::vector<std::unique_ptr<Setting>> settings_;
    std::vector<std::function<void()>> rehearsals_;
    std::shared_ptr<Engine *> self_;
    std::vector<std::size_t> reported_; // hashes of problems from code that repeats
    struct Recent {
        std::size_t hash;
        std::chrono::steady_clock::time_point time;
    };
    std::vector<Recent> recent_; // problems of handlers
    int calls_ = 0;              // how many call() are running
    bool read_only_ = false;
    bool doubt_ = false;
    bool loading_ = false;
    const Effect *maker_ = nullptr;
    std::string left_out_;
    std::unique_ptr<Elements> elements_;
};

} // namespace minnow::script
