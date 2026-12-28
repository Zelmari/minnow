#include "script/engine.hpp"

#include "base/files.hpp"
#include "script/binding.hpp"
#include "script/element.hpp"
#include "script/sandbox.hpp"
#include "script/state.hpp"
#include "script/suggest.hpp"
#include "script/watchdog.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <ranges>
#include <sys/random.h>
#include <sys/stat.h>

namespace minnow::script {

namespace {

constexpr std::size_t max_file_size = std::size_t{4} << 20;

// An error has the name that a config uses, without the folder.
Result<std::string> read_file(const std::string &path, const std::string &name) {
    auto text = minnow::read_file(path, max_file_size);
    if (!text) {
        auto &message = text.error().message;
        message.replace(message.find(path), path.size(), name);
    }
    return text;
}

// Splits "bar.lua:12: message".
bool take_place(std::string &message, const std::vector<std::string> &files, Problem &problem) {
    for (const auto &file : files) {
        if (file.empty() || !message.starts_with(file) || message.size() <= file.size() + 1 ||
            message[file.size()] != ':') {
            continue;
        }
        const char *begin = message.data() + file.size() + 1;
        const auto [end, error] =
            std::from_chars(begin, message.data() + message.size(), problem.line);
        if (error == std::errc{} && std::string_view(end).starts_with(": ")) {
            problem.file = file;
            message.erase(0, static_cast<std::size_t>(end - message.data()) + 2);
            return true;
        }
    }
    return false;
}

struct Reader {
    std::array<std::string_view, 2> parts;
    std::size_t next = 0;
    static const char *read(lua_State *, void *data, std::size_t *size) {
        auto &reader = *static_cast<Reader *>(data);
        while (reader.next < reader.parts.size()) {
            const auto part = reader.parts[reader.next++];
            if (!part.empty()) {
                *size = part.size();
                return part.data();
            }
        }
        *size = 0;
        return nullptr;
    }
};

} // namespace

std::string Origin::text(const Engine &engine) const {
    std::string result;
    if (!role.empty()) {
        result = "in " + std::string(role);
        if (!element.empty()) {
            result += " of " + std::string(element);
        }
    }
    if (file != 0) {
        result += result.empty() ? "at " : " at ";
        result += engine.file_name(file);
        if (line != 0) {
            result += ':' + std::to_string(line);
        }
    }
    return result;
}

Engine::Engine(Options options) noexcept : options_(std::move(options)) {}

Result<std::unique_ptr<Engine>> Engine::create(Options options) {
    std::unique_ptr<Engine> engine(new Engine(std::move(options)));
    unsigned seed = 0;
    if (getrandom(&seed, sizeof(seed), GRND_NONBLOCK) != sizeof(seed)) {
        seed = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(engine.get()));
    }
    engine->state_ = lua_newstate(allocate, engine.get(), seed);
    if (!engine->state_) {
        return failure("Could not start Lua: out of memory");
    }
    *static_cast<Engine **>(lua_getextraspace(engine->state_)) = engine.get();
    bool opened = false;
    lua_atpanic(engine->state_, [](lua_State *state) {
        std::fprintf(stderr, "minnow: Lua error outside of a call: %s\n", lua_tostring(state, -1));
        return 0;
    });
    engine->protect({}, [&](lua_State *state) {
        engine->globals_ = Sandbox::open(state);
        state::open(state);
        open_require(state);
        opened = true;
    });
    if (!opened) {
        return failure("Could not start Lua");
    }
    if (engine->options_.elements) {
        engine->elements_ = std::make_unique<Elements>(*engine, *engine->options_.elements);
    }
    return engine;
}

Engine::~Engine() {
    config_scope_.clear();
    elements_.reset();
    rehearsals_.clear();
    if (self_) {
        *self_ = nullptr;
    }
    if (state_) {
        lua_close(state_);
    }
}

