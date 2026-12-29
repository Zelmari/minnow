#pragma once

#include "api/values.hpp"
#include "base/data.hpp"
#include "base/object.hpp"
#include "base/signal.hpp"
#include "script/engine.hpp"

#include <cmath>
#include <concepts>
#include <cstdint>
#include <functional>
#include <limits>
#include <lua.hpp>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

// What the code generated from api/ needs to connect C++ classes with Lua.
namespace minnow::script {

// A module or a kind of object, as described in api/. All of it is constant and
// shared between Lua states.
struct Type {
    // Set for a module: how to call it, for example "minnow.battery".
    const char *module;
    const char *name;    // "battery", or "workspace"
    const char *members; // names, each with its kind in front: "=percent|:activate|"
    // Other words people use for them: "level=percent|"
    const char *synonyms;
    // The member is its position in members. A source is null while simulating.
    void (*get)(lua_State *state, Source &source, unsigned member);
    // The new value is at index 3. It only checks the value without a source.
    void (*set)(lua_State *state, Source *source, unsigned member);
    // Gives a setting its default. Null if there are none.
    void (*reset)(Source &source, unsigned member);
    int (*call)(lua_State *state, Source *source, unsigned member, int first);
    // which: the number of an object from 1, or 0 for a module. With the bit
    // missing_sample, a field that can have no value has none.
    void (*sample)(lua_State *state, unsigned member, unsigned which);
    // Creates a module. Null: the shell provides it, see Modules::provide().
    std::unique_ptr<Service> (*create)(Loop &loop);
    // It works the same while a config is only checked.
    bool always_real;
};

inline constexpr unsigned missing_sample = 0x10000;

// How members are marked in Type::members. A setting is a field that can be
// written and has a default. An early field has its value while the config loads.
inline constexpr char field_mark = '=', writable_mark = '+', setting_mark = '*', early_mark = '!',
                      function_mark = ':';

// The modules that are there, such as the battery. They are shared by all
// configs, so a reload does not restart anything. What the old config has set
// goes back to its default if the new one does not set it, see
// Engine::reset_settings_of().
class Modules {
  public:
    // more: modules besides those in api/, for tests.
    explicit Modules(Loop &loop, std::span<const Type *const> more = {});
    // Only these, so that a program need not have all of them.
    struct Only {
        std::span<const Type *const> types;
    };
    Modules(Loop &loop, Only only);
    ~Modules();
    // For a module that needs more than a loop to be created. on_require: what has
    // to happen before its first use, which may be as late as in a click.
    void provide(const Type &type, std::function<std::unique_ptr<Service>()> create,
                 std::function<void()> on_require = {});
    // A config has loaded it with require().
    void required(const Type &type) const;
    // For a simulated config: a service that works, but only in memory. It takes the
    // place of the sample values.
    void provide_simulated(const Type &type, std::function<std::unique_ptr<Service>()> create);
    bool works_simulated(const Type &type) const noexcept;
    // Created when it is first used. Null: nobody provides it here.
    Service *get(const Type &type);

    // "battery" or "minnow.battery"
    const Type *find(std::string_view name) const noexcept;
    // All names, separated by "|".
    std::string names() const;
    Loop &loop() const noexcept { return loop_; }

