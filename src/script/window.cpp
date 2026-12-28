#include "script/window.hpp"

#include "script/suggest.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace minnow::script {
namespace {

constexpr Source::Field open_field = api::WindowHandle::is_open_field;
constexpr Source::Field dismissed_field = open_field + 1;
constexpr Source::Field defaults_field = open_field + 2;

// Options that every kind of window has, besides those of elements.
constexpr std::string_view shared_names = "id|content|open|on_open|on_close";
constexpr std::string_view shared_synonyms =
    "child=content|children=content|body=content|render=content|visible=open|show=open|"
    "shown=open|on_dismiss=on_close|on_closed=on_close";

const WindowType &info(WindowKind kind) {
    return window_types[static_cast<std::size_t>(kind)];
}

std::string_view next_word(std::string_view &rest) {
    const auto word = rest.substr(0, rest.find('|'));
    rest.remove_prefix(std::min(word.size() + 1, rest.size()));
    return word;
}

int position_in(std::string_view names, std::string_view name) {
    for (int i = 0; !names.empty(); ++i) {
        if (next_word(names) == name) {
            return i;
        }
    }
    return -1;
}

Window::Options initial(WindowKind kind) {
    switch (kind) {
    case WindowKind::bar:
        return api::BarOptions{};
    case WindowKind::panel:
        return api::PanelOptions{};
    case WindowKind::popup:
        return api::PopupOptions{};
    case WindowKind::lock_screen:
        return api::LockScreenOptions{};
    case WindowKind::mistakes:
        return api::MistakesOptions{};
    case WindowKind::window:
        break;
    }
    return api::WindowOptions{};
}

// Reads the value on top of the stack, and returns what is wrong with it.
std::optional<Fault> read_member(Engine &engine, unsigned member, Window::Options &into) {
    auto *state = engine.state();
    lua_pushvalue(state, -1);
    Reference value(state);
    auto fault = engine.attempt([&](lua_State *inner) {
        value.push(inner);
        std::visit([&](auto &options) { read_option(inner, 1, options, member); }, into);
    });
    value.release(state);
    return fault;
}

} // namespace

bool is_window_option(WindowKind kind, std::string_view name) noexcept {
    return in_list(info(kind).options, name);
}

std::optional<Fault> Window::check_option(Engine &engine, WindowKind kind,
                                          std::string_view option) {
    auto options = initial(kind);
    return read_member(engine, static_cast<unsigned>(position_in(info(kind).options, option)),
                       options);
}

Window::Options Window::defaults(Elements *elements, WindowKind kind) {
    auto options = initial(kind);
    if (!elements || !elements->window_defaults(kind)) {
        return options;
    }
    auto &engine = elements->engine();
    auto *state = engine.state();
    const Untracked untracked;
    const Engine::ReadOnly read_only(engine);
    lua_checkstack(state, 8);
    const int top = lua_gettop(state);
    elements->window_defaults(kind).push(state);
    unsigned member = 0;
    for (std::string_view rest = info(kind).options; !rest.empty(); ++member) {
        const std::string name(next_word(rest));
        const int type = lua_getfield(state, top + 1, name.c_str());
        const auto [file, line] = type == LUA_TFUNCTION ? engine.place_of_function(state)
                                                        : std::pair<std::uint16_t, std::uint32_t>();
        const Origin origin{
            .role = name, .element = "ui.defaults", .file = file, .line = line, .repeats = true};
        if (type == LUA_TFUNCTION && !engine.call(0, 1, origin)) {
            continue;
        }
        if (!lua_isnil(state, -1)) {
            if (auto fault = read_member(engine, member, options)) {
                fault->word = name;
                fault->call.clear(); // the function can be far below the call
                engine.complain(origin, std::move(*fault));
            }
        }
        lua_pop(state, 1);
    }
    lua_settop(state, top);
    return options;
}

// Follows the options that are functions, and tells the host.
class Window::Update final : public Effect {
  public:
    explicit Update(Window &window) : window_(window) {}

  private:
    void run() override { window_.update(); }
    Window &window_;
};