void *Engine::allocate(void *engine, void *block, std::size_t old_size,
                       std::size_t new_size) noexcept {
    auto &self = *static_cast<Engine *>(engine);
    if (!block) {
        old_size = 0; // then it says what kind of object this is
    }
    if (new_size == 0) {
        std::free(block);
        self.memory_ -= old_size;
        return nullptr;
    }
    // Only code of the config is refused memory, because only there it is an
    // error that can be caught.
    if (self.calls_ > 0 && new_size > old_size &&
        self.memory_ + (new_size - old_size) > self.options_.memory_limit) {
        return nullptr;
    }
    void *result = std::realloc(block, new_size);
    if (result) {
        self.memory_ += new_size - old_size;
    }
    return result;
}

std::uint16_t Engine::file_number(std::string_view name) {
    const auto found = std::ranges::find(files_, name);
    if (found == files_.end()) {
        if (files_.size() > UINT16_MAX) {
            return 0;
        }
        files_.emplace_back(name);
        return static_cast<std::uint16_t>(files_.size() - 1);
    }
    return static_cast<std::uint16_t>(found - files_.begin());
}

std::string Engine::place_name(std::uint16_t file, std::uint32_t line) const {
    return std::string(file_name(file)) + ":" + std::to_string(line);
}

std::string_view Engine::file_name(std::uint16_t number) const noexcept {
    return number < files_.size() ? std::string_view(files_[number]) : std::string_view{};
}

std::pair<std::uint16_t, std::uint32_t> Engine::place(lua_State *state) {
    lua_Debug info;
    for (int level = 0; lua_getstack(state, level, &info) != 0; ++level) {
        lua_getinfo(state, "Sl", &info);
        if (info.currentline > 0) {
            return {file_number(info.source + (*info.source == '@' ? 1 : 0)),
                    static_cast<std::uint32_t>(info.currentline)};
        }
    }
    return {0, 0};
}

std::pair<std::uint16_t, std::uint32_t> Engine::place_of_function(lua_State *state) {
    lua_Debug info;
    lua_pushvalue(state, -1);
    lua_getinfo(state, ">S", &info);
    if (info.linedefined <= 0) {
        return {0, 0}; // one of Lua itself
    }
    return {file_number(info.source + (*info.source == '@' ? 1 : 0)),
            static_cast<std::uint32_t>(info.linedefined)};
}

int Engine::load(lua_State *state, std::string_view text, const std::string &name) {
    file_number(name);
    if (text.starts_with("\xEF\xBB\xBF")) {
        text.remove_prefix(3);
    }
    std::string wrong_names;
    int undeclared = 0;
    for (;;) {
        // The declaration makes every other global name an error. It has no line
        // break, so that line numbers stay right.
        const auto declaration = "global <const> " + globals_ + "; " +
                                 (wrong_names.empty() ? "" : "global " + wrong_names + "; ");
        Reader reader{.parts = {declaration, text}};
        const int status = lua_load(state, Reader::read, &reader, ("@" + name).c_str(), "t");
        if (status == LUA_OK) {
            if (undeclared == 0) {
                return LUA_OK;
            }
            lua_pushliteral(state, "");
            return LUA_ERRSYNTAX;
        }
        if (status != LUA_ERRSYNTAX) {
            return status;
        }
        // Go on after a wrong name, to report all of them.
        constexpr std::string_view before = "variable '", after = "' not declared";
        const std::string message = lua_tostring(state, -1);
        const auto begin = message.find(before);
        if (begin == std::string::npos || !message.ends_with(after) || ++undeclared > 20) {
            return status;
        }
        lua_pop(state, 1);
        const auto word = message.substr(begin + before.size(),
                                         message.size() - begin - before.size() - after.size());
        finish(LUA_ERRSYNTAX, {}, message);
        wrong_names += (wrong_names.empty() ? "" : ",") + word;
    }
}

