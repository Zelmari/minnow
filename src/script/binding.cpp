#include "script/binding.hpp"

#include "script/element.hpp"
#include "script/suggest.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <new>
#include <tuple>

namespace minnow::script {

// The list of modules from api/, in generated code.
std::span<const Type *const> all_modules() noexcept;

namespace {

constexpr Source::Field exists_field = 0x7ffffffe;

// What Lua holds: a userdata that stands for a module or an object.
struct Instance {
    const Type *type;
    Service *service = nullptr; // for a module, once it has been used
    Object::Handle object = {}; // for an object
    std::uint16_t sample = 0;   // for a simulated object: which one, from 1
};

std::string_view next_word(std::string_view &words) {
    const auto end = words.find('|');
    const auto word = words.substr(0, end);
    words = end == std::string_view::npos ? std::string_view{} : words.substr(end + 1);
    return word;
}

std::optional<Member> find_member(const Type &type, std::string_view name) {
    std::string_view members = type.members;
    for (unsigned number = 0; !members.empty(); ++number) {
        const auto member = next_word(members);
        if (member.substr(1) == name) {
            return Member{number, member.front()};
        }
    }
    return std::nullopt;
}

// With its mark.
std::string_view member_word(const Type &type, unsigned wanted) {
    std::string_view members = type.members;
    std::string_view member;
    for (unsigned number = 0; number <= wanted; ++number) {
        member = next_word(members);
    }
    return member;
}

std::string member_name(const Type &type, unsigned wanted) {
    return std::string(member_word(type, wanted).substr(1));
}

[[noreturn]] void unknown_member(lua_State *state, const Type &type, int key) {
    if (lua_type(state, key) != LUA_TSTRING) {
        raise(state, {.message = std::string("'") + type.name + "' has names, not numbers: got " +
                                 luaL_tolstring(state, key, nullptr)});
    }
    const std::string name = lua_tostring(state, key);
    Suggestion suggestion(name);
    std::string_view words = type.members;
    while (!words.empty()) {
        suggestion.consider(next_word(words).substr(1));
    }
    words = type.synonyms;
    while (!words.empty()) {
        const auto entry = next_word(words);
        const auto middle = entry.find('=');
        suggestion.consider(entry.substr(0, middle), entry.substr(middle + 1));
    }
    raise(state,
          {.message = std::string(type.name) + " has no '" + name + "'." + suggestion.question(),
           .word = name,
           .suggestion = std::string(suggestion.best())});
}

Instance *instance_at(lua_State *state, int index, const Type &type) {
    if (lua_type(state, index) != LUA_TUSERDATA || !lua_getmetatable(state, index)) {
        return nullptr;
    }
    lua_rawgetp(state, LUA_REGISTRYINDEX, &type);
    const bool same = lua_rawequal(state, -1, -2) != 0;
    lua_pop(state, 2);
    return same ? static_cast<Instance *>(lua_touserdata(state, index)) : nullptr;
}

// The C++ side of an instance, or null while simulating.
Source *source_of(lua_State *state, Instance &instance) {
    const auto &type = *instance.type;
    auto &engine = Engine::from(state);
    if (instance.sample != 0 ||
        (engine.simulated() && !type.always_real &&
         !(type.module && engine.options().modules->works_simulated(type)))) {
        return nullptr;
    }
    if (type.module) {
        if (!instance.service) {
            auto *modules = engine.options().modules;
            instance.service = modules ? modules->get(type) : nullptr;
            if (!instance.service) {
                raise(state, {.message = std::string(type.module) + " is not available here"});
            }
        }
        return instance.service;
    }
    auto *object = instance.object.get();
    if (!object) {
        raise(state,
              {.message = std::string("this ") + type.name +
                          " is gone. To find out before using it, check its 'exists' field"});
    }
    return object;
}

// Pushes what "minnow shot --samples" gives to a member, if it does. index: of the
// instance, unless it is a module.
bool push_own_sample(lua_State *state, const Instance &instance, int index,
                     const std::string &name) {
    const int top = lua_gettop(state);
    if (instance.type->module) {
        if (lua_rawgetp(state, LUA_REGISTRYINDEX, &own_samples_key) == LUA_TTABLE) {
            lua_getfield(state, -1, instance.type->name);
        }
    } else {
        lua_getiuservalue(state, index, 1);
    }
    if (lua_istable(state, -1)) {
        lua_pushlstring(state, name.data(), name.size());
        lua_rawget(state, -2);
    } else {
        lua_pushnil(state);
    }
    if (lua_isnil(state, -1)) {
        lua_settop(state, top);
        return false;
    }
    if (lua_islightuserdata(state, -1)) {
        lua_pushnil(state);
    }
    lua_replace(state, top + 1);
    lua_settop(state, top + 1);
    return true;
}

} // namespace

bool is_missing(lua_State *state, const Type &module) {
    if (push_own_sample(state, {.type = &module}, 0, "available")) {
        const bool available = lua_toboolean(state, -1) != 0;
        lua_pop(state, 1);
        return !available;
    }
    return Engine::from(state).options().missing == Engine::Options::Missing::modules;
}

namespace {

// The sample of a field, which can be left out, see Options::missing.
void push_sample(lua_State *state, const Instance &instance, int index, unsigned number) {
    const auto &type = *instance.type;
    const auto name = member_name(type, number);
    if (push_own_sample(state, instance, index, name)) {
        return;
    }
    auto &engine = Engine::from(state);
    using Missing = Engine::Options::Missing;
    const bool left_out =
        type.module ? is_missing(state, type) : engine.options().missing == Missing::details;
    type.sample(state, number, instance.sample | (left_out ? missing_sample : 0U));
    if (left_out && lua_isnil(state, -1)) {
        engine.left_out(std::string(type.name) + "." + name);
    }
}

// Upvalues: the type, the number of the member.
int call_member(lua_State *state) {
    const auto &type = *static_cast<const Type *>(lua_touserdata(state, lua_upvalueindex(1)));
    const auto number = static_cast<unsigned>(lua_tointeger(state, lua_upvalueindex(2)));
    auto *instance = instance_at(state, 1, type);
    if (type.module) {
        const auto name = member_name(type, number);
        if (instance) {
            raise(state, {.message = "write " + std::string(type.name) + "." + name +
                                     " with a dot, not a colon",
                          .word = name});
        }
        lua_rawgetp(state, LUA_REGISTRYINDEX, &type);
        lua_getfield(state, -1, "instance");
        instance = static_cast<Instance *>(lua_touserdata(state, -1));
        lua_pop(state, 2);
        auto *source = source_of(state, *instance);
        if (Engine::from(state).simulated() && push_own_sample(state, *instance, 0, name)) {
            lua_insert(state, 1);
            lua_call(state, lua_gettop(state) - 1, 1);
            return 1;
        }
        return type.call(state, source, number, 1);
    }
    if (!instance) {
        const auto name = member_name(type, number);
        raise(state, {.message = "write " + std::string(type.name) + ":" + name +
                                 "(...) with a colon, not a dot",
                      .word = name});
    }
    return type.call(state, source_of(state, *instance), number, 2);
}

// Upvalues: a table with the members that were used, the type.
// The table maps fields to their number and has functions as they are.
int read_member(lua_State *state) {
    auto &instance = *static_cast<Instance *>(lua_touserdata(state, 1));
    const auto &type = *instance.type;
    lua_pushvalue(state, 2);
    int kind = lua_rawget(state, lua_upvalueindex(1));
    if (kind == LUA_TNIL) {
        const auto name = lua_type(state, 2) == LUA_TSTRING ? lua_tostring(state, 2) : "";
        if (!type.module && std::string_view(name) == "exists") {
            if (auto *object = instance.object.get()) {
                object->read(exists_field);
            }
            lua_pushboolean(state, instance.object.get() || instance.sample != 0);
            return 1;
        }
        const auto member = find_member(type, name);
        if (!member) {
            unknown_member(state, type, 2);
        }
        lua_pop(state, 1);
        if (member->kind == function_mark) {
            lua_pushlightuserdata(state, const_cast<Type *>(&type));
            lua_pushinteger(state, member->number);
            lua_pushcclosure(state, call_member, 2);
            kind = LUA_TFUNCTION;
        } else {
            lua_pushinteger(state, member->number);
            kind = LUA_TNUMBER;
        }
        lua_pushvalue(state, 2);
        lua_pushvalue(state, -2);
        lua_rawset(state, lua_upvalueindex(1));
    }
    if (kind == LUA_TFUNCTION) {
        return 1;
    }
    const auto number = static_cast<unsigned>(lua_tointeger(state, -1));
    auto &engine = Engine::from(state);
    if (engine.simulated() && type.module) {
        engine.check_read(state, std::string(type.name) + "." + member_name(type, number),
                          !member_word(type, number).starts_with(early_mark));
    }
    auto *source = source_of(state, instance);
    if (source && engine.simulated() &&
        push_own_sample(state, instance, 1, member_name(type, number))) {
        return 1;
    }
    if (source) {
        source->read(number);
        type.get(state, *source, number);
    } else {
        push_sample(state, instance, 1, number);
    }
    return 1;
}

int write_member(lua_State *state) {
    auto &instance = *static_cast<Instance *>(lua_touserdata(state, 1));
    const auto &type = *instance.type;
    const std::string name = lua_type(state, 2) == LUA_TSTRING ? lua_tostring(state, 2) : "";
    const auto member = find_member(type, name);
    if (!member) {
        unknown_member(state, type, 2);
    }
    if (member->kind != writable_mark && member->kind != setting_mark) {
        raise(state,
              {.message = std::string(type.name) + "." + name + " can only be read", .word = name});
    }
    auto &engine = Engine::from(state);
    engine.check_may_change(state);
    auto *source = source_of(state, instance);
    type.set(state, source, member->number);
    if (source && member->kind == setting_mark) {
        engine.remember_setting(type, member->number, *source);
    }
    return 0;
}

int describe(lua_State *state) {
    const auto &instance = *static_cast<Instance *>(lua_touserdata(state, 1));
    if (instance.type->module) {
        lua_pushstring(state, instance.type->module);
    } else {
        const bool gone = !instance.object.get() && instance.sample == 0;
        lua_pushfstring(state, "%s%s", instance.type->name, gone ? " (gone)" : "");
    }
    return 1;
}

// Pushes the metatable of a type, which is made when it is first needed.
void push_metatable(lua_State *state, const Type &type) {
    if (lua_rawgetp(state, LUA_REGISTRYINDEX, &type) != LUA_TNIL) {
        return;
    }
    lua_pop(state, 1);
    lua_createtable(state, 0, 6);
    lua_newtable(state);
    lua_pushcclosure(state, read_member, 1);
    lua_setfield(state, -2, "__index");
    lua_pushcfunction(state, write_member);
    lua_setfield(state, -2, "__newindex");
    lua_pushcfunction(state, describe);
    lua_setfield(state, -2, "__tostring");
    lua_pushstring(state, type.name);
    lua_setfield(state, -2, "__name");
    if (!type.module) {
        lua_pushcfunction(state, [](lua_State *from) {
            static_cast<Instance *>(lua_touserdata(from, 1))->~Instance();
            return 0;
        });
        lua_setfield(state, -2, "__gc");
    }
    lua_pushvalue(state, -1);
    lua_rawsetp(state, LUA_REGISTRYINDEX, &type);
}

Instance &push_instance(lua_State *state, const Type &type, Object *object, int values = 0) {
    // First what can fail, because only the metatable destroys an instance.
    push_metatable(state, type);
    auto *instance = new (lua_newuserdatauv(state, sizeof(Instance), values))
        Instance{.type = &type, .object = Object::Handle(object)};
    lua_insert(state, -2);
    lua_setmetatable(state, -2);
    return *instance;
}

// A table in the registry whose values do not keep anything alive.
void push_weak_table(lua_State *state, const void *key) {
    if (lua_rawgetp(state, LUA_REGISTRYINDEX, key) != LUA_TNIL) {
        return;
    }
    lua_pop(state, 1);
    lua_newtable(state);
    lua_createtable(state, 0, 1);
    lua_pushliteral(state, "v");
    lua_setfield(state, -2, "__mode");
    lua_setmetatable(state, -2);
    lua_pushvalue(state, -1);
    lua_rawsetp(state, LUA_REGISTRYINDEX, key);
}

constexpr char objects_key = 0;

} // namespace

Modules::Modules(Loop &loop, std::span<const Type *const> more) : loop_(loop) {
    for (const auto types : {all_modules(), more}) {
        for (const auto *type : types) {
            entries_.push_back({type, {}, {}, {}, type->always_real});
        }
    }
}

Modules::Modules(Loop &loop, Only only) : loop_(loop) {
    for (const auto *type : only.types) {
        entries_.push_back({type, {}, {}, {}, type->always_real});
    }
}

Modules::~Modules() = default;

void Modules::provide(const Type &type, std::function<std::unique_ptr<Service>()> create,
                      std::function<void()> on_require) {
    auto &entry = *std::ranges::find(entries_, &type, &Entry::type);
    entry.create = std::move(create);
    entry.on_require = std::move(on_require);
}

void Modules::required(const Type &type) const {
    const auto &entry = *std::ranges::find(entries_, &type, &Entry::type);
    if (entry.on_require) {
        entry.on_require();
    }
}

void Modules::provide_simulated(const Type &type,
                                std::function<std::unique_ptr<Service>()> create) {
    provide(type, std::move(create));
    std::ranges::find(entries_, &type, &Entry::type)->works_simulated = true;
}

bool Modules::works_simulated(const Type &type) const noexcept {
    return std::ranges::find(entries_, &type, &Entry::type)->works_simulated;
}

Service *Modules::get(const Type &type) {
    auto &entry = *std::ranges::find(entries_, &type, &Entry::type);
    if (!entry.service) {
        if (entry.create) {
            entry.service = entry.create();
        } else if (type.create) {
            entry.service = type.create(loop_);
        }
    }
    return entry.service.get();
}

const Type *Modules::find(std::string_view name) const noexcept {
    for (const auto &entry : entries_) {
        if (name == entry.type->module || name == entry.type->name) {
            return entry.type;
        }
    }
    return nullptr;
}

std::string Modules::names() const {
    std::string names;
    for (const auto &entry : entries_) {
        names += names.empty() ? "" : "|";
        names += entry.type->module;
    }
    return names;
}

void push_module(lua_State *state, const Type &type) {
    push_metatable(state, type);
    if (lua_getfield(state, -1, "instance") == LUA_TNIL) {
        lua_pop(state, 1);
        push_instance(state, type, nullptr);
        lua_pushvalue(state, -1);
        lua_setfield(state, -3, "instance");
    }
    lua_remove(state, -2);
}

void push_object(lua_State *state, const Type &type, Object *object) {
    if (!object) {
        lua_pushnil(state);
        return;
    }
    push_weak_table(state, &objects_key);
    if (lua_rawgetp(state, -1, object) != LUA_TNIL) {
        // Another object may have lived at the same address.
        if (static_cast<Instance *>(lua_touserdata(state, -1))->object.get() == object) {
            lua_remove(state, -2);
            return;
        }
    }
    lua_pop(state, 1);
    push_instance(state, type, object);
    object->belong_to(Engine::from(state).scope());
    lua_pushvalue(state, -1);
    lua_rawsetp(state, -3, object);
    lua_remove(state, -2);
}

void push_sample_object(lua_State *state, const Type &type, unsigned which) {
    push_metatable(state, type);
    if (lua_rawgeti(state, -1, which + 1) == LUA_TNIL) {
        lua_pop(state, 1);
        push_instance(state, type, nullptr).sample = static_cast<std::uint16_t>(which + 1);
        lua_pushvalue(state, -1);
        lua_rawseti(state, -3, which + 1);
    }
    lua_remove(state, -2);
}

const char own_samples_key = 0;

int call_sample(lua_State *state, const Type &type, const char *code, int first) {
    const int last = lua_gettop(state);
    const auto text = "return " + std::string(code);
    if (luaL_loadbuffer(state, text.data(), text.size(), "=a sample") != LUA_OK) {
        return lua_error(state);
    }
    lua_call(state, 0, 1);
    if (const auto all = find_member(type, "all")) {
        push_sample(state, {.type = &type}, 0, all->number);
    } else {
        lua_pushnil(state);
    }
    for (int i = first; i <= last; ++i) {
        lua_pushvalue(state, i);
    }
    lua_call(state, last - first + 2, 1);
    return 1;
}

namespace {

// Pushes the list of functions for an event.
void push_listeners(lua_State *state, const Type &module, const char *event) {
    luaL_getsubtable(state, LUA_REGISTRYINDEX, "simulated listeners");
    luaL_getsubtable(state, -1, (std::string(module.name) + "." + event).c_str());
    lua_remove(state, -2);
}

} // namespace

void keep_listener(lua_State *state, const Type &module, const char *event, int index) {
    push_listeners(state, module, event);
    lua_pushvalue(state, index);
    lua_rawseti(state, -2, static_cast<lua_Integer>(lua_rawlen(state, -2)) + 1);
    lua_pop(state, 1);
}

int raise_sample_event(lua_State *state, const Type &module, const char *event) {
    if (Engine::from(state).rehearses()) {
        return 0; // a check tries each listener by itself
    }
    push_listeners(state, module, event);
    const auto count = lua_rawlen(state, -1);
    for (lua_Unsigned i = 1; i <= count; ++i) {
        lua_rawgeti(state, -1, static_cast<lua_Integer>(i));
        lua_pushvalue(state, 1);
        lua_call(state, 1, 0);
    }
    return 0;
}

namespace {

// Whatever its type is, or null if it is something else.
const Instance *any_instance_at(lua_State *state, int index) {
    if (lua_type(state, index) != LUA_TUSERDATA || !lua_getmetatable(state, index)) {
        return nullptr;
    }
    // Only the metatables of this file have it.
    const bool known = lua_getfield(state, -1, "__tostring") == LUA_TFUNCTION &&
                       lua_tocfunction(state, -1) == describe;
    lua_pop(state, 2);
    return known ? static_cast<const Instance *>(lua_touserdata(state, index)) : nullptr;
}

} // namespace

SampleObject sample_object_at(lua_State *state, int index) {
    const auto *instance = any_instance_at(state, index);
    return !instance || instance->sample == 0 ? SampleObject{}
                                              : SampleObject{instance->type, instance->sample - 1U};
}

AnyObject any_object_at(lua_State *state, int index) {
    const auto *instance = any_instance_at(state, index);
    return !instance || instance->type->module
               ? AnyObject{}
               : AnyObject{instance->type, static_cast<Object *>(instance->object.get())};
}

AnyObject running_object(lua_State *state) {
    const auto *type = static_cast<const Type *>(lua_touserdata(state, lua_upvalueindex(1)));
    return !type || type->module ? AnyObject{} : any_object_at(state, 1);
}

void push_changed_sample(lua_State *state, const SampleObject &object) {
    push_instance(state, *object.type, nullptr, 1).sample =
        static_cast<std::uint16_t>(object.which + 1);
    lua_insert(state, -2);
    lua_setiuservalue(state, -2, 1);
}

Member need_member(lua_State *state, const Type &type, int index) {
    const auto name = lua_type(state, index) == LUA_TSTRING ? lua_tostring(state, index) : "";
    const auto member = find_member(type, name);
    if (!member) {
        unknown_member(state, type, index);
    }
    return *member;
}

Object *object_argument(lua_State *state, int index, const Type &type, std::string_view name) {
    auto *instance = instance_at(state, index, type);
    if (!instance) {
        wrong_type(state, index, {.name = name}, std::string("a ") + type.name);
    }
    return static_cast<Object *>(source_of(state, *instance));
}

namespace {

// "format", if a function from api/ is running.
std::string running_name(lua_State *state) {
    const auto *type = static_cast<const Type *>(lua_touserdata(state, lua_upvalueindex(1)));
    return type ? member_name(*type,
                              static_cast<unsigned>(lua_tointeger(state, lua_upvalueindex(2))))
                : std::string{};
}

// "time.format: "
std::string running_function(lua_State *state) {
    const auto *type = static_cast<const Type *>(lua_touserdata(state, lua_upvalueindex(1)));
    return type ? std::string(type->name) + (type->module ? "." : ":") + running_name(state) + ": "
                : std::string{};
}

} // namespace

void note_read(lua_State *state) {
    if (auto &engine = Engine::from(state); engine.simulated()) {
        auto name = running_function(state);
        name.resize(name.size() - 2);
        engine.check_read(state, name, true);
    }
}

namespace {

// "'authors'" or "entry 2 of 'authors'"
std::string subject(const Expected &expected) {
    const auto name = "'" + std::string(expected.name) + "'";
    return expected.entry == 0 ? name : "entry " + std::to_string(expected.entry) + " of " + name;
}

std::string shown(lua_State *state, int index) {
    const int type = lua_type(state, index);
    if (type == LUA_TNUMBER && std::isnan(lua_tonumber(state, index))) {
        return "nan, which is not a number";
    }
    if (type == LUA_TSTRING) {
        return "'" + std::string(lua_tostring(state, index)).substr(0, 60) + "'";
    }
    if (type == LUA_TNUMBER || type == LUA_TBOOLEAN) {
        std::string text = luaL_tolstring(state, index, nullptr);
        lua_pop(state, 1);
        return text;
    }
    if (type == LUA_TUSERDATA && luaL_getmetafield(state, index, "__name") != LUA_TNIL) {
        std::string text = lua_tostring(state, -1);
        lua_pop(state, 1);
        return "a " + text;
    }
    if (type == LUA_TNONE || type == LUA_TNIL) {
        return "nil";
    }
    return std::string("a ") + lua_typename(state, type);
}

} // namespace

void wrong_type(lua_State *state, int index, const Expected &expected, std::string_view wanted) {
    raise(state, {.message = running_function(state) + subject(expected) + " must be " +
                             std::string(wanted) + ", got " + shown(state, index),
                  .word = expected.option ? std::string(expected.name) : std::string{},
                  .call = expected.option ? running_name(state) : std::string{}});
}

MonitorName Convert<MonitorName>::get(lua_State *state, int index, const Expected &expected) {
    if (lua_type(state, index) == LUA_TSTRING) {
        return {Convert<std::string_view>::get(state, index, expected)};
    }
    if (lua_istable(state, index)) {
        lua_getfield(state, index, "name");
        if (lua_type(state, -1) == LUA_TSTRING) {
            // The table keeps it alive.
            const MonitorName result{Convert<std::string_view>::get(state, -1, expected)};
            lua_pop(state, 1);
            return result;
        }
        lua_pop(state, 1);
    }
    wrong_type(state, index, expected, "a monitor or its name");
}

namespace {

std::string number_text(double number) {
    std::array<char, 32> buffer;
    lua_Number value = number;
    std::snprintf(buffer.data(), buffer.size(), "%.14g", value);
    return buffer.data();
}

} // namespace

MaybeInHandler::MaybeInHandler(Engine &engine, bool event) noexcept
    : elements_(event ? engine.elements() : nullptr) {
    if (elements_) {
        previous_ = elements_->set_rehearsing(true);
    }
}

MaybeInHandler::~MaybeInHandler() {
    if (elements_) {
        elements_->set_rehearsing(previous_);
    }
}

double number_argument(lua_State *state, int index, const Expected &expected, bool whole) {
    int is_number = 0;
    const double value = lua_tonumberx(state, index, &is_number);
    if (is_number == 0 || !std::isfinite(value) || (whole && value != std::floor(value))) {
        wrong_type(state, index, expected, whole ? "a whole number" : "a number");
    }
    if (value < expected.low || value > expected.high) {
        std::string range;
        if (std::isinf(expected.high)) {
            range = number_text(expected.low) + " or more";
        } else if (std::isinf(expected.low)) {
            range = number_text(expected.high) + " or less";
        } else {
            range = "from " + number_text(expected.low) + " to " + number_text(expected.high);
        }
        wrong_type(state, index, expected, range);
    }
    return value;
}

unsigned choice_argument(lua_State *state, int index, const Expected &expected,
                         std::string_view what, std::string_view choices) {
    if (lua_type(state, index) != LUA_TSTRING) {
        wrong_type(state, index, expected, "a " + std::string(what) + ", which is a string");
    }
    const std::string word = lua_tostring(state, index);
    Suggestion suggestion(word);
    std::string all;
    unsigned number = 0;
    for (auto rest = choices; !rest.empty(); ++number) {
        const auto choice = next_word(rest);
        if (choice == word) {
            return number;
        }
        suggestion.consider(choice);
        all += all.empty() ? "'" : rest.empty() ? " or '" : ", '";
        all += std::string(choice) + "'";
    }
    raise(state, {.message = running_function(state) + subject(expected) + " must be " + all +
                             ", got '" + word + "'",
                  .word = word,
                  .suggestion = std::string(suggestion.best())});
}

void push_choice(lua_State *state, std::string_view choices, unsigned number) {
    for (; number > 0; --number) {
        next_word(choices);
    }
    const auto choice = next_word(choices);
    lua_pushlstring(state, choice.data(), choice.size());
}

namespace {

constexpr int max_data_depth = 32;
constexpr std::size_t max_data_size = std::size_t{16} << 20;

// left: how much more there may be. A table can be in many places at once, so
// little in Lua can become a lot here.
Data read_data(lua_State *state, int index, const Expected &expected, std::size_t &left,
               int depth) {
    if (depth > max_data_depth) {
        wrong_type(state, index, expected, "a table that does not contain itself");
    }
    std::size_t size = 0;
    if (lua_type(state, index) == LUA_TSTRING) {
        lua_tolstring(state, index, &size);
    }
    size += sizeof(Data);
    if (size > left) {
        wrong_type(state, index, expected,
                   "at most " + std::to_string(max_data_size >> 20) + " MiB of data");
    }
    left -= size;
    luaL_checkstack(state, 4, nullptr);
    index = lua_absindex(state, index);
    switch (lua_type(state, index)) {
    case LUA_TNIL:
        return {};
    case LUA_TBOOLEAN:
        return {lua_toboolean(state, index) != 0};
    case LUA_TNUMBER:
        if (lua_isinteger(state, index)) {
            return {static_cast<std::int64_t>(lua_tointeger(state, index))};
        }
        return {number_argument(state, index, expected, false)};
    case LUA_TSTRING:
        return {argument<std::string>(state, index, expected)};
    case LUA_TTABLE:
        break;
    default:
        wrong_type(state, index, expected, "a plain value, or a table of plain values");
    }
    // luaL_len and pairs() rather than raw access, for tables from minnow.state.
    Data::List list;
    const auto count = luaL_len(state, index);
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_geti(state, index, i);
        list.push_back(read_data(state, -1, expected, left, depth + 1));
        lua_pop(state, 1);
    }
    Data::Table table;
    lua_getglobal(state, "pairs");
    lua_pushvalue(state, index);
    lua_call(state, 1, 3);
    for (;;) {
        lua_pushvalue(state, -3);
        lua_pushvalue(state, -3);
        lua_pushvalue(state, -3);
        lua_call(state, 2, 2);
        if (lua_isnil(state, -2)) {
            lua_pop(state, 5);
            break;
        }
        if (lua_type(state, -2) == LUA_TSTRING) {
            table.emplace_back(lua_tostring(state, -2),
                               read_data(state, -1, expected, left, depth + 1));
        } else if (!lua_isinteger(state, -2) || lua_tointeger(state, -2) < 1 ||
                   lua_tointeger(state, -2) > count) {
            wrong_type(state, index, expected, "a list without gaps or a table with names");
        }
        lua_pop(state, 1);
        lua_replace(state, -2);
    }
    if (!list.empty() && !table.empty()) {
        wrong_type(state, index, expected, "either a list or a table with names, not both");
    }
    if (!list.empty()) {
        return {std::move(list)};
    }
    return {std::move(table)};
}

} // namespace