  private:
    struct Entry {
        const Type *type;
        std::function<std::unique_ptr<Service>()> create;
        std::function<void()> on_require;
        std::unique_ptr<Service> service;
        bool works_simulated;
    };
    Loop &loop_;
    std::vector<Entry> entries_;
};

// The kind and number of a sample object, or null for anything else.
struct SampleObject {
    const Type *type = nullptr;
    unsigned which = 0;
};
SampleObject sample_object_at(lua_State *state, int index);
// Any object of a module.
struct AnyObject {
    const Type *type = nullptr; // null if it is something else
    Object *object = nullptr;   // null while simulating, or if it is gone
};
AnyObject any_object_at(lua_State *state, int index);
// The one whose function is running, without a type for a function of a module.
AnyObject running_object(lua_State *state);
// The same object with values of its own: takes a table with fields from the top
// of the stack. In it and in the table of own_samples_key, a light userdata
// stands for nil.
void push_changed_sample(lua_State *state, const SampleObject &object);
// Where the registry has the values that "minnow shot --samples" gives to modules:
// { battery = { percent = 5 } }
extern const char own_samples_key;

// A field or function by its name, which is at an index. Raises an error that
// suggests another one if there is none.
struct Member {
    unsigned number;
    char kind;
};
Member need_member(lua_State *state, const Type &type, int index);

// Adds the global function require().
void open_require(lua_State *state);

// Pushes the table-like value that stands for a module or an object. The same
// object always gives the same value, so configs can compare them.
void push_module(lua_State *state, const Type &type);
void push_object(lua_State *state, const Type &type, Object *object);
void push_sample_object(lua_State *state, const Type &type, unsigned which);
// What a function gives while simulating. code: a Lua function that gets the
// sample of the field "all" of the module, or nil, and then the arguments from
// the index first on.
int call_sample(lua_State *state, const Type &type, const char *code, int first);
// Whether a simulated module acts as if it was not available.
bool is_missing(lua_State *state, const Type &module);
// For functions whose result changes: a check warns if it would not stay up to date.
void note_read(lua_State *state);
// For a picture of a config, where clicks are real but no program is there to answer:
// keeps the function at an index for an event of a module, and calls all of them with
// the object at index 1.
void keep_listener(lua_State *state, const Type &module, const char *event, int index);
int raise_sample_event(lua_State *state, const Type &module, const char *event);
// The object at an index. Raises an error if it is something else or gone.
// Null while simulating.
Object *object_argument(lua_State *state, int index, const Type &type, std::string_view name);

// Says which argument or option is meant, and what it may be.
struct Expected {
    std::string_view name;                                 // "percent"
    double low = -std::numeric_limits<double>::infinity(); // for numbers
    double high = std::numeric_limits<double>::infinity();
    bool option = false; // written as name = value, so an error can point to it
    int entry = 0;       // the position in a list
    bool event = false;  // a function that a module calls when something happens
};
// "time.format: 'format' must be a string, got nil"
[[noreturn]] void wrong_type(lua_State *state, int index, const Expected &expected,
                             std::string_view wanted);
double number_argument(lua_State *state, int index, const Expected &expected, bool whole);
unsigned choice_argument(lua_State *state, int index, const Expected &expected,
                         std::string_view what, std::string_view choices);
void push_choice(lua_State *state, std::string_view choices, unsigned number);
Data data_argument(lua_State *state, int index, const Expected &expected);
void push_data(lua_State *state, const Data &data);
// Refuses more arguments than the running function has.
void check_count(lua_State *state, int most);

// A Lua function that C++ keeps, for example to call when a program ends. It
// does nothing once its config is gone. Copies share the function.
class Callback {
  public:
    Callback(lua_State *state, int index, std::string_view role);
    ~Callback();
    Callback(const Callback &) = delete;
    Callback &operator=(const Callback &) = delete;
    // Pushes the function itself.
    void push(lua_State *state) const { function_.push(state); }
    // push adds the arguments and returns how many.
    void call(const std::function<int(lua_State *)> &push) const;

