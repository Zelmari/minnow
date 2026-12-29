#include "script/defaults.hpp"

#include "script/binding.hpp"
#include "script/message.hpp"
#include "script/suggest.hpp"
#include "script/types.hpp"
#include "script/value.hpp"
#include "script/window.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <utility>

namespace minnow::script {
namespace {

using ui::Prop;
using ui::State;
using Group = ui::Defaults::Group;

constexpr std::string_view function_name = "ui.defaults";
constexpr std::array value_tables{"shadow", "gradient", "change", "gpu", "window_pictures"};

// Options for all elements that are easier to find in the table for tooltips.
struct TooltipOption {
    std::string_view name;
    Prop prop;
};
constexpr std::array tooltip_options{
    TooltipOption{"delay", Prop::tooltip_delay},
    TooltipOption{"side", Prop::tooltip_side},
    TooltipOption{"distance", Prop::tooltip_distance},
};

// Reads the tables of one call of ui.defaults.
class Reader {
  public:
    Reader(Elements &elements, lua_State *state)
        : elements_(elements), engine_(elements.engine()), state_(state) {
        std::tie(file_, line_) = engine_.place(state);
    }

    void read(int table) {
        // First what other values in the same call are made with.
        for (const char *name : value_tables) {
            lua_pushstring(state_, name);
            if (lua_rawget(state_, table); lua_istable(state_, -1)) {
                read_value_table(name, lua_gettop(state_));
            }
            lua_pop(state_, 1);
        }
        for (lua_pushnil(state_); lua_next(state_, table) != 0; lua_pop(state_, 1)) {
            const std::string name =
                lua_type(state_, -2) == LUA_TSTRING ? lua_tostring(state_, -2) : std::string();
            if (name.empty()) {
                complain("ui.defaults takes one table for each kind of element: "
                         "ui.defaults { text = { size = 13 } }",
                         {});
            } else if (!lua_istable(state_, -1)) {
                complain("ui.defaults: '" + name + "' must be a table with options, got " +
                             shown_value(state_, -1),
                         name);
            } else if (!std::ranges::contains(value_tables, name)) {
                read_table(name, lua_gettop(state_));
            }
        }
        if (changing_) {
            elements_.changing_defaults->run_again();
        }
        elements_.defaults_changed();
    }

  private:
    void read_value_table(const std::string &name, int table) {
        auto parts = elements_.change_defaults().parts;
        if (const auto error = read_parts(state_, table, name, parts)) {
            return complain("ui.defaults: '" + name + "' " + error->message,
                            error->word.empty() ? name : error->word, error->suggestion);
        }
        elements_.change_defaults().parts = parts;
    }

    void read_table(const std::string &name, int table) {
        name_ = name;
        window_.reset();
        if (name == "all") {
            return read_options(table, Group::all(), State::normal);
        }
        if (const auto *type = ui::find_type(name)) {
            return read_options(table, *type, State::normal);
        }
        if (const auto *surface = ui::find_surface(name)) {
            window_ = find_window_kind(name);
            return read_options(table, *surface, State::normal);
        }
        Suggestion suggestion(name);
        suggestion.consider("all");
        for (const char *known : value_tables) {
            suggestion.consider(known);
        }
        for (std::size_t i = 0; i < ui::type_count; ++i) {
            suggestion.consider(ui::name(static_cast<ui::Type>(i)));
        }
        for (std::size_t i = 0; i < ui::surface_count; ++i) {
            suggestion.consider(ui::name(static_cast<ui::Surface>(i)));
        }
        complain("ui.defaults knows no element or window called '" + name + "'." +
                     suggestion.question(),
                 name, std::string(suggestion.best()));
    }

    // Whether this property can have a default here.
    bool allows(Group group, Prop prop, State state) const {
        if (!ui::is_common(prop) || !ui::allowed_in(prop, state)) {
            return false;
        }
        if (group == Group::all()) {
            return state != State::tooltip || ui::for_tooltip(prop);
        }
        if (const auto type = group.type()) {
            return accepts(prop, *type, state);
        }
        if (group == Group(ui::Surface::tooltip)) {
            return ui::for_tooltip(prop);
        }
        if (group == Group(ui::Surface::mistakes) && ui::for_tooltip(prop)) {
            return true;
        }
        return state == State::normal ? in_list(window_properties, ui::info(prop).name)
                                      : accepts(prop, ui::Type::column, state);
    }
    bool allows_state(Group group, const StateName &name, State state) const {
        return state == State::normal && group != Group(ui::Surface::tooltip) &&
               (!window_ || in_list(window_properties, ui::info(name.prop).name));
    }