Window::Window(Elements &elements, lua_State *state, WindowKind kind)
    : elements_(elements), options_(initial(kind)),
      open_(kind == WindowKind::bar || kind == WindowKind::lock_screen) {
    std::tie(file_, line_) = elements.engine().place(state);
    lua_checkstack(state, 20);
    lua_pushvalue(state, 1);
    table_ = Reference(state);
    choose_id(state, 1);
    check_names(state, 1);
    read_options(state, options_);
    read_handlers(state, 1);
    elements_.windows.push_back(this);
    scope_.add<Update>(*this);
}

Window::~Window() {
    Window::retire();
    auto *state = elements_.engine().state();
    for (auto *reference : {&table_, &content_, &open_function_, &on_open_, &on_close_}) {
        reference->release(state);
    }
    for (auto &entry : dynamic_) {
        entry.function.release(state);
    }
}

void Window::retire() noexcept {
    scope_.clear();
    std::erase(elements_.windows, this);
    if (std::exchange(added_, false)) {
        elements_.engine().options().windows->removed(*this);
    }
}

Origin Window::origin(std::string_view role) const {
    return {.role = role,
            .element = window_name(kind()),
            .file = file_,
            .line = line_,
            .repeats = true};
}

void Window::complain(std::string message, std::string word, std::string suggestion) const {
    elements_.engine().complain(origin(), {.message = std::move(message),
                                           .word = std::move(word),
                                           .suggestion = std::move(suggestion),
                                           .call = info(kind()).name});
}

void Window::choose_id(lua_State *state, int table) {
    lua_getfield(state, table, "id");
    std::string wanted;
    if (lua_type(state, -1) == LUA_TSTRING) {
        wanted = lua_tostring(state, -1);
    } else if (!lua_isnil(state, -1)) {
        complain("'id' must be a string, such as \"main\"", "id");
    }
    lua_pop(state, 1);
    const bool given = !wanted.empty();
    if (!given) {
        wanted = info(kind()).name;
    }
    id_ = wanted;
    for (int number = 2; const auto *other = elements_.find_window(id_); ++number) {
        // A window in a loop, or in content that exists once for each monitor.
        const bool same_place = other->file_ == file_ && other->line_ == line_;
        if (given && !same_place && number == 2) {
            complain("there is already a window with the id '" + wanted + "'", wanted);
        }
        id_ = wanted + "-" + std::to_string(number);
    }
}

void Window::check_names(lua_State *state, int table) const {
    const std::string name(window_name(kind()));
    bool has_entries = false;
    for (lua_pushnil(state); lua_next(state, table) != 0; lua_pop(state, 1)) {
        if (lua_type(state, -2) != LUA_TSTRING) {
            has_entries = true;
            continue;
        }
        const std::string option = lua_tostring(state, -2);
        if (position_in(shared_names, option) >= 0 ||
            position_in(info(kind()).options, option) >= 0 ||
            position_in(window_properties, option) >= 0) {
            continue;
        }
        Suggestion suggestion(option);
        suggestion.consider_all(shared_names);
        suggestion.consider_all(info(kind()).options);
        suggestion.consider_all(window_properties);
        const auto among = [](std::string_view names) {
            return [names](std::string_view name) { return in_list(names, name); };
        };
        suggestion.consider_synonyms(shared_synonyms, among(shared_names));
        suggestion.consider_synonyms(info(kind()).synonyms, among(info(kind()).options));
        suggestion.consider_synonyms(property_synonyms, among(window_properties));
        std::string message = "Unknown option '" + option + "' for " + name + ".";
        if (suggestion.best().empty() && ui::find_prop(option)) {
            message += " It is for elements, so give it to one in 'content'";
        } else {
            message += suggestion.question();
        }
        complain(std::move(message), option, std::string(suggestion.best()));
    }
    lua_getfield(state, table, "content");
    const bool missing = lua_isnil(state, -1);
    lua_pop(state, 1);
    if (has_entries || missing) {
        complain(name +
                     (has_entries ? " cannot have elements directly inside. Return them from "
                                    "'content': "
                                  : " needs 'content', a function that returns an element: ") +
                     "content = function() return ui.row { ... } end",
                 {});
    }
}