  private:
    std::shared_ptr<Engine *> engine_; // points to null once the config is gone
    Reference function_;
    std::string role_, function_name_;
    std::uint16_t file_ = 0;
    std::uint32_t line_ = 0;
};

// Turns Lua values into C++ values and back. api/ headers and generated code
// add their own enums, objects and records.
template <typename T> struct Convert;

template <typename T> T argument(lua_State *state, int index, const Expected &expected) {
    return Convert<T>::get(state, index, expected);
}
template <typename T> void push(lua_State *state, const T &value) {
    Convert<std::remove_cvref_t<T>>::push(state, value);
}

template <> struct Convert<bool> {
    static bool get(lua_State *state, int index, const Expected &expected) {
        if (!lua_isboolean(state, index)) {
            wrong_type(state, index, expected, "true or false");
        }
        return lua_toboolean(state, index) != 0;
    }
    static void push(lua_State *state, bool value) { lua_pushboolean(state, value ? 1 : 0); }
    static void sample(lua_State *state) { push(state, true); }
};

template <> struct Convert<double> {
    static double get(lua_State *state, int index, const Expected &expected) {
        return number_argument(state, index, expected, false);
    }
    static void push(lua_State *state, double value) {
        // 80 rather than 80.0 when it becomes a text.
        if (value == std::floor(value) && std::abs(value) < 1e15) {
            lua_pushinteger(state, static_cast<lua_Integer>(value));
        } else {
            lua_pushnumber(state, value);
        }
    }
    static void sample(lua_State *state) { push(state, 1); }
};

template <> struct Convert<std::int64_t> {
    static std::int64_t get(lua_State *state, int index, const Expected &expected) {
        return static_cast<std::int64_t>(number_argument(state, index, expected, true));
    }
    static void push(lua_State *state, std::int64_t value) { lua_pushinteger(state, value); }
    static void sample(lua_State *state) { push(state, 1); }
};

template <> struct Convert<std::string_view> {
    // Valid as long as the value stays where it is.
    static std::string_view get(lua_State *state, int index, const Expected &expected) {
        if (lua_type(state, index) != LUA_TSTRING && lua_type(state, index) != LUA_TNUMBER) {
            wrong_type(state, index, expected, "a string");
        }
        std::size_t size = 0;
        const char *text = lua_tolstring(state, index, &size);
        return {text, size};
    }
    static void push(lua_State *state, std::string_view value) {
        lua_pushlstring(state, value.data(), value.size());
    }
    static void sample(lua_State *state) { push(state, "text"); }
};

template <> struct Convert<std::string> {
    static std::string get(lua_State *state, int index, const Expected &expected) {
        return std::string(Convert<std::string_view>::get(state, index, expected));
    }
    static void push(lua_State *state, const std::string &value) {
        lua_pushlstring(state, value.data(), value.size());
    }
    static void sample(lua_State *state) { push(state, "text"); }
};

// The name of a monitor, from the name itself or from what `content` gets.
struct MonitorName {
    std::string_view name;
    operator std::string_view() const noexcept { return name; }
};

template <> struct Convert<MonitorName> {
    // Valid as long as the value stays where it is.
    static MonitorName get(lua_State *state, int index, const Expected &expected);
};

template <> struct Convert<Data> {
    static Data get(lua_State *state, int index, const Expected &expected) {
        return data_argument(state, index, expected);
    }
    static void push(lua_State *state, const Data &value) { push_data(state, value); }
    static void sample(lua_State *state) { lua_pushliteral(state, "text"); }
};

// For passwords, see api::Password.
template <> struct Convert<api::Password> {
    static api::Password get(lua_State *state, int index, const Expected &expected);
    static void sample(lua_State *state) { lua_pushliteral(state, "text"); }
};

// For options of windows.
template <> struct Convert<api::Edges> {
    static api::Edges get(lua_State *state, int index, const Expected &expected);
};
template <> struct Convert<api::Length> {
    static api::Length get(lua_State *state, int index, const Expected &expected);
};
template <> struct Convert<api::MonitorChoice> {
    static api::MonitorChoice get(lua_State *state, int index, const Expected &expected);
};

template <typename T> struct Convert<std::optional<T>> {
    static std::optional<T> get(lua_State *state, int index, const Expected &expected) {
        if (lua_isnoneornil(state, index)) {
            return std::nullopt;
        }
        return Convert<T>::get(state, index, expected);
    }
    static void push(lua_State *state, const std::optional<T> &value) {
        if (value) {
            Convert<T>::push(state, *value);
        } else {
            lua_pushnil(state);
        }
    }
    static void sample(lua_State *state) { Convert<T>::sample(state); }
};

template <typename T> struct Convert<std::vector<T>> {
    static std::vector<T> get(lua_State *state, int index, const Expected &expected) {
        std::vector<T> result;
        if constexpr (std::same_as<T, std::string>) {
            // One word is a list with one entry.
            if (lua_type(state, index) == LUA_TSTRING) {
                result.push_back(Convert<T>::get(state, index, expected));
                return result;
            }
        }
        if (!lua_istable(state, index)) {
            wrong_type(state, index, expected, "a list");
        }
        const auto count = luaL_len(state, index);
        constexpr lua_Integer most = 100'000;
        if (count > most) {
            wrong_type(state, index, expected,
                       "a list with at most " + std::to_string(most) + " entries");
        }
        for (lua_Integer i = 1; i <= count; ++i) {
            lua_geti(state, index, i);
            auto inner = expected;
            inner.entry = static_cast<int>(i);
            result.push_back(Convert<T>::get(state, lua_gettop(state), inner));
            lua_pop(state, 1);
        }
        return result;
    }
    static void push(lua_State *state, const std::vector<T> &values) {
        lua_createtable(state, static_cast<int>(values.size()), 0);
        lua_Integer i = 0;
        for (const auto &value : values) {
            script::push(state, value);
            lua_rawseti(state, -2, ++i);
        }
    }
    static void sample(lua_State *state) {
        lua_createtable(state, 1, 0);
        Convert<T>::sample(state);
        lua_rawseti(state, -2, 1);
    }
};

// An event can come from a handler, such as on_menu from the click on a tray icon.
// So while a check tries its function, a popup may open as in a handler.
class MaybeInHandler {
  public:
    MaybeInHandler(Engine &engine, bool event) noexcept;
    ~MaybeInHandler();
    MaybeInHandler(const MaybeInHandler &) = delete;
    MaybeInHandler &operator=(const MaybeInHandler &) = delete;