    void read_options(int table, Group group, State state) {
        lua_checkstack(state_, 10);
        for (lua_pushnil(state_); lua_next(state_, table) != 0; lua_pop(state_, 1)) {
            if (lua_type(state_, -2) != LUA_TSTRING) {
                complain("ui.defaults: '" + name_ + "' has an entry without a name", name_);
                continue;
            }
            const std::string option = lua_tostring(state_, -2);
            if (window_ && state == State::normal && set_window_default(option)) {
                continue;
            }
            const auto *const named = std::ranges::find_if(state_names, [&](const auto &entry) {
                return ui::info(entry.prop).name == option;
            });
            if (named != state_names.end() && allows_state(group, *named, state)) {
                if (lua_istable(state_, -1)) {
                    read_options(lua_gettop(state_), group, named->state);
                } else {
                    complain("ui.defaults: '" + option + "' of '" + name_ +
                                 "' must be a table with options, got " + shown_value(state_, -1),
                             option);
                }
                continue;
            }
            if (group == Group(ui::Surface::tooltip)) {
                const auto *const short_name =
                    std::ranges::find(tooltip_options, option, &TooltipOption::name);
                if (short_name != tooltip_options.end()) {
                    set(Group::all(), short_name->prop, State::normal, option);
                    continue;
                }
            }
            if (const auto *prop = ui::find_prop(option); prop && allows(group, *prop, state)) {
                set(group, *prop, state, option);
            } else {
                unknown_option(option, group, state);
            }
        }
    }

    // Takes the value on top of the stack, and leaves it there.
    void set(Group group, Prop prop, State state, const std::string &option) {
        const ChangingDefaults::Place place{group, prop, state};
        if (elements_.changing_defaults) {
            elements_.changing_defaults->forget(place);
        }
        if (lua_isfunction(state_, -1)) {
            if (!elements_.changing_defaults) {
                elements_.changing_defaults =
                    &engine_.config_scope().add<ChangingDefaults>(elements_);
            }
            lua_pushvalue(state_, -1);
            elements_.changing_defaults->add(place, origin());
            changing_ = true;
            return;
        }
        auto value = read_value(state_, -1, prop, From::config);
        if (value) {
            if (prop == Prop::blur && value->number() > 0) {
                elements_.note_gpu({gpu::Feature::blur, engine_.place_name(file_, line_)});
                elements_.change_defaults().blur_place = engine_.place_name(file_, line_);
            }
            elements_.change_defaults().set(group, prop, std::move(*value), state);
            return;
        }
        const auto &error = value.error();
        complain("ui.defaults: '" + option + "' of '" + name_ + "' " + error.message,
                 error.word.empty() ? option : error.word, error.suggestion);
    }

    // The options that a window has besides those of elements, such as its
    // position. Returns false if this is none of them.
    bool set_window_default(const std::string &option) {
        if (*window_ == WindowKind::mistakes && option == "content") {
            set_message_content();
            return true;
        }
        if (!is_window_option(*window_, option)) {
            return false;
        }
        lua_pushvalue(state_, -1);
        if (const auto fault = elements_.set_window_default(*window_, option)) {
            complain("ui.defaults: " + fault->message, fault->word.empty() ? option : fault->word,
                     fault->suggestion);
        } else if (*window_ == WindowKind::mistakes && lua_isfunction(state_, -1) &&
                   engine_.simulated()) {
            // No window of the config runs it.
            engine_.rehearse(
                [&elements = elements_] { Window::defaults(&elements, WindowKind::mistakes); });
        }
        return true;
    }

    void set_message_content() {
        if (!lua_isfunction(state_, -1)) {
            return complain("ui.defaults: 'content' of 'mistakes' must be a function, got " +
                                shown_value(state_, -1),
                            "content");
        }
        lua_pushvalue(state_, -1);
        elements_.set_message_content(origin());
        if (engine_.simulated()) {
            engine_.rehearse([&elements = elements_] { rehearse_message(elements); });
        }
    }

