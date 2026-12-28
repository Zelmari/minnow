#include "script/text_parts.hpp"

#include "base/utf8.hpp"
#include "script/state.hpp"
#include "script/suggest.hpp"
#include "script/types.hpp"
#include "script/watchdog.hpp"
#include "ui/props.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace minnow::script {
namespace {

using ui::Prop;

// More than any text needs that somebody reads. Entries are those of all tables together,
// also options, because a table can be in many places.
constexpr int max_depth = 20;
constexpr std::size_t max_parts = 10000, max_entries = 100000;
constexpr std::size_t max_size = std::size_t{1} << 20;

constexpr std::array part_options{
    Prop::color,  Prop::background, Prop::font,          Prop::size,           Prop::weight,
    Prop::italic, Prop::underline,  Prop::strikethrough, Prop::letter_spacing, Prop::cursor,
};

const Prop *find_part_option(std::string_view name) {
    const auto found =
        std::ranges::find_if(part_options, [&](Prop prop) { return ui::info(prop).name == name; });
    return found != part_options.end() ? &*found : nullptr;
}

// Sets an option to the value at an index.
std::optional<ValueError> read_option(lua_State *state, ui::StyledPart &style, Prop prop, int index,
                                      From from, std::deque<std::string> &words) {
    // A part has no gradients.
    auto read = read_value(state, index, prop == Prop::background ? Prop::color : prop, from);
    if (!read) {
        return std::move(read.error());
    }
    switch (prop) {
    case Prop::color:
        style.color = read->color();
        break;
    case Prop::background:
        style.background = read->color();
        break;
    case Prop::font:
        style.font = words.emplace_back(read->text());
        break;
    case Prop::size:
        style.size = read->number();
        break;
    case Prop::weight:
        style.weight = read->number();
        break;
    case Prop::italic:
        style.italic = read->boolean();
        break;
    case Prop::underline:
        style.underline = read->boolean();
        break;
    case Prop::strikethrough:
        style.strikethrough = read->boolean();
        break;
    case Prop::letter_spacing:
        style.letter_spacing = read->number();
        break;
    default:
        style.cursor = static_cast<std::uint8_t>(read->index());
        break;
    }
    return std::nullopt;
}

ValueError unknown_option(const std::string &name, bool is_part) {
    const auto *known = ui::find_prop(name);
    if (is_part && known && !find_part_option(name) && ui::info(*known).accepts(ui::Type::text)) {
        return {"'" + name + "' is for the whole text. Move it out of the part", name};
    }
    Suggestion suggestion(name);
    for (const auto prop : part_options) {
        suggestion.consider(ui::info(prop).name);
    }
    if (is_part) {
        suggestion.consider_all("text|link|on_click");
        for (const char *other : {"url", "href", "uri"}) {
            suggestion.consider(other, "link");
        }
    }
    suggestion.consider_synonyms(property_synonyms, [&](std::string_view meant) {
        return find_part_option(meant) || (is_part && (meant == "text" || meant == "on_click"));
    });
    return {(is_part ? "a part has no option '" : "has an unknown option '") + name + "'." +
                suggestion.question(),
            name, std::string(suggestion.best())};
}

bool changes(lua_State *state, int index, int depth, std::size_t &entries) {
    if (state::is_state(state, index)) {
        return true;
    }
    lua_checkstack(state, 6);
    index = lua_absindex(state, index);
    for (lua_pushnil(state); lua_next(state, index) != 0; lua_pop(state, 1)) {
        const bool handler = lua_type(state, -2) == LUA_TSTRING &&
                             std::string_view(lua_tostring(state, -2)) == "on_click";
        // Too much of it is reported when it is read.
        if (++entries > max_entries || depth > max_depth ||
            (lua_isfunction(state, -1) && !handler) ||
            (lua_istable(state, -1) && changes(state, -1, depth + 1, entries))) {
            lua_pop(state, 2);
            return true;
        }
    }
    return false;
}

} // namespace

bool parts_change(lua_State *state, int index) {
    std::size_t entries = 0;
    return changes(state, index, 0, entries);
}