  private:
    Elements *elements_;
    bool previous_ = false;
};

template <typename... Arguments> struct Convert<std::function<void(Arguments...)>> {
    static std::function<void(Arguments...)> get(lua_State *state, int index,
                                                 const Expected &expected) {
        if (!lua_isfunction(state, index)) {
            wrong_type(state, index, expected, "a function");
        }
        auto callback = std::make_shared<Callback>(state, index, expected.name);
        if (auto &engine = Engine::from(state); engine.simulated()) {
            engine.rehearse([callback, &engine, event = expected.event] {
                const MaybeInHandler maybe(engine, event);
                callback->call([]([[maybe_unused]] lua_State *to) {
                    (Convert<std::remove_cvref_t<Arguments>>::sample(to), ...);
                    return static_cast<int>(sizeof...(Arguments));
                });
            });
        }
        return
            [callback = std::move(callback)](const std::remove_cvref_t<Arguments> &...arguments) {
                callback->call([&]([[maybe_unused]] lua_State *to) {
                    (script::push(to, arguments), ...);
                    return static_cast<int>(sizeof...(arguments));
                });
            };
    }
};

// Generated for each enum, as a base of its Convert.
template <typename T> struct ConvertEnum {
    static T get(lua_State *state, int index, const Expected &expected) {
        return static_cast<T>(
            choice_argument(state, index, expected, Convert<T>::what, Convert<T>::choices));
    }
    static void push(lua_State *state, T value) {
        push_choice(state, Convert<T>::choices, static_cast<unsigned>(value));
    }
    static void sample(lua_State *state) { push_choice(state, Convert<T>::choices, 0); }
};

// Generated for each kind of object, as a base of its Convert.
template <typename T> struct ConvertObject {
    static T *get(lua_State *state, int index, const Expected &expected) {
        return static_cast<T *>(object_argument(state, index, Convert<T *>::type(), expected.name));
    }
    static void push(lua_State *state, T *object) {
        push_object(state, Convert<T *>::type(), object);
    }
    static void sample(lua_State *state) { push_sample_object(state, Convert<T *>::type(), 0); }
};

// Reads one table with named options.
class OptionReader {
  public:
    // names: all options, separated by "|".
    OptionReader(lua_State *state, int index, std::string_view names, std::string_view synonyms);
    template <typename T> void read(Expected expected, T &into, bool required = false) {
        expected.option = true;
        if (find(expected.name, required)) {
            into = Convert<T>::get(state_, lua_gettop(state_), expected);
        }
        lua_settop(state_, top_);
    }

  private:
    bool find(std::string_view name, bool required);
    lua_State *state_;
    int index_;
    int top_;
};

// What a C++ function returns: nothing, a value, or either of them or an error.
template <typename T> int give(lua_State *state, T &&value) {
    push(state, std::forward<T>(value));
    return 1;
}
template <typename T> int give(lua_State *state, Result<T> &&result) {
    if (!result) {
        raise(state, {.message = result.error().message});
    }
    if constexpr (std::is_void_v<T>) {
        return 0;
    } else {
        return give(state, std::move(*result));
    }
}

// Listens to an event until the scope that is being built goes away.
class Listening final : public Owned {
  public:
    template <typename... Arguments>
    Listening(Source &source, Signal<Arguments...> &signal,
              std::type_identity_t<std::function<void(Arguments...)>> callback)
        : hold_(source), listener_(std::make_shared<typename Signal<Arguments...>::Listener>(
                             signal.listen(std::move(callback)))) {}

  protected:
    void retire() noexcept override {
        listener_.reset();
        hold_ = {};
    }

  private:
    Source::Hold hold_;
    std::shared_ptr<void> listener_;
};

} // namespace minnow::script