// Takes over the value on top of the stack, and leaves it there.
void Window::read(unsigned member, Options &into) const {
    if (const auto fault = read_member(elements_.engine(), member, into)) {
        auto names = std::string_view(info(kind()).options);
        std::string_view option;
        for (unsigned i = 0; i <= member; ++i) {
            option = next_word(names);
        }
        complain(std::string(window_name(kind())) + ": " + fault->message,
                 fault->word.empty() ? std::string(option) : fault->word, fault->suggestion);
    }
}

// Each option from the window itself, or else from ui.defaults.
void Window::read_options(lua_State *state, Options &into) {
    for (auto &entry : dynamic_) {
        entry.function.release(state);
    }
    dynamic_.clear();
    const int top = lua_gettop(state);
    table_.push(state);
    const auto &defaults = elements_.window_defaults(kind());
    if (defaults) {
        defaults.push(state);
    }
    unsigned member = 0;
    for (std::string_view rest = info(kind()).options; !rest.empty(); ++member) {
        const std::string name(next_word(rest));
        int type = lua_getfield(state, top + 1, name.c_str());
        if (type == LUA_TNIL && defaults) {
            lua_pop(state, 1);
            type = lua_getfield(state, top + 2, name.c_str());
        }
        if (type == LUA_TFUNCTION) {
            dynamic_.push_back({member, Reference(state)});
            continue;
        }
        if (type != LUA_TNIL) {
            read(member, into);
        }
        lua_pop(state, 1);
    }
    lua_settop(state, top);
}

void Window::defaults_changed() noexcept {
    stale_ = true;
    changed(defaults_field);
}

void Window::read_handlers(lua_State *state, int table) {
    const auto take_function = [&](const char *name, Reference &into) {
        const int type = lua_getfield(state, table, name);
        if (type == LUA_TFUNCTION) {
            into = Reference(state);
            return;
        }
        if (type != LUA_TNIL) {
            complain("'" + std::string(name) + "' must be a function", name);
        }
        lua_pop(state, 1);
    };
    take_function("on_open", on_open_);
    take_function("on_close", on_close_);
    const int open = lua_getfield(state, table, "open");
    if (open == LUA_TFUNCTION) {
        open_function_ = Reference(state);
        open_ = false;
    } else {
        if (open == LUA_TBOOLEAN) {
            open_ = lua_toboolean(state, -1) != 0;
        } else if (open != LUA_TNIL) {
            complain("'open' must be true, false or a function", "open");
        }
        lua_pop(state, 1);
    }
    const int content = lua_getfield(state, table, "content");
    if (content != LUA_TNIL && content != LUA_TFUNCTION && content != LUA_TUSERDATA) {
        complain("'content' must be a function that returns an element: "
                 "content = function() return ui.row { ... } end",
                 "content");
        lua_pop(state, 1);
        lua_pushnil(state);
    }
    content_ = Reference(state);
}

bool Window::is_open() {
    Source::read(open_field);
    return open_;
}

Result<void> Window::set_open(bool open) {
    if (open_function_) {
        return failure("the option 'open' of '" + id_ +
                       "' is a function, so it alone decides. Change what it reads instead");
    }
    if (open && kind() == WindowKind::popup) {
        if (std::get<api::PopupOptions>(options_).attach_to.empty() && !elements_.in_handler()) {
            return failure("the popup '" + id_ +
                           "' appears next to the element whose handler opens it. To open it from "
                           "anywhere else, set 'attach_to' to the 'id' of an element");
        }
    }
    if (open) {
        opened_at_ = elements_.current();
    }
    if (std::exchange(open_, open) != open) {
        changed(open_field);
    }
    return {};
}

Result<void> Window::open() {
    return set_open(true);
}

Result<void> Window::close() {
    return set_open(false);
}

Result<void> Window::toggle() {
    return set_open(!open_);
}