Data data_argument(lua_State *state, int index, const Expected &expected) {
    std::size_t left = max_data_size;
    return read_data(state, index, expected, left, 0);
}

void push_data(lua_State *state, const Data &data) {
    luaL_checkstack(state, 4, "data is nested too deeply");
    std::visit(
        [&]<typename T>(const T &value) {
            if constexpr (std::same_as<T, std::monostate>) {
                lua_pushnil(state);
            } else if constexpr (std::same_as<T, Data::Table>) {
                lua_createtable(state, 0, static_cast<int>(value.size()));
                for (const auto &[name, entry] : value) {
                    push(state, name);
                    push_data(state, entry);
                    lua_rawset(state, -3);
                }
            } else {
                push(state, value);
            }
        },
        data.value);
}

void check_count(lua_State *state, int most) {
    if (lua_gettop(state) > most) {
        raise(state, {.message = running_function(state) + "too many arguments"});
    }
}

Callback::Callback(lua_State *state, int index, std::string_view role)
    : engine_(Engine::from(state).self()), role_(role) {
    lua_pushvalue(state, index);
    function_ = Reference(state);
    std::tie(file_, line_) = (*engine_)->place(state);
    function_name_ = running_function(state);
    function_name_.resize(function_name_.size() - std::min<std::size_t>(function_name_.size(), 2));
}