bool Engine::has_file(const std::string &name) const {
    if (std::ranges::any_of(texts_, [&](const auto &entry) { return entry.first == name; })) {
        return true;
    }
    struct stat info{};
    return stat((options_.folder + "/" + name).c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

Result<std::string> Engine::read(const std::string &name) const {
    const auto given = std::ranges::find(texts_, name, &std::pair<std::string, std::string>::first);
    if (given != texts_.end()) {
        return given->second;
    }
    if (options_.reading) {
        options_.reading(name);
    }
    return read_file(options_.folder + "/" + name, name);
}

void Engine::push_file(lua_State *state, const std::string &name) {
    const auto text = read(name);
    if (!text) {
        raise(state, {.message = text.error().message});
    }
    if (load(state, *text, name) != LUA_OK) {
        if (lua_rawlen(state, -1) == 0) {
            raise(state, {.message = name + " has mistakes", .silent = true});
        }
        syntax_message_ = lua_tostring(state, -1);
        lua_error(state);
    }
}

bool Engine::run_file(const std::string &name) {
    const auto text = read(name);
    if (!text) {
        report({.file = {}, .message = text.error().message, .suggestion = {}, .trace = {}});
        return false;
    }
    return run(*text, name);
}

bool Engine::run_text(std::string_view text, const std::string &name) {
    add_text(text, name);
    return run(text, name);
}

void Engine::add_text(std::string_view text, const std::string &name) {
    std::erase_if(texts_, [&](const auto &entry) { return entry.first == name; });
    texts_.emplace_back(name, text);
}

bool Engine::run(std::string_view text, const std::string &name) {
    if (const int status = load(state_, text, name); status != LUA_OK) {
        const std::string message = lua_tostring(state_, -1);
        lua_pop(state_, 1);
        if (!message.empty()) {
            finish(status, {}, message);
        }
        return false;
    }
    const bool previous = std::exchange(loading_, true);
    const bool worked = call(0, 0, {});
    loading_ = previous;
    return worked;
}

void Engine::check_read(lua_State *state, const std::string &name, bool from_module) {
    const auto *reader = Reactor::current();
    std::string message;
    if (loading_ && !reader && from_module) {
        message = name +
                  " is read only once here, while the config loads, and often before its "
                  "value is known. Read it inside of a function, so that it stays up to date";
    } else if (reader && reader == maker_) {
        message = name + " is read while 'content' runs, so the whole content is made again each "
                         "time it changes. To update only one option, give that option a function: "
                         "function() return ... end";
    } else {
        return;
    }
    const auto [file, line] = place(state);
    complain({.file = file, .line = line, .repeats = true}, {.message = std::move(message)},
             Problem::Severity::warning);
}

int Engine::handle_error(lua_State *state) {
    auto &engine = from(state);
    if (const char *text = lua_tostring(state, 1); text && engine.traced_message_ == text) {
        return 1; // passed on by require
    }
    engine.trace_.clear();
    constexpr std::size_t longest_trace = 12;
    lua_Debug info;
    for (int level = 1; lua_getstack(state, level, &info) != 0; ++level) {
        lua_getinfo(state, "Sln", &info);
        if (info.currentline <= 0) {
            continue;
        }
        if (engine.trace_.size() == longest_trace) {
            engine.trace_.emplace_back("...");
            break;
        }
        auto entry = "at " + std::string(info.short_src) + ":" + std::to_string(info.currentline);
        if (info.name && std::string_view(info.what) != "main") {
            entry += " in function '" + std::string(info.name) + "'";
        }
        engine.trace_.push_back(std::move(entry));
    }
    if (lua_type(state, 1) != LUA_TSTRING) {
        luaL_tolstring(state, 1, nullptr);
    }
    engine.traced_message_ = lua_tostring(state, -1);
    return 1;
}

bool Engine::call(int arguments, int results, const Origin &origin) {
    const int handler = lua_gettop(state_) - arguments;
    lua_pushcfunction(state_, handle_error);
    lua_insert(state_, handler);
    int status;
    {
        const watchdog::Guard guard(state_, options_.time_limit);
        ++calls_;
        status = lua_pcall(state_, arguments, results, handler);
        --calls_;
    }
    lua_remove(state_, handler);
    if (status == LUA_OK) {
        return true;
    }
    const char *text = lua_tostring(state_, -1);
    const std::string message = text ? text : "unknown error";
    lua_pop(state_, 1);
    finish(status, origin, message);
    return false;
}

namespace {

void push_work(lua_State *state, const std::function<void(lua_State *)> &work) {
    lua_checkstack(state, LUA_MINSTACK);
    lua_pushcfunction(state, [](lua_State *inner) {
        const auto &function =
            *static_cast<const std::function<void(lua_State *)> *>(lua_touserdata(inner, 1));
        lua_settop(inner, 0);
        function(inner);
        return 0;
    });
    lua_pushlightuserdata(state, const_cast<std::function<void(lua_State *)> *>(&work));
}

} // namespace

bool Engine::protect(const Origin &origin, const std::function<void(lua_State *)> &work) {
    push_work(state_, work);
    return call(1, 0, origin);
}

std::optional<Fault> Engine::attempt(const std::function<void(lua_State *)> &work) {
    push_work(state_, work);
    if (lua_pcall(state_, 1, 0, 0) == LUA_OK) {
        return std::nullopt;
    }
    const char *text = lua_tostring(state_, -1);
    Fault fault{.message = text ? text : "unknown error"};
    lua_pop(state_, 1);
    if (const auto raised = std::exchange(fault_, nullptr);
        raised && raised->message == fault.message) {
        fault = std::move(*raised);
    }
    return fault;
}

void Engine::finish(int status, const Origin &origin, std::string message) {
    Problem problem;
    const auto fault = std::exchange(fault_, nullptr);
    const bool known = fault && message == fault->message;
    traced_message_.clear();
    last_message_ = message;
    if ((known && fault->silent) || message.empty() || (doubt_ && !known)) {
        trace_.clear();
        return;
    }
    problem.trace = std::exchange(trace_, {});
    if (status == LUA_ERRMEM) {
        message = "this needs more than " + std::to_string(options_.memory_limit >> 20) +
                  " MiB of memory. Look for a table or text that keeps growing";
        problem.trace.clear();
    }
    if (!take_place(message, files_, problem) && !problem.trace.empty()) {
        // Errors with a value instead of a text, and errors in C functions.
        auto first = problem.trace.front().substr(3) + ": ";
        first.erase(std::min(first.find(" in function"), first.size() - 2));
        first += ": ";
        take_place(first, files_, problem);
    }
    if (problem.file.empty()) {
        problem.file = file_name(origin.file);
        problem.line = static_cast<int>(origin.line);
    }
    if (auto place = origin.text(*this); !place.empty()) {
        problem.trace.push_back(std::move(place));
    }
    problem.message = std::move(message);
    problem.raised = status == LUA_ERRRUN && !known && last_message_ != syntax_message_;
    const auto text = source(problem.file);
    if (!left_out_.empty() && !known && problem.message.contains("nil")) {
        problem.message = left_out_ + " can be nil, and then this fails: " + problem.message;
    }
    if (known) {
        problem.suggestion = fault->suggestion;
        locate_option(problem, text, fault->call, fault->word);
    } else {
        explain(problem, text);
    }
    if ((!origin.repeats || is_new(problem)) && (!origin.event || !was_recent(problem))) {
        report(std::move(problem));
    }
}

bool Engine::was_recent(const Problem &problem) {
    constexpr std::size_t most = 32;
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(recent_,
                  [&](const Recent &entry) { return now - entry.time >= options_.same_problem; });
    const auto hash = std::hash<std::string>{}(problem.text());
    if (std::ranges::contains(recent_, hash, &Recent::hash)) {
        return true;
    }
    if (recent_.size() == most) {
        recent_.erase(recent_.begin());
    }
    recent_.push_back({hash, now});
    return false;
}

bool Engine::is_new(const Problem &problem) {
    constexpr std::size_t most = 200;
    const auto hash = std::hash<std::string>{}(problem.text());
    if (reported_.size() == most || std::ranges::contains(reported_, hash)) {
        return false;
    }
    reported_.push_back(hash);
    return true;
}

void Engine::complain(const Origin &origin, Fault fault, Problem::Severity severity) {
    Problem problem{.severity = severity,
                    .file = std::string(file_name(origin.file)),
                    .line = static_cast<int>(origin.line),
                    .message = std::move(fault.message),
                    .suggestion = std::move(fault.suggestion),
                    .trace = {}};
    if (auto place = origin.text(*this); !place.empty()) {
        problem.trace.push_back(std::move(place));
    }
    if (!fault.word.empty()) {
        locate_option(problem, source(problem.file), fault.call, fault.word);
    }
    if (!origin.repeats || is_new(problem)) {
        report(std::move(problem));
    }
}

void Engine::rehearse_since(std::size_t count) {
    std::vector<std::function<void()>> late;
    std::ranges::move(rehearsals_ | std::views::drop(count), std::back_inserter(late));
    rehearsals_.resize(std::min(count, rehearsals_.size()));
    for (const auto &rehearsal : late) {
        rehearsal();
    }
}

Loop &Engine::loop() const noexcept {
    return options_.modules->loop();
}

bool Engine::add_command(const std::string &name, lua_State *state) {
    if (std::ranges::contains(commands_, name, &Command::name)) {
        return false;
    }
    const auto [file, line] = place(state);
    lua_pushvalue(state, 2);
    commands_.push_back({name, Reference(state), file, line});
    return true;
}

Engine::Setting *Engine::find_setting(const Type &type, unsigned member,
                                      const Source &source) const noexcept {
    const auto found = std::ranges::find_if(settings_, [&](const auto &setting) {
        return setting->type == &type && setting->member == member && setting->source() == &source;
    });
    return found == settings_.end() ? nullptr : found->get();
}

void Engine::remember_setting(const Type &type, unsigned member, Source &source) {
    if (find_setting(type, member, source)) {
        return;
    }
    std::erase_if(settings_, [](const auto &setting) { return !setting->source(); });
    settings_.push_back(std::unique_ptr<Setting>(
        type.module
            ? new Setting{&type, member, &source, Object::Handle()}
            : new Setting{&type, member, nullptr, Object::Handle(&static_cast<Object &>(source))}));
}

void Engine::reset_settings_of(const Engine &previous) const {
    for (const auto &setting : previous.settings_) {
        auto *source = setting->source();
        if (source && !find_setting(*setting->type, setting->member, *source)) {
            setting->type->reset(*source, setting->member);
        }
    }
}

std::vector<std::string> Engine::command_names() const {
    std::vector<std::string> names;
    for (const auto &command : commands_) {
        names.push_back(command.name);
    }
    return names;
}

Result<std::string> Engine::run_command(std::string_view name,
                                        const std::vector<std::string> &arguments) {
    const auto command = std::ranges::find(commands_, name, &Command::name);
    if (command == commands_.end()) {
        Suggestion suggestion(name);
        for (const auto &known : commands_) {
            suggestion.consider(known.name);
        }
        return failure("There is no command '" + std::string(name) + "'." + suggestion.question());
    }
    if (arguments.size() > 200 || lua_checkstack(state_, 210) == 0) {
        return failure("Too many arguments");
    }
    const Untracked untracked;
    command->function.push(state_);
    for (const auto &argument : arguments) {
        lua_pushlstring(state_, argument.data(), argument.size());
    }
    const auto role = "the command " + command->name;
    if (!call(static_cast<int>(arguments.size()), 1,
              {.role = role, .file = command->file, .line = command->line})) {
        return failure(last_message_);
    }
    const char *text = lua_tostring(state_, -1);
    std::string result = text ? text : "";
    lua_pop(state_, 1);
    return result;
}

std::string Engine::source(const std::string &file) const {
    for (const auto &[name, text] : texts_) {
        if (name == file) {
            return text;
        }
    }
    return file.empty() ? std::string{}
                        : read_file_in_time(options_.folder + "/" + file, max_file_size)
                              .value_or(std::string{});
}

namespace {

// The word between two texts, or nothing.
std::string_view between(std::string_view text, std::string_view before, std::string_view after) {
    const auto begin = text.find(before);
    if (begin == std::string_view::npos) {
        return {};
    }
    text.remove_prefix(begin + before.size());
    const auto end = text.find(after);
    return end == std::string_view::npos ? std::string_view{} : text.substr(0, end);
}

// Calls use(name) for everything declared with local or function.
void each_local(std::string_view source, const std::function<void(std::string_view)> &use) {
    const auto is_name = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_';
    };
    bool declaring = false;
    while (!source.empty()) {
        std::size_t size = 0;
        while (size < source.size() && is_name(source[size])) {
            ++size;
        }
        const auto word = source.substr(0, size);
        if (size == 0) {
            const char c = source.front();
            declaring = declaring && (c == ' ' || c == ',' || c == '(');
            source.remove_prefix(1);
            continue;
        }
        source.remove_prefix(size);
        if (word == "local" || word == "function" || word == "for") {
            declaring = true;
        } else if (word == "in" || word == "do") {
            declaring = false;
        } else if (declaring) {
            use(word);
        }
    }
}

} // namespace

void Engine::explain(Problem &problem, std::string_view source) const {
    auto &message = problem.message;
    if (message.find("stack overflow") != std::string::npos) {
        message = "this function keeps calling itself without an end (stack overflow)";
        return;
    }
    if (const auto name = std::string(between(message, "assign to const variable '", "'"));
        !name.empty()) {
        locate(problem, source, name);
        message = "'" + name +
                  "' belongs to Lua and cannot be changed. Pick another name and "
                  "declare it with local";
        return;
    }
    const auto name = std::string(between(message, "variable '", "' not declared"));
    if (name.empty()) {
        return;
    }
    locate(problem, source, name);
    message = "'" + name + "' is not declared.";
    if (const auto hint = Sandbox::hint(name); !hint.empty()) {
        message += " " + std::string(hint);
        return;
    }
    if (const auto *type = options_.modules->find(name)) {
        message += " Add this at the top: local " + name + " = require(\"" + type->module + "\")";
        return;
    }
    // What follows the name says whether it was meant to be a new variable.
    auto rest = source;
    for (int line = 1; line < problem.line && !rest.empty(); ++line) {
        rest.remove_prefix(std::min(rest.find('\n') + 1, rest.size()));
    }
    rest = rest.substr(0, rest.find('\n'));
    const auto column = static_cast<std::size_t>(std::max(problem.column - 1, 0));
    const auto before = rest.substr(0, std::min(column, rest.size()));
    rest.remove_prefix(std::min(column + name.size(), rest.size()));
    rest.remove_prefix(std::min(rest.find_first_not_of(' '), rest.size()));
    Suggestion suggestion(name);
    suggestion.consider_all(Sandbox::globals());
    each_local(source, [&](std::string_view word) {
        if (word != name) {
            suggestion.consider(word);
        }
    });
    if (!suggestion.best().empty()) {
        problem.suggestion = suggestion.best();
        message += suggestion.question();
    } else if (before.ends_with("function ")) {
        message += " Write 'local function " + name + "'.";
    } else if (rest.starts_with('=') && !rest.starts_with("==")) {
        message += " Write 'local " + name + " = ...' to make a new variable.";
    }
}

void Engine::report(Problem problem) {
    if (options_.problem) {
        options_.problem(problem);
    }
}

void Engine::report_once(Problem problem) {
    if (is_new(problem)) {
        report(std::move(problem));
    }
}

void Engine::log(Level level, std::string_view text) const {
    if (options_.log) {
        options_.log(level, text);
    }
}

void Engine::check_may_change(lua_State *state) const {
    if (read_only_) {
        raise(state,
              {.message =
                   "a function that shows a value may only read. Change values in an event such "
                   "as on_click, or in minnow.watch"});
    }
}

std::shared_ptr<Engine *> Engine::self() {
    if (!self_) {
        self_ = std::make_shared<Engine *>(this);
    }
    return self_;
}

void Engine::collect_garbage() {
    lua_gc(state_, LUA_GCCOLLECT);
}

void raise(lua_State *state, Fault fault) {
    luaL_where(state, 1);
    lua_pushlstring(state, fault.message.data(), fault.message.size());
    lua_concat(state, 2);
    fault.message = lua_tostring(state, -1);
    Engine::from(state).fault_ = std::make_unique<Fault>(std::move(fault));
    lua_error(state);
    std::abort(); // lua_error does not return, but is not declared so
}

} // namespace minnow::script