std::expected<ui::Value, ValueError> read_link_style(lua_State *state, int index, From from) {
    const int top = lua_gettop(state);
    lua_checkstack(state, 8);
    state::push_contents(state, index);
    ui::StyledPart style;
    std::deque<std::string> words;
    std::optional<ValueError> error;
    for (lua_pushnil(state); lua_next(state, top + 1) != 0 && !error; lua_pop(state, 1)) {
        if (lua_type(state, -2) != LUA_TSTRING) {
            error = ValueError{"must be a table with options, such as { underline = true }"};
            continue;
        }
        const std::string name = lua_tostring(state, -2);
        if (const auto *prop = find_part_option(name)) {
            error = read_option(state, style, *prop, lua_gettop(state), from, words);
            if (error) {
                error->message = "has a wrong '" + name + "', which " + error->message;
                error->word = error->word.empty() ? name : error->word;
            }
        } else {
            error = unknown_option(name, false);
        }
    }
    lua_settop(state, top);
    if (error) {
        return std::unexpected(std::move(*error));
    }
    return ui::Value::parts({}, {&style, 1});
}

std::optional<ui::Value> PartsReader::read(const Origin &origin, From from) {
    origin_ = origin;
    struct Work {
        PartsReader &reader;
        From from;
    } work{*this, from};
    lua_checkstack(state_, 4);
    lua_pushcfunction(state_, [](lua_State *state) {
        const auto &work = *static_cast<Work *>(lua_touserdata(state, 2));
        const Path whole;
        work.reader.add(1, ui::StyledPart(), whole, work.from);
        return 0;
    });
    lua_insert(state_, -2);
    lua_pushlightuserdata(state_, &work);
    if (!engine_.call(2, 0, origin)) {
        return std::nullopt;
    }
    return ui::Value::parts(text_, parts_);
}

void PartsReader::add(int index, const ui::StyledPart &style, const Path &path, From from) {
    luaL_checkstack(state_, 12, nullptr);
    const int top = lua_gettop(state_);
    switch (lua_type(state_, index)) {
    case LUA_TNIL:
    case LUA_TBOOLEAN:
        break;
    case LUA_TSTRING:
    case LUA_TNUMBER:
        add_text(index, style);
        break;
    case LUA_TFUNCTION:
        if (path.depth >= max_depth) {
            stop("the parts of this text are inside of each other too deeply");
        } else if (call(index, "text")) {
            const Path inner{path.outer, path.position, path.depth + 1};
            add(top + 1, style, inner, From::function);
        }
        break;
    case LUA_TTABLE:
        add_table(index, style, path, from);
        break;
    default:
        complain(path, 0,
                 {"must be a text or a table with a text, got " + shown_value(state_, index)});
    }
    lua_settop(state_, top);
}

void PartsReader::add_table(int index, ui::StyledPart style, const Path &path, From from) {
    if (path.depth >= max_depth) {
        return stop("the parts of this text are inside of each other too deeply");
    }
    state::push_contents(state_, index);
    const int table = lua_gettop(state_);
    std::vector<lua_Integer> positions;
    // A function can change the table, so it must not run while lua_next goes through it.
    std::vector<std::string> functions;
    bool has_text = false;
    for (lua_pushnil(state_); lua_next(state_, table) != 0; lua_pop(state_, 1)) {
        if (++entries_ > max_entries) {
            return stop("this text has too many parts");
        }
        if (lua_isinteger(state_, -2)) {
            positions.push_back(lua_tointeger(state_, -2));
        } else if (lua_type(state_, -2) == LUA_TSTRING) {
            std::string name = lua_tostring(state_, -2);
            if (name == "text") {
                has_text = true;
            } else if (lua_isfunction(state_, -1) && name != "on_click") {
                functions.push_back(std::move(name));
            } else {
                set_option(style, name, lua_gettop(state_), path, from, table);
            }
        }
    }
    for (const auto &name : functions) {
        lua_pushlstring(state_, name.data(), name.size());
        lua_rawget(state_, table);
        const int function = lua_gettop(state_);
        if (stopped_) {
            return;
        }
        if (!find_part_option(name) && name != "link") {
            complain(path, table, unknown_option(name, true));
        } else if (lua_isfunction(state_, function) && call(function, name)) {
            set_option(style, name, function + 1, path, From::function, table);
        }
        lua_settop(state_, function - 1);
    }
    if (has_text) {
        lua_pushliteral(state_, "text");
        lua_rawget(state_, table);
        const Path inner{path.outer, path.position, path.depth + 1};
        add(lua_gettop(state_), style, inner, from);
        lua_settop(state_, table);
    }
    std::ranges::sort(positions);
    for (const auto position : positions) {
        if (stopped_) {
            return;
        }
        lua_rawgeti(state_, table, position);
        add(lua_gettop(state_), style, {&path, position, path.depth + 1}, from);
        lua_settop(state_, table);
    }
}