    void unknown_option(const std::string &option, Group group, State state) {
        const auto *known = ui::find_prop(option);
        if (known && !is_internal(*known) && !ui::is_common(*known) &&
            (ui::info(*known).kinds & ui::PropInfo::is_style) == 0) {
            return complain("ui.defaults: '" + option +
                                "' is for one element or window alone, so it has no default",
                            option);
        }
        Suggestion suggestion(option);
        const auto allowed = [&](Prop prop) { return allows(group, prop, state); };
        for (std::size_t i = 0; i < ui::prop_count; ++i) {
            if (allowed(static_cast<Prop>(i))) {
                suggestion.consider(ui::info(static_cast<Prop>(i)).name);
            }
        }
        for (const auto &named : state_names) {
            if (allows_state(group, named, state)) {
                suggestion.consider(ui::info(named.prop).name);
            }
        }
        if (group == Group(ui::Surface::tooltip)) {
            for (const auto &entry : tooltip_options) {
                suggestion.consider(entry.name);
            }
        }
        if (window_ && state == State::normal) {
            suggestion.consider_all(window_types[static_cast<std::size_t>(*window_)].options);
            if (*window_ == WindowKind::mistakes) {
                suggestion.consider("content");
            }
        }
        suggestion.consider_synonyms(property_synonyms, [&](std::string_view meant) {
            const auto *prop = ui::find_prop(meant);
            return prop && allowed(*prop);
        });
        complain("ui.defaults: '" + name_ + "' has no option '" + option + "'." +
                     suggestion.question(),
                 option, std::string(suggestion.best()));
    }

    static std::optional<WindowKind> find_window_kind(std::string_view name) {
        for (std::size_t i = 0; i < std::size(window_types); ++i) {
            if (window_types[i].name == name) {
                return static_cast<WindowKind>(i);
            }
        }
        return std::nullopt; // a tooltip
    }

    Origin origin() const { return {.element = function_name, .file = file_, .line = line_}; }
    void complain(std::string message, std::string word, std::string suggestion = {}) const {
        engine_.complain(origin(), {.message = std::move(message),
                                    .word = std::move(word),
                                    .suggestion = std::move(suggestion),
                                    .call = "defaults"});
    }

    Elements &elements_;
    Engine &engine_;
    lua_State *state_;
    std::string name_; // of the table that is being read
    std::optional<WindowKind> window_;
    std::uint32_t line_ = 0;
    std::uint16_t file_ = 0;
    bool changing_ = false;
};

} // namespace

ChangingDefaults::~ChangingDefaults() {
    for (auto &entry : entries_) {
        entry.function.release(elements_.engine().state());
    }
    elements_.changing_defaults = nullptr;
}

void ChangingDefaults::add(const Place &place, const Origin &origin) {
    entries_.push_back({place, Reference(elements_.engine().state()), origin.file, origin.line});
}

void ChangingDefaults::forget(const Place &place) noexcept {
    std::erase_if(entries_, [&](Entry &entry) {
        if (entry.place != place) {
            return false;
        }
        entry.function.release(elements_.engine().state());
        return true;
    });
}

void ChangingDefaults::run_again() {
    Effect::pause();
    Effect::resume();
}

void ChangingDefaults::run() {
    auto &engine = elements_.engine();
    auto *state = engine.state();
    const Engine::ReadOnly read_only(engine);
    lua_checkstack(state, 8);
    for (const auto &[place, function, file, line] : entries_) {
        const std::string_view option = ui::info(place.prop).name;
        const Origin origin{
            .role = option, .element = function_name, .file = file, .line = line, .repeats = true};
        function.push(state);
        if (!engine.call(0, 1, origin)) {
            continue;
        }
        auto value = read_value(state, -1, place.prop, From::function);
        if (value) {
            if (place.prop == Prop::blur && value->number() > 0) {
                elements_.note_gpu({gpu::Feature::blur, engine.place_name(file, line)});
                elements_.change_defaults().blur_place = engine.place_name(file, line);
            }
            elements_.change_defaults().set(place.group, place.prop, std::move(*value),
                                            place.state);
        } else {
            engine.complain(origin,
                            {.message = "the function for '" + std::string(option) +
                                        "' returned a wrong value: it " + value.error().message,
                             .word = std::string(option),
                             .suggestion = value.error().suggestion,
                             .call = "defaults"});
        }
        lua_pop(state, 1);
    }
    elements_.defaults_changed();
}

namespace custom {

int ui_defaults(lua_State *state) {
    check_count(state, 1);
    if (!lua_istable(state, 1)) {
        raise(state,
              {.message = "ui.defaults needs a table: ui.defaults { text = { size = 13 } }"});
    }
    auto &engine = Engine::from(state);
    engine.check_may_change(state);
    auto *elements = engine.elements();
    if (!elements) {
        raise(state,
              {.message = "ui.defaults cannot do anything here, because there is no screen"});
    }
    if (&engine.scope() != &engine.config_scope()) {
        raise(state, {.message = "ui.defaults counts for all windows, so it cannot be used while "
                                 "'content' runs. Move it to the top of the config"});
    }
    Reader(*elements, state).read(1);
    return 0;
}

} // namespace custom
} // namespace minnow::script