void Window::dismiss() {
    if (!open_) {
        return;
    }
    if (open_function_) {
        dismissed_ = true;
        changed(dismissed_field);
        notify(on_close_, "on_close");
    } else {
        static_cast<void>(set_open(false));
    }
}

void Window::try_options() {
    const Untracked untracked;
    trying_ = true;
    update();
    trying_ = false;
}

bool Window::moves() const noexcept {
    return std::ranges::any_of(dynamic_, [this](const Dynamic &entry) {
        auto names = std::string_view(info(kind()).options);
        std::string_view option;
        for (unsigned i = 0; i <= entry.member; ++i) {
            option = next_word(names);
        }
        return option == "attach_to";
    });
}

ui::Node *Window::anchor() const {
    const auto *popup = std::get_if<api::PopupOptions>(&options_);
    if (popup && !popup->attach_to.empty()) {
        return elements_.find(popup->attach_to);
    }
    return elements_.context().find(opened_at_);
}

ui::Node *Window::opener() const {
    return elements_.context().find(opened_at_);
}

void Window::notify(const Reference &handler, std::string_view name) const {
    if (!handler) {
        return;
    }
    auto &engine = elements_.engine();
    const Untracked untracked;
    const Engine::InScope scope(engine, engine.config_scope());
    lua_checkstack(engine.state(), 4);
    handler.push(engine.state());
    engine.call(0, 0, origin(name));
}

void Window::update() {
    auto &engine = elements_.engine();
    auto *state = engine.state();
    lua_checkstack(state, 8);
    Source::read(defaults_field);
    auto next = options_;
    bool open = open_;
    {
        const Engine::ReadOnly read_only(engine);
        if (open_function_ && !trying_) {
            Source::read(dismissed_field);
            open_function_.push(state);
            if (engine.call(0, 1, origin("open"))) {
                open = lua_toboolean(state, -1) != 0;
                lua_pop(state, 1);
            }
        } else {
            Source::read(open_field);
        }
        // What a closed window shows may not exist any more.
        if (open || trying_) {
            if (std::exchange(stale_, false)) {
                next = initial(kind());
                read_options(state, next);
            }
            for (const auto &[member, function] : dynamic_) {
                function.push(state);
                if (engine.call(0, 1, origin())) {
                    read(member, next);
                    lua_pop(state, 1);
                }
            }
        }
    }
    auto &host = *engine.options().windows;
    const bool was_open = std::exchange(shown_, open);
    if (open_function_ && open && !was_open) {
        opened_at_ = elements_.recent();
    }
    if (was_open != open) {
        // The host closes it later, and it may fade out for a while.
        elements_.pause(*this, !open);
    }
    if (std::exchange(open_, open) != open) {
        changed(open_field);
    }
    const bool other_options = next != options_;
    options_ = std::move(next);
    if (!std::exchange(added_, true)) {
        host.added(*this);
    } else if (other_options || was_open != open) {
        host.changed(*this);
    }
    const bool told = std::exchange(dismissed_, false);
    if (open && !was_open) {
        notify(on_open_, "on_open");
    } else if (!open && was_open && !told) {
        notify(on_close_, "on_close");
    }
}

std::unique_ptr<Content> Window::fill(ui::Node &root,
                                      std::function<int(lua_State *)> push_monitor) const {
    return std::make_unique<Content>(elements_, *this, root, table_, window_properties, content_,
                                     origin(), std::move(push_monitor));
}

int make_window(lua_State *state, WindowKind kind) {
    check_count(state, 1);
    const std::string name(window_name(kind));
    if (!lua_istable(state, 1)) {
        raise(state, {.message = name + " needs a table: " + name +
                                 " { content = function() return ui.row { ... } end }"});
    }
    auto &engine = Engine::from(state);
    auto *elements = engine.elements();
    if (!elements || !engine.options().windows) {
        raise(state, {.message = name + " cannot show anything here, because there is no screen"});
    }
    push_object(state, WindowHandle_type, &engine.scope().add<Window>(*elements, state, kind));
    return 1;
}

} // namespace minnow::script