void PartsReader::add_text(int index, ui::StyledPart style) {
    std::size_t size = 0;
    lua_pushvalue(state_, index); // a number becomes a text in its place
    const char *text = lua_tolstring(state_, -1, &size);
    if (size > max_size - text_.size()) {
        return stop("this text is longer than 1 MiB");
    }
    style.begin = static_cast<std::uint32_t>(text_.size());
    text_.append(text, size);
    style.end = static_cast<std::uint32_t>(text_.size());
    ui::StyledPart plain;
    plain.begin = style.begin;
    plain.end = style.end;
    if (size == 0 || style == plain) {
        return;
    }
    if (parts_.size() == max_parts) {
        return stop("this text has more than " + std::to_string(max_parts) +
                    " parts with a style of their own");
    }
    words_size_ += style.font.size() + style.link.size();
    if (words_size_ > max_size) {
        return stop("the links in this text are longer than 1 MiB");
    }
    parts_.push_back(style);
}

void PartsReader::set_option(ui::StyledPart &style, const std::string &name, int index,
                             const Path &path, From from, int table) {
    if (lua_isnil(state_, index)) {
        return;
    }
    if (const auto *prop = find_part_option(name)) {
        if (auto error = read_option(state_, style, *prop, index, from, words_)) {
            error->message = "'" + name + "' " + error->message;
            error->word = error->word.empty() ? name : error->word;
            complain(path, table, std::move(*error));
        }
    } else if (name == "on_click") {
        if (!lua_isfunction(state_, index)) {
            return complain(
                path, table,
                {"'on_click' must be a function, got " + shown_value(state_, index), name});
        }
        lua_pushvalue(state_, index);
        style.on_click = reports_.add_handler();
    } else if (name == "link") {
        if (lua_type(state_, index) == LUA_TSTRING) {
            std::size_t size = 0;
            const char *link = lua_tolstring(state_, index, &size);
            style.link = words_.emplace_back(link, size);
        } else if (lua_toboolean(state_, index) != 0) {
            complain(path, table,
                     {"'link' must be a string, got " + shown_value(state_, index), name});
        }
    } else {
        complain(path, table, unknown_option(name, true));
    }
}

bool PartsReader::call(int index, const std::string &role) {
    if (stopped_) {
        return false;
    }
    lua_pushvalue(state_, index);
    auto origin = origin_;
    origin.role = role;
    const Engine::ReadOnly read_only(engine_);
    const bool done = engine_.call(0, 1, origin);
    // Each function that is left would say the same.
    stopped_ = stopped_ || watchdog::expired();
    return done;
}

// "part 2.1 ('world'): ..."
void PartsReader::complain(const Path &path, int table, ValueError error) {
    const int top = lua_gettop(state_);
    std::string name;
    for (const auto *step = &path; step && step->position != 0; step = step->outer) {
        name = std::to_string(step->position) + (name.empty() ? "" : "." + name);
    }
    if (!name.empty()) {
        name = "part " + name;
        if (table != 0) {
            // The first words of the part tell more than its number.
            lua_pushliteral(state_, "text");
            if (lua_rawget(state_, table) == LUA_TNIL) {
                lua_rawgeti(state_, table, 1);
            }
            if (lua_type(state_, -1) == LUA_TSTRING) {
                name += " ('" + clean_line(lua_tostring(state_, -1), 40) + "')";
            }
        }
        error.message = name + (table != 0 ? ": " : " ") + error.message;
    }
    lua_settop(state_, top);
    reports_.complain(std::move(error));
}

void PartsReader::stop(const std::string &message) {
    if (!std::exchange(stopped_, true)) {
        reports_.complain({message});
    }
}

} // namespace minnow::script