Callback::~Callback() {
    if (*engine_) {
        function_.release((*engine_)->state());
    }
}

void Callback::call(const std::function<int(lua_State *)> &push_arguments) const {
    auto *engine = *engine_;
    if (!engine) {
        return;
    }
    const Untracked untracked;
    const Engine::InScope scope(*engine, engine->config_scope());
    const Origin origin{.role = role_, .element = function_name_, .file = file_, .line = line_};
    engine->protect(origin, [&](lua_State *state) {
        function_.push(state);
        lua_call(state, push_arguments(state), 0);
    });
}

OptionReader::OptionReader(lua_State *state, int index, std::string_view names,
                           std::string_view synonyms)
    : state_(state), index_(index) {
    if (lua_isnoneornil(state, index)) {
        lua_settop(state, std::max(lua_gettop(state), index));
        lua_newtable(state);
        lua_replace(state, index);
    }
    if (!lua_istable(state, index)) {
        wrong_type(state, index, {.name = "options"}, "a table with named options");
    }
    top_ = lua_gettop(state);
    for (lua_pushnil(state); lua_next(state, index) != 0; lua_pop(state, 1)) {
        if (lua_type(state, -2) != LUA_TSTRING) {
            raise(state,
                  {.message = running_function(state) + "every option needs a name, such as '" +
                              std::string(names.substr(0, names.find('|'))) + " = ...'"});
        }
        const std::string name = lua_tostring(state, -2);
        Suggestion suggestion(name);
        bool known = false;
        for (auto rest = names; !rest.empty();) {
            const auto word = next_word(rest);
            known = known || word == name;
            suggestion.consider(word);
        }
        if (known) {
            continue;
        }
        for (auto rest = synonyms; !rest.empty();) {
            const auto entry = next_word(rest);
            const auto middle = entry.find('=');
            suggestion.consider(entry.substr(0, middle), entry.substr(middle + 1));
        }
        auto owner = running_function(state);
        owner.resize(owner.size() - 2);
        raise(state, {.message = "Unknown option '" + name + "' for " + owner + "." +
                                 suggestion.question(),
                      .word = name,
                      .suggestion = std::string(suggestion.best()),
                      .call = running_name(state)});
    }
}

bool OptionReader::find(std::string_view name, bool required) {
    lua_pushlstring(state_, name.data(), name.size());
    if (lua_gettable(state_, index_) != LUA_TNIL) {
        return true;
    }
    if (required) {
        raise(state_, {.message = running_function(state_) + "the option '" + std::string(name) +
                                  "' is missing"});
    }
    return false;
}

} // namespace minnow::script
