#include "script/element.hpp"

#include "base/short_text.hpp"
#include "script/binding.hpp"
#include "script/state.hpp"
#include "script/suggest.hpp"
#include "script/text_parts.hpp"
#include "script/types.hpp"
#include "script/value.hpp"
#include "script/watchdog.hpp"
#include "script/window.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <utility>

namespace minnow::script {
namespace {

using ui::Prop;
using Element = ui::Type;

constexpr std::size_t max_children = 10000;
// Of elements inside of each other, of those that are made in one go, and of
// those in all windows.
constexpr int max_depth = 100;
constexpr std::size_t max_at_once = 50000, max_elements = 100000;
constexpr std::size_t max_rows = 10'000'000;

// ------------------------------------------------------------- Descriptions

// The userdata that ui.row and the others return. Its user value is the table
// with the options.
struct Description {
    enum class Kind : std::uint8_t { element, each, when } kind;
    Element type; // for elements
    std::uint16_t file;
    std::uint32_t line;
};

constexpr char description_key = 0;

Description *description_at(lua_State *state, int index) {
    if (lua_type(state, index) != LUA_TUSERDATA || lua_getmetatable(state, index) == 0) {
        return nullptr;
    }
    lua_rawgetp(state, LUA_REGISTRYINDEX, &description_key);
    const bool matches = lua_rawequal(state, -1, -2) != 0;
    lua_pop(state, 2);
    return matches ? static_cast<Description *>(lua_touserdata(state, index)) : nullptr;
}

int refuse_access(lua_State *state) {
    raise(state, {.message = "an element cannot be read or changed after it was made. To change "
                             "one of its options later, make that option a function"});
}

// Takes the table with options at 1 of the stack.
int push_description(lua_State *state, Description::Kind kind, Element type) {
    const auto [file, line] = Engine::from(state).place(state);
    new (lua_newuserdatauv(state, sizeof(Description), 1)) Description{kind, type, file, line};
    lua_pushvalue(state, 1);
    lua_setiuservalue(state, -2, 1);
    if (lua_rawgetp(state, LUA_REGISTRYINDEX, &description_key) == LUA_TNIL) {
        lua_pop(state, 1);
        lua_createtable(state, 0, 3);
        lua_pushcfunction(state, refuse_access);
        lua_setfield(state, -2, "__index");
        lua_pushcfunction(state, refuse_access);
        lua_setfield(state, -2, "__newindex");
        lua_pushliteral(state, "element");
        lua_setfield(state, -2, "__name");
        lua_pushvalue(state, -1);
        lua_rawsetp(state, LUA_REGISTRYINDEX, &description_key);
    }
    lua_setmetatable(state, -2);
    return 1;
}

// The name of an element for messages. The text lives as long as the program.
std::string_view element_name(Element type) {
    static std::array<std::string, ui::type_count> names;
    auto &name = names[static_cast<std::size_t>(type)];
    if (name.empty()) {
        name = "ui." + std::string(ui::name(type));
    }
    return name;
}

bool shows_text(Element type) {
    return ui::info(Prop::text).accepts(type);
}

bool holds_elements(Element type) {
    return ui::info(Prop::gap).accepts(type) && type != Element::list;
}

bool can_be_text(lua_State *state, int index) {
    const int type = lua_type(state, index);
    return type == LUA_TSTRING || type == LUA_TNUMBER || type == LUA_TFUNCTION;
}

// The positions of the entries without a name. With nil in it, a list has holes.
std::vector<lua_Integer> positions(lua_State *state, int table) {
    std::vector<lua_Integer> result;
    for (lua_pushnil(state); lua_next(state, table) != 0; lua_pop(state, 1)) {
        if (lua_isinteger(state, -2)) {
            result.push_back(lua_tointeger(state, -2));
        }
    }
    std::ranges::sort(result);
    return result;
}

// "a string", or the name of an object.
std::string kind_of(lua_State *state, int index) {
    if (luaL_getmetafield(state, index, "__name") == LUA_TSTRING) {
        std::string name = lua_tostring(state, -1);
        lua_pop(state, 1);
        return (std::string_view("aeiou").contains(name.front()) ? "an " : "a ") + name;
    }
    return std::string("a ") + luaL_typename(state, index);
}

// Why an option cannot have another value in a state.
std::string refusal(Prop prop, ui::State state) {
    const std::string name(ui::info(prop).name);
    if (prop != Prop::visible) {
        return "'" + name + "' cannot be different in a state";
    }
    const auto found = std::ranges::find(state_names, state, &StateName::state);
    const std::string during(found != state_names.end() ? ui::info(found->prop).name : "");
    const std::string begin = "'" + during + "' cannot change 'visible'. ";
    if (state == ui::State::leave) {
        return begin + "An element stays on screen by itself until its leave animation has ended";
    }
    if (state == ui::State::enter) {
        return begin + "It says where an animation begins, such as { opacity = 0 }";
    }
    return begin + "Hiding the element would also end '" + during + "' and show it again";
}

// Remembers the place of something in a config. Small, because there are many.
struct Place {
    std::uint32_t line = 0;
    std::uint16_t file = 0;
    Element type{};
    std::int8_t window = -1; // a WindowKind if this is the root of a window

    // "ui.text"
    std::string_view name() const {
        return window < 0 ? element_name(type) : window_name(static_cast<WindowKind>(window));
    }
    Origin origin(std::string_view role = {}) const {
        return {.role = role, .element = name(), .file = file, .line = line, .repeats = true};
    }
};

// A mistake in an option, without stopping anything.
void complain(Engine &engine, const Place &place, std::string message, std::string word = {},
              std::string suggestion = {}, std::string_view role = {}) {
    engine.complain(place.origin(role), {.message = std::move(message),
                                         .word = std::move(word),
                                         .suggestion = std::move(suggestion),
                                         .call = std::string(place.name().substr(3))});
}

} // namespace

bool accepts(Prop prop, Element type, ui::State state) noexcept {
    return !is_internal(prop) &&
           (state == ui::State::tooltip ? ui::for_tooltip(prop) : ui::info(prop).accepts(type));
}

std::string_view window_name(WindowKind kind) noexcept {
    static constexpr std::array names{"ui.bar",    "ui.panel",    "ui.popup",
                                      "ui.window", "ui.mistakes", "ui.lock_screen"};
    static_assert(names.size() == std::size(window_types));
    return names[static_cast<std::size_t>(kind)];
}

// ----------------------------------------------------------------- Handlers

// A function of the config that an element calls.
class Handler final : public Owned {
  public:
    // Takes the function on top of the stack.
    Handler(Elements &elements, const Place &place, Prop prop, ListRows *rows = nullptr)
        : elements_(elements), rows_(rows), function_(elements.engine().state()), place_(place),
          prop_(prop), number_(elements.add(*this)) {}
    ~Handler() override {
        elements_.remove(number_);
        function_.release(elements_.engine().state());
    }

    std::uint32_t number() const noexcept { return number_; }
    ListRows *rows() const noexcept { return rows_; }
    // Returns what the function returned. password: its number, instead of a text.
    bool run(const ui::Event &event, std::optional<std::uint32_t> password = {}) const;
    // With made up values, to check a config.
    void rehearse(std::optional<std::uint32_t> password) const;
    const Place &place() const noexcept { return place_; }
    void push_function(lua_State *state) const { function_.push(state); }

  private:
    void retire() noexcept override { elements_.remove(std::exchange(number_, 0)); }
    int push_event(lua_State *state, const ui::Event &event,
                   std::optional<std::uint32_t> password) const;

    Elements &elements_;
    ListRows *rows_;
    Reference function_;
    Place place_;
    Prop prop_;
    std::uint32_t number_;
};

namespace {

std::string key_name(ui::Key key, std::string_view text) {
    struct Name {
        std::uint32_t key;
        ShortText<9> name;
    };
    static constexpr std::array names{
        Name{0x20, "space"},       Name{0xfe20, "tab"},     Name{0xff08, "backspace"},
        Name{0xff09, "tab"},       Name{0xff0d, "enter"},   Name{0xff1b, "escape"},
        Name{0xff50, "home"},      Name{0xff51, "left"},    Name{0xff52, "up"},
        Name{0xff53, "right"},     Name{0xff54, "down"},    Name{0xff55, "page_up"},
        Name{0xff56, "page_down"}, Name{0xff57, "end"},     Name{0xff61, "print"},
        Name{0xff63, "insert"},    Name{0xff67, "menu"},    Name{0xff8d, "enter"},
        Name{0xffff, "delete"},    Name{0xffe1, "shift"},   Name{0xffe2, "shift"},
        Name{0xffe3, "control"},   Name{0xffe4, "control"}, Name{0xffe9, "alt"},
        Name{0xffea, "alt"},       Name{0xffeb, "super"},   Name{0xffec, "super"},
        Name{0xffe5, "caps_lock"},
    };
    const auto number = static_cast<std::uint32_t>(key);
    for (const auto &[known, name] : names) {
        if (known == number) {
            return std::string(name);
        }
    }
    if (number >= 0xffbe && number <= 0xffbe + 34) {
        return "f" + std::to_string(number - 0xffbe + 1);
    }
    if (number > 0x20 && number < 0x7f) {
        const auto letter = static_cast<char>(number);
        return {1, letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter + 32) : letter};
    }
    return std::string(text);
}

constexpr const char *password_type = "minnow.password";

int refuse_password(lua_State *state) {
    raise(state, {.message = "a password cannot be read. Give it to a function that needs one"});
}

int name_password(lua_State *state) {
    lua_pushliteral(state, "(password)");
    return 1;
}

std::string upper(std::string_view name) {
    std::string result(name);
    for (char &letter : result) {
        letter = letter >= 'a' && letter <= 'z' ? static_cast<char>(letter - 32) : letter;
    }
    return result;
}

// Nothing but a number, so there is nothing in Lua that could leak.
void push_password(lua_State *state, std::uint32_t number) {
    *static_cast<std::uint32_t *>(lua_newuserdatauv(state, sizeof number, 0)) = number;
    if (luaL_newmetatable(state, password_type) != 0) {
        for (const char *use : {"__index", "__newindex", "__len", "__concat", "__call"}) {
            lua_pushcfunction(state, refuse_password);
            lua_setfield(state, -2, use);
        }
        lua_pushcfunction(state, name_password);
        lua_setfield(state, -2, "__tostring");
        lua_pushboolean(state, 0);
        lua_setfield(state, -2, "__metatable");
    }
    lua_setmetatable(state, -2);
}

// Arrays of characters rather than pointers, which the loader would have to fill in.
constexpr char button_names[][8]{"left", "right", "middle", "back", "forward", "other"};
constexpr char phase_names[][8]{"start", "move", "end"};

} // namespace

int Handler::push_event(lua_State *state, const ui::Event &event,
                        std::optional<std::uint32_t> password) const {
    const auto &keys = event.modifiers;
    switch (prop_) {
    case Prop::on_enter:
    case Prop::on_leave:
    case Prop::on_focus:
    case Prop::on_blur:
        return 0;
    case Prop::on_key:
    case Prop::on_key_release:
        push(state, api::KeyEvent{.key = key_name(event.key, event.text),
                                  .text = std::string(event.text),
                                  .shift = keys.shift,
                                  .control = keys.control,
                                  .alt = keys.alt,
                                  .super = keys.super,
                                  .repeating = event.repeat});
        return 1;
    case Prop::on_submit:
        if (password) {
            push_password(state, *password);
            return 1;
        }
        [[fallthrough]];
    case Prop::on_link:
        push(state, event.text);
        return 1;
    case Prop::on_change:
        if (place_.type == Element::entry) {
            push(state, event.text);
        } else if (place_.type == Element::switch_) {
            push(state, event.checked);
        } else {
            push(state, static_cast<double>(event.value));
        }
        return 1;
    default: {
        const auto *node = elements_.context().find(elements_.current());
        // While a config is checked, there is no element.
        const auto box = node ? node->box() : paint::Rect{.width = 100, .height = 20};
        push(state, api::PointerEvent{
                        .x = static_cast<double>(event.position.x),
                        .y = static_cast<double>(event.position.y),
                        .width = static_cast<double>(box.width),
                        .height = static_cast<double>(box.height),
                        .button = button_names[std::min<std::size_t>(
                            static_cast<std::size_t>(event.button), std::size(button_names) - 1)],
                        .clicks = event.clicks,
                        .shift = keys.shift,
                        .control = keys.control,
                        .alt = keys.alt,
                        .super = keys.super,
                        .delta_x = static_cast<double>(event.delta.x),
                        .delta_y = static_cast<double>(event.delta.y),
                        .steps_x = static_cast<double>(event.notches.x),
                        .steps_y = static_cast<double>(event.notches.y),
                        .phase = phase_names[static_cast<std::size_t>(event.phase)]});
        return 1;
    }
    }
}

bool Handler::run(const ui::Event &event, std::optional<std::uint32_t> password) const {
    auto &engine = elements_.engine();
    auto *state = engine.state();
    const Untracked untracked;
    const Engine::InScope scope(engine, engine.config_scope());
    lua_checkstack(state, 8);
    function_.push(state);
    const int arguments = push_event(state, event, password);
    auto origin = place_.origin(ui::info(prop_).name);
    origin.repeats = false;
    origin.event = true;
    if (!engine.call(arguments, 1, origin)) {
        return false;
    }
    const bool result = lua_toboolean(state, -1) != 0;
    lua_pop(state, 1);
    return result;
}

void Handler::rehearse(std::optional<std::uint32_t> password) const {
    if (prop_ == Prop::tooltip) {
        const auto box = elements_.context().create(Element::column);
        const Content content(elements_, *box, *this);
        return;
    }
    run({.handler = prop_,
         .key = ui::Key::enter,
         .text = prop_ == Prop::on_link ? "https://example.org" : "text",
         .value = 1,
         .checked = true},
        password);
}

std::uint32_t Elements::add(Handler &handler) {
    // The upper part changes each time, so an old number never means a new
    // handler.
    constexpr std::uint32_t slot_bits = 20;
    std::uint32_t slot = 0;
    if (!free_.empty()) {
        slot = free_.back();
        free_.pop_back();
    } else {
        slot = static_cast<std::uint32_t>(handlers_.size());
        handlers_.emplace_back();
    }
    generation_ = (generation_ + 1) & ((1U << (32 - slot_bits)) - 1);
    const auto number = (generation_ << slot_bits) | (slot + 1);
    handlers_[slot] = {&handler, number};
    return number;
}

Handler *Elements::handler(std::uint32_t number) const noexcept {
    const auto slot = (number & 0xFFFFFU) - 1;
    return slot < handlers_.size() && handlers_[slot].number == number ? handlers_[slot].handler
                                                                       : nullptr;
}

void Elements::remove(std::uint32_t number) noexcept {
    if (handler(number)) {
        const auto slot = (number & 0xFFFFFU) - 1;
        handlers_[slot] = {};
        free_.push_back(slot);
    }
}

bool Elements::handle(ui::Node &node, std::uint32_t callback, const ui::Event &event) {
    const auto *found = handler(callback);
    if (!found) {
        return false;
    }
    const auto handle = node.handle();
    const auto previous = std::exchange(current_, handle);
    recent_ = current_;
    if (event.handler != Prop::on_submit || !node.get(Prop::password).boolean()) {
        const bool result = found->run(event);
        current_ = previous;
        return result;
    }
    const auto outer = std::exchange(submitted_, {.entry = handle, .number = ++passwords_});
    const bool result = found->run(event, submitted_.number);
    // Whoever needed the password has it now.
    if (auto *entry = submitted_.taken ? context_.find(handle) : nullptr) {
        entry->clear();
    }
    submitted_ = outer;
    current_ = previous;
    return result;
}

std::expected<std::span<const char>, std::string> Elements::password(std::uint32_t number,
                                                                     const AnyObject &object) {
    const auto *entry = number == submitted_.number ? context_.find(submitted_.entry) : nullptr;
    if (!entry) {
        return std::unexpected(
            "is gone. A password is only there while the on_submit function that "
            "got it runs");
    }
    const auto found = std::ranges::find(recipients_, submitted_.entry, &Recipient::entry);
    if (object.type && found == recipients_.end()) {
        return std::unexpected("could go anywhere. Write password_for = THE_" +
                               upper(object.type->name) +
                               " in its ui.entry, so that nothing else can get it");
    }
    if (found != recipients_.end()) {
        const auto &recipient = **found;
        // While a config is checked, the object may be missing only there.
        const bool same = engine_.simulated()
                              ? object.type && (!recipient.type || recipient.type == object.type)
                              : object.object && recipient.object.get() == object.object;
        if (!same) {
            return std::unexpected("is for something else, see password_for of its ui.entry");
        }
    }
    submitted_.taken = true;
    return entry->secret();
}

bool Elements::set_password_for(ui::Node &entry, lua_State *state, int index) {
    const auto object = any_object_at(state, index);
    if (!object.type && !lua_isnil(state, index)) {
        return false;
    }
    std::erase_if(recipients_, [&](const auto &item) { return !context_.find(item->entry); });
    const auto handle = entry.handle();
    const auto found = std::ranges::find(recipients_, handle, &Recipient::entry);
    if (found != recipients_.end()) {
        if (object.object && (*found)->object.get() == object.object) {
            return true;
        }
        recipients_.erase(found);
        entry.clear();
    }
    recipients_.push_back(std::unique_ptr<Recipient>(
        new Recipient{handle, object.type, Object::Handle(object.object)}));
    return true;
}

api::Password Convert<api::Password>::get(lua_State *state, int index, const Expected &expected) {
    if (lua_type(state, index) == LUA_TSTRING) {
        return {.bytes = Convert<std::string_view>::get(state, index, expected), .known = true};
    }
    const auto *number =
        static_cast<const std::uint32_t *>(luaL_testudata(state, index, password_type));
    if (!number) {
        wrong_type(state, index, expected, "a password from an entry, or a string");
    }
    auto *elements = Engine::from(state).elements();
    if (!elements) {
        return {};
    }
    const auto bytes = elements->password(*number, running_object(state));
    if (!bytes) {
        raise(state, {.message = "'" + std::string(expected.name) + "' " + bytes.error()});
    }
    return {.bytes = *bytes};
}

// ----------------------------------------------------------------- Effects

namespace {

// Whether an option takes a text with parts. The one of an entry does not.
bool takes_parts(Prop prop, Element type) {
    return prop == Prop::text && ui::info(Prop::on_link).accepts(type);
}

// Reads the table on top of the stack and takes it off. scope: for the handlers in it.
std::optional<ui::Value> read_parts(Elements &elements, const Place &place, Scope &scope,
                                    From from) {
    auto &engine = elements.engine();
    PartsReader reader(
        engine, {.add_handler =
                     [&] {
                         const auto number =
                             scope.add<Handler>(elements, place, Prop::on_click).number();
                         engine.rehearse([&elements, number] { elements.rehearse(number, {}); });
                         return number;
                     },
                 .complain =
                     [&](ValueError error) {
                         complain(engine, place, std::string(place.name()) + ": " + error.message,
                                  std::move(error.word), std::move(error.suggestion));
                     }});
    return reader.read(place.origin("text"), from);
}

std::string no_object(lua_State *state, int index) {
    return "must be the object whose function gets the password, such as admin.prompt or a Wi-Fi "
           "network, got " +
           kind_of(state, index);
}

// Keeps one option of an element up to date.
class PropertyEffect final : public Effect {
  public:
    // Takes the function on top of the stack, or a table with parts of a text.
    PropertyEffect(Elements &elements, const ui::Node &node, Prop prop, ui::State state,
                   const Place &place)
        : elements_(elements), node_(node.handle()), function_(elements.engine().state()),
          place_(place), prop_(prop), state_(state) {}
    ~PropertyEffect() override {
        drop_handlers();
        function_.release(elements_.engine().state());
    }

  private:
    void retire() noexcept override {
        Effect::retire();
        drop_handlers();
    }
    void drop_handlers() noexcept {
        if (std::exchange(has_handlers_, false)) {
            elements_.part_handlers.erase(this);
        }
    }
    // The table on top of the stack, which stays there.
    void show_parts(lua_State *state) {
        auto handlers = std::make_unique<Scope>();
        lua_pushvalue(state, -1);
        auto text = read_parts(elements_, place_, *handlers, From::function);
        auto *node = elements_.context().find(node_);
        if (text && node) {
            node->set(prop_, std::move(*text), state_);
            drop_handlers();
            if (!handlers->empty()) {
                elements_.part_handlers.emplace(this, std::move(handlers));
                has_handlers_ = true;
            }
        }
    }
    void run() override {
        auto &engine = elements_.engine();
        auto *state = engine.state();
        const Engine::ReadOnly read_only(engine);
        const std::string_view name = ui::info(prop_).name;
        lua_checkstack(state, 8);
        function_.push(state);
        if (!lua_istable(state, -1) && !engine.call(0, 1, place_.origin(name))) {
            return;
        }
        auto *node = elements_.context().find(node_);
        if (node && lua_istable(state, -1) && takes_parts(prop_, place_.type)) {
            show_parts(state);
        } else if (node && prop_ == Prop::password_for) {
            if (!elements_.set_password_for(*node, state, lua_gettop(state))) {
                complain(engine, place_,
                         "the function for '" + std::string(name) +
                             "' returned a wrong value: it " + no_object(state, lua_gettop(state)),
                         std::string(name));
            }
        } else if (node) {
            auto value = read_value(state, -1, prop_, From::function);
            if (value) {
                elements_.note_gpu(*node, prop_, *value, place_.file, place_.line);
                node->set(prop_, std::move(*value), state_);
                drop_handlers();
            } else {
                complain(engine, place_,
                         "the function for '" + std::string(name) +
                             "' returned a wrong value: it " + value.error().message,
                         std::string(name), value.error().suggestion);
            }
        }
        lua_pop(state, 1);
    }

    Elements &elements_;
    ui::Handle node_;
    Reference function_;
    Place place_;
    Prop prop_;
    ui::State state_;
    bool has_handlers_ = false; // in Elements::part_handlers
};

class Piece;
class Group;

} // namespace

// One step into what a config describes, from the outside in. A window is made
// in one go, and so is what appears when a value changes. The outermost step
// counts the elements and the time for all of that, because a function that
// shows itself again could go on forever.
class Step {
  public:
    enum class Kind : std::uint8_t {
        element,
        group, // ui.each or ui.when
        table, // a plain table in the place of elements
        part,  // something that belongs to an element or a group around it
        doubt, // what is only tried to find mistakes
    };
    Step(Elements &elements, Kind kind, const Place &place, std::string_view name)
        : elements_(elements), outer_(elements.step), place_(place), name_(name), kind_(kind),
          depth_((outer_ ? outer_->depth_ : 0) + (counts() ? 1 : 0)) {
        if (outer_) {
            work_ = outer_->work_;
        } else {
            work_ = &own_.emplace(elements.engine());
        }
        elements.step = this;
    }
    ~Step() { elements_.step = outer_; }
    Step(const Step &) = delete;
    Step &operator=(const Step &) = delete;

    // Whether this may be made. Asked once for each step that counts.
    bool allowed() const {
        if (over()) {
            return false;
        }
        const bool deep = depth_ > max_depth;
        const bool many = ++work_->count > max_at_once;
        work_->too_many = work_->too_many || many;
        if (deep || many) {
            stop_this(deep ? "elements are inside of each other too deeply"
                           : "this makes more than " + std::to_string(max_at_once) +
                                 " elements at once. For long lists, use ui.list");
        } else if (elements_.context().node_count() > max_elements) {
            work_->too_many = true;
            stop("there are more than " + std::to_string(max_elements) +
                 " elements in all windows together. For long lists, use ui.list");
        }
        return !work_->stopped;
    }
    // Whether nothing else may be made, because there is too much already.
    bool over() const {
        if (!work_->stopped && work_->too_long()) {
            // On a fast computer, this would have reached the limit for elements.
            work_->too_many = repeats(most_repeated().second);
            stop_this("making this took too long, so Minnow stopped it. Look for work that is "
                      "repeated for each element");
        }
        return work_->stopped;
    }
    // Then nothing of it is shown, because it would cost a lot and help nobody.
    bool too_many() const noexcept { return work_->too_many; }
    void stop(const std::string &message) const {
        work_->stopped = true;
        if (!message.empty()) {
            elements_.engine().complain(
                {.element = name_, .file = place_.file, .line = place_.line, .repeats = true},
                {.message = message});
        }
    }
    int depth() const noexcept { return depth_; }
    // How many steps around this one only try what is at a place.
    int doubts(const Place &place, std::string_view name) const noexcept {
        int result = 0;
        for (const auto *step = this; step; step = step->outer_) {
            result += step->kind_ == Kind::doubt && step->is_at(place, name) ? 1 : 0;
        }
        return result;
    }

  private:
    // Each call has a limit of its own, but there may be many.
    class Work {
      public:
        explicit Work(const Engine &engine)
            : limit_(engine.options().time_limit * 4), begin_(watchdog::processor_time()),
              look_at_(Clock::now() + limit_) {}
        bool too_long() {
            const auto now = Clock::now();
            if (now < look_at_) {
                return false;
            }
            // Other programs may have kept the processor busy.
            const auto left = limit_ - (watchdog::processor_time() - begin_);
            look_at_ = now + left;
            return left <= left.zero();
        }
        std::size_t count = 0;
        bool stopped = false, too_many = false;

      private:
        using Clock = std::chrono::steady_clock;
        Clock::duration limit_, begin_;
        Clock::time_point look_at_;
    };
    // Or stops the step that is around it again and again, which is the likely cause.
    void stop_this(const std::string &message) const {
        const auto [step, times] = most_repeated();
        if (!repeats(times)) {
            stop(message);
            return;
        }
        step->stop(std::string(step->name_) + " is inside of itself " + std::to_string(times) +
                   " times, so Minnow stopped there. A function that shows itself again needs an "
                   "end, such as an empty list");
    }
    bool counts() const noexcept { return kind_ < Kind::part; }
    static bool repeats(int times) noexcept { return times >= 10; }
    bool is_at(const Place &place, std::string_view name) const noexcept {
        return place_.line == place.line && place_.file == place.file && name_ == name;
    }
    // The step that is around this one most often, and how often.
    std::pair<const Step *, int> most_repeated() const noexcept {
        std::pair<const Step *, int> most{this, 0};
        for (const auto *step = this; step; step = step->outer_) {
            int times = 0;
            for (const auto *other = this; other && step->counts(); other = other->outer_) {
                times += other->counts() && other->is_at(step->place_, step->name_) ? 1 : 0;
            }
            if (times >= most.second) {
                most = {step, times};
            }
        }
        return most;
    }

    Elements &elements_;
    const Step *outer_;
    const Place &place_;
    std::string_view name_;
    Kind kind_;
    int depth_;
    std::optional<Work> own_;
    Work *work_ = nullptr;
};

// Where the elements of a Piece go: an entry of ui.each, for example.
class Block {
  public:
    Block(ui::Handle parent, const Place &place, std::string_view role)
        : parent_(parent), place_(place), role_(role) {}
    virtual ~Block() = default;
    Block(const Block &) = delete;
    Block &operator=(const Block &) = delete;

    // Pushes the function that makes the element, with its arguments, and
    // returns how many there are. Or pushes the element itself and returns -1.
    virtual int push_content(lua_State *state, const Piece &piece) const = 0;
    // The position in the parent for the elements of this piece.
    virtual std::size_t index_of(const Piece &piece) const = 0;
    virtual bool is_window() const noexcept { return false; }
    // Whether the function may return a text instead of an element.
    virtual bool takes_text() const noexcept { return false; }

    ui::Handle parent() const noexcept { return parent_; }
    const Place &place() const noexcept { return place_; }
    Origin origin() const { return place_.origin(role_); }

  private:
    ui::Handle parent_;
    Place place_;
    std::string_view role_;
};

namespace {

// Turns descriptions into elements.
class Builder {
  public:
    explicit Builder(Elements &elements)
        : elements_(elements), engine_(elements.engine()), state_(engine_.state()) {}

    // The element described at an index.
    ui::NodePtr element(int index);
    // Everything in the table with options at an index. only: if not empty, the
    // options that count, such as "background|".
    void fill(ui::Node &node, int options, const Place &place, std::string_view only = {});

  private:
    using Chosen = std::array<std::int8_t, ui::prop_count>;

    std::vector<int> styles(int options, const Place &place);
    void choose(int table, int layer, int own, const Place &place, ui::State state,
                std::string_view only, Chosen &chosen);
    void apply(ui::Node &node, Prop prop, ui::State state, int value, const Place &place);
    void unknown_option(const std::string &name, const Place &place, ui::State state,
                        std::string_view only);
    void inside(ui::Node &node, int options, const Place &place);
    void children(ui::Node &node, int table, const std::vector<lua_Integer> &list,
                  const Place &place, const Group *&previous, std::uint32_t &before);
    Elements &elements_;
    Engine &engine_;
    lua_State *state_;
};

// What one function of the config made: an element, or a group in its place.
class Piece final : public Effect {
  public:
    // Takes over the references.
    Piece(Elements &elements, const Block &block, Reference item = {}, Reference key = {},
          std::uint32_t position = 0)
        : elements_(elements), block_(block), item_(item), key_(key), position_(position) {}
    ~Piece() override {
        item_.release(elements_.engine().state());
        key_.release(elements_.engine().state());
    }

    const Reference &item() const noexcept { return item_; }
    // What tells it apart from the others.
    const Reference &key() const noexcept { return key_ ? key_ : item_; }
    std::uint32_t position() const noexcept { return position_; }
    // How many elements of the parent belong to it.
    std::size_t count() const noexcept;

    // The first element that belongs to it, or null.
    const ui::Node *first() const;

    // Makes the element again, soon, for another item on top of the stack.
    void change_item() {
        item_.replace(elements_.engine().state());
        Effect::pause();
        Effect::resume();
    }
    void remove_elements();

  private:
    void run() override {
        auto &engine = elements_.engine();
        auto *state = engine.state();
        const int top = lua_gettop(state);
        lua_checkstack(state, 10);
        remove_elements();
        const Step step(elements_, Step::Kind::part, block_.place(), {});
        if (step.over()) {
            return;
        }
        const Engine::InScope scope(engine, content_);
        const int arguments = block_.push_content(state, *this);
        bool made = true;
        if (arguments >= 0) {
            std::optional<Engine::MakesContent> maker;
            if (block_.is_window()) {
                maker.emplace(engine);
            }
            made = engine.call(arguments, 1, block_.origin());
        }
        if (made) {
            show(state, lua_gettop(state), arguments >= 0);
        }
        if (step.too_many()) {
            remove_elements();
        }
        lua_settop(state, top);
    }
    // called: a function gave the element that is at the index.
    void show(lua_State *state, int index, bool called);

    void pause() noexcept override {
        // Without this, everything would be made again when it is shown again.
        if (reads()) {
            Effect::pause();
        }
        content_.pause();
    }
    void resume() override {
        Effect::resume();
        content_.resume();
    }
    void retire() noexcept override {
        Effect::retire();
        content_.clear();
    }

    Elements &elements_;
    const Block &block_;
    Reference item_, key_;
    std::uint32_t position_;
    ui::Handle node_;
    const Group *group_ = nullptr;
    Scope content_;
};

// The part of an element that is only made while it is visible.
class Visibility final : public Effect {
  public:
    // Takes the function and the description on top of the stack.
    Visibility(Elements &elements, const ui::Node &node, const Place &place)
        : elements_(elements), node_(node.handle()), place_(place) {
        auto *state = elements.engine().state();
        description_ = Reference(state);
        function_ = Reference(state);
    }
    ~Visibility() override {
        function_.release(elements_.engine().state());
        description_.release(elements_.engine().state());
    }

  private:
    void run() override {
        auto &engine = elements_.engine();
        auto *state = engine.state();
        lua_checkstack(state, 8);
        function_.push(state);
        bool visible = false;
        {
            const Engine::ReadOnly read_only(engine);
            if (engine.call(0, 1, place_.origin("visible"))) {
                visible = lua_toboolean(state, -1) != 0;
                lua_pop(state, 1);
            }
        }
        auto *node = elements_.context().find(node_);
        if (!node) {
            return;
        }
        node->set(Prop::visible, ui::Value::boolean(visible));
        if (!visible) {
            content_.pause();
            // Looks for mistakes in what would be there, but only twice in what
            // shows itself again.
            constexpr std::string_view name = "visible";
            if (engine.rehearses() && description_ &&
                (!elements_.step || elements_.step->doubts(place_, name) < 2)) {
                const Step step(elements_, Step::Kind::doubt, place_, name);
                const Engine::Doubt doubt(engine);
                const auto count = engine.rehearsal_count();
                build(*node, state);
                engine.rehearse_since(count);
                content_.clear();
                node->remove_children();
            }
            return;
        }
        if (description_) {
            build(*node, state);
            description_.release(state);
        } else if (content_.paused()) {
            content_.resume();
        }
    }
    void build(ui::Node &node, lua_State *state) {
        const Untracked untracked;
        if (content_.paused()) {
            content_.resume();
        }
        const Engine::InScope scope(elements_.engine(), content_);
        const Step step(elements_, Step::Kind::part, place_, {});
        description_.push(state);
        lua_getiuservalue(state, -1, 1);
        Builder(elements_).fill(node, lua_gettop(state), place_);
        lua_pop(state, 2);
        if (step.too_many()) {
            content_.clear();
            node.remove_children();
        }
    }
    void pause() noexcept override {
        Effect::pause();
        content_.pause();
    }
    void retire() noexcept override {
        Effect::retire();
        content_.clear();
    }

    Elements &elements_;
    ui::Handle node_;
    Reference function_, description_;
    Place place_;
    Scope content_;
};

// ------------------------------------------------------- ui.each and ui.when

// Where a group is among the elements of its parent. Everything before it can
// change, so it is worked out each time.
struct Spot;
const Group *add_group(Elements &elements, lua_State *state, int index, const Spot &spot);

struct Spot {
    ui::Handle parent;
    const Block *outer = nullptr; // it is the only thing in a piece of this
    const Piece *piece = nullptr;
    const Group *previous = nullptr; // the group before it in the same table
    std::uint32_t before = 0;        // elements between that and this
    std::size_t start() const;
};

class Group : public Effect, public Block {
  public:
    Group(Elements &elements, const Spot &spot, const Place &place, std::string_view role)
        : Block(spot.parent, place, role), elements_(elements), spot_(spot) {}

    std::size_t count() const {
        std::size_t result = 0;
        for (const auto *piece : pieces()) {
            result += piece->count();
        }
        return result;
    }
    const ui::Node *first() const {
        for (const auto *piece : pieces()) {
            if (const auto *node = piece->first()) {
                return node;
            }
        }
        return nullptr;
    }
    void remove_elements() const {
        for (auto *piece : pieces()) {
            piece->remove_elements();
        }
    }
    std::size_t start() const { return spot_.start(); }
    std::size_t index_of(const Piece &piece) const override {
        if (next_index_) {
            return *next_index_;
        }
        std::size_t index = start();
        for (const auto *other : pieces()) {
            if (other == &piece) {
                break;
            }
            index += other->count();
        }
        return index;
    }

  protected:
    virtual std::span<Piece *const> pieces() const noexcept = 0;
    void remove(Piece *piece) {
        if (piece) {
            piece->remove_elements();
            scope_.remove(*piece);
        }
    }
    void pause() noexcept override {
        Effect::pause();
        scope_.pause();
    }
    void resume() override {
        Effect::resume();
        scope_.resume();
    }
    void retire() noexcept override {
        Effect::retire();
        scope_.clear();
    }

    Elements &elements_;
    // Where the piece goes that is being made, if that is known.
    std::optional<std::size_t> next_index_;
    Scope scope_; // the pieces

  private:
    Spot spot_;
};

std::size_t Spot::start() const {
    std::size_t index = before;
    if (previous) {
        index += previous->start() + previous->count();
    } else if (outer) {
        index += outer->index_of(*piece);
    }
    return index;
}

// Calls the function at an index, or takes the list that is there instead of a
// function. Leaves a table on the stack that raw access can read, or nothing.
bool push_items(Engine &engine, const Reference &items, const Origin &origin) {
    auto *state = engine.state();
    items.push(state);
    if (lua_isfunction(state, -1)) {
        const Engine::ReadOnly read_only(engine);
        if (!engine.call(0, 1, origin)) {
            return false;
        }
    }
    if (lua_isnil(state, -1)) {
        lua_newtable(state);
        lua_replace(state, -2);
    }
    if (!lua_istable(state, -1)) {
        engine.complain(origin, {.message = "'items' must return a list, got " +
                                            kind_of(state, lua_gettop(state)),
                                 .word = "items"});
        lua_pop(state, 1);
        return false;
    }
    state::push_contents(state, lua_gettop(state));
    lua_remove(state, -2);
    if (lua_rawlen(state, -1) == 0) {
        lua_pushnil(state);
        if (lua_next(state, -2) != 0) {
            lua_pop(state, 1);
            engine.complain(origin,
                            {.message = "'items' must return a list, but the first key of this "
                                        "table is " +
                                        shown_value(state, lua_gettop(state)) +
                                        ". Go through it with pairs() and put what you need "
                                        "into a list",
                             .word = "items"});
            lua_pop(state, 1);
        }
    }
    return true;
}

// Whether two plain tables say the same, so that nothing has to be made again
// if a function returns new tables each time. left: how much to compare at most.
bool same_content(lua_State *state, int first, int second, int &left, int depth = 0) {
    first = lua_absindex(state, first);
    second = lua_absindex(state, second);
    if (lua_rawequal(state, first, second) != 0) {
        return true;
    }
    if (depth > 8 || !lua_istable(state, first) || !lua_istable(state, second) || --left < 0) {
        return false;
    }
    lua_checkstack(state, 6);
    const int top = lua_gettop(state);
    if (lua_getmetatable(state, first) != 0 || lua_getmetatable(state, second) != 0) {
        lua_settop(state, top);
        return false;
    }
    int balance = 0;
    for (lua_pushnil(state); lua_next(state, first) != 0; lua_pop(state, 1)) {
        lua_pushvalue(state, -2);
        lua_rawget(state, second);
        const bool same = same_content(state, -2, -1, left, depth + 1);
        lua_pop(state, 1);
        if (!same) {
            lua_settop(state, top);
            return false;
        }
        ++balance;
    }
    for (lua_pushnil(state); lua_next(state, second) != 0; lua_pop(state, 1)) {
        --balance;
    }
    return balance == 0;
}

class Each final : public Group {
  public:
    // Takes the items, the key and the function on top of the stack.
    Each(Elements &elements, const Spot &spot, const Place &place)
        : Group(elements, spot, place, "ui.each") {
        auto *state = elements.engine().state();
        function_ = Reference(state);
        has_key_ = !lua_isnil(state, -1);
        key_ = Reference(state);
        items_ = Reference(state);
    }
    ~Each() override {
        auto *state = elements_.engine().state();
        for (auto *reference : {&items_, &key_, &function_}) {
            reference->release(state);
        }
    }

    int push_content(lua_State *state, const Piece &piece) const override {
        function_.push(state);
        piece.item().push(state);
        lua_pushinteger(state, piece.position());
        return 2;
    }

  private:
    std::span<Piece *const> pieces() const noexcept override { return list_; }

    void run() override {
        auto &engine = elements_.engine();
        auto *state = engine.state();
        const int top = lua_gettop(state);
        lua_checkstack(state, 12);
        const Step step(elements_, Step::Kind::group, Block::place(), "ui.each");
        if (step.allowed() && push_items(engine, items_, origin())) {
            update(state, lua_gettop(state), step);
        }
        if (step.too_many()) {
            for (auto *piece : std::exchange(list_, {})) {
                remove(piece);
            }
        }
        lua_settop(state, top);
    }

    // Pushes what tells the item on top of the stack apart from others.
    void push_key(lua_State *state, std::size_t position) {
        const int item = lua_gettop(state);
        if (has_key_) {
            lua_pushcfunction(state, [](lua_State *from) {
                if (lua_isfunction(from, 1)) {
                    lua_call(from, 1, 1);
                } else if (lua_istable(from, 2) || lua_isuserdata(from, 2)) {
                    lua_insert(from, 1);
                    lua_gettable(from, 1);
                } else {
                    lua_pushnil(from);
                }
                return 1;
            });
            key_.push(state);
            lua_pushvalue(state, item);
            const Engine::ReadOnly read_only(elements_.engine());
            if (!elements_.engine().call(2, 1, origin())) {
                lua_pushvalue(state, item);
                return;
            }
            const bool valid =
                lua_type(state, -1) != LUA_TNIL &&
                (lua_type(state, -1) != LUA_TNUMBER || !std::isnan(lua_tonumber(state, -1)));
            if (valid) {
                return;
            }
            elements_.engine().complain(origin(), {.message = "entry " + std::to_string(position) +
                                                              " of the list has no value for 'key'",
                                                   .word = "key"});
            lua_pop(state, 1);
        }
        lua_pushvalue(state, item);
        if (lua_type(state, -1) == LUA_TNUMBER && std::isnan(lua_tonumber(state, -1))) {
            lua_pop(state, 1);
            lua_pushliteral(state, "nan");
        }
    }

    void update(lua_State *state, int items, const Step &step) {
        auto &engine = elements_.engine();
        auto count = static_cast<std::size_t>(lua_rawlen(state, items));
        if (count > max_children) {
            engine.complain(origin(), {.message = "this list has " + std::to_string(count) +
                                                  " entries, and only the first " +
                                                  std::to_string(max_children) +
                                                  " are shown. For long lists, use ui.list"});
            count = max_children;
        }
        // Finds the pieces that are still needed. Most lists change little, so
        // the next old one is often right.
        auto old = std::exchange(list_, {});
        std::size_t next = 0;
        int by_key = 0;
        std::size_t start = Group::start();
        const auto take = [&](int key) -> Piece * {
            while (next < old.size() && !old[next]) {
                ++next;
            }
            if (next == old.size()) {
                return nullptr;
            }
            old[next]->key().push(state);
            const bool same = lua_rawequal(state, -1, key) != 0;
            lua_pop(state, 1);
            if (same) {
                return std::exchange(old[next++], nullptr);
            }
            if (by_key == 0) {
                lua_newtable(state);
                lua_insert(state, key - 1);
                by_key = key - 1;
                ++key;
                for (auto i = old.size(); i-- > next;) {
                    if (old[i]) {
                        old[i]->key().push(state);
                        lua_pushinteger(state, static_cast<lua_Integer>(i + 1));
                        lua_rawset(state, by_key);
                    }
                }
            }
            lua_pushvalue(state, key);
            lua_rawget(state, by_key);
            const auto found = static_cast<std::size_t>(lua_tointeger(state, -1));
            lua_pop(state, 1);
            return found == 0 ? nullptr : std::exchange(old[found - 1], nullptr);
        };
        // First the old ones, so that removed elements are gone before new ones
        // come and nothing is moved without need.
        struct Match {
            Piece *piece;
            std::size_t position;
        };
        std::vector<Match> matches;
        matches.reserve(count);
        if (has_key_) {
            find_equal_keys(state, items, count, step);
        }
        for (std::size_t i = 1; i <= count && !step.over(); ++i) {
            lua_rawgeti(state, items, static_cast<lua_Integer>(i));
            if (!lua_toboolean(state, -1)) {
                lua_pop(state, 1);
                continue;
            }
            push_key(state, i);
            matches.push_back({take(lua_gettop(state)), i});
            lua_pop(state, 2);
        }
        for (auto *piece : old) {
            remove(piece);
        }
        for (const auto &[piece, position] : matches) {
            next_index_ = start;
            lua_rawgeti(state, items, static_cast<lua_Integer>(position));
            if (piece) {
                list_.push_back(piece);
                piece->item().push(state);
                int most = 10000;
                if (!same_content(state, -1, -2, most)) {
                    lua_pushvalue(state, -2);
                    piece->change_item();
                }
                lua_pop(state, 2);
                move(*piece, start);
            } else if (step.over()) {
                lua_pop(state, 1);
                continue;
            } else {
                push_key(state, position);
                const bool own_key = has_key_;
                Reference key;
                if (own_key) {
                    key = Reference(state);
                } else {
                    lua_pop(state, 1);
                }
                const Reference item(state);
                list_.push_back(&scope_.add<Piece>(elements_, *this, item, key,
                                                   static_cast<std::uint32_t>(position)));
            }
            start += list_.back()->count();
        }
        next_index_.reset();
    }

    // Entries with the same key still appear, but are made again without need.
    void find_equal_keys(lua_State *state, int items, std::size_t count, const Step &step) {
        lua_newtable(state);
        const int seen = lua_gettop(state);
        for (std::size_t i = 1; i <= count && !step.over(); ++i, lua_settop(state, seen)) {
            lua_rawgeti(state, items, static_cast<lua_Integer>(i));
            if (!lua_toboolean(state, -1)) {
                continue;
            }
            push_key(state, i);
            lua_pushvalue(state, -1);
            if (lua_rawget(state, seen) != LUA_TNIL) {
                elements_.engine().complain(
                    origin(),
                    {.message = "entries " + std::to_string(lua_tointeger(state, -1)) + " and " +
                                std::to_string(i) + " of the list have the same 'key', " +
                                shown_value(state, seen + 2) +
                                ". Choose a field that is different for each",
                     .word = "key"},
                    Problem::Severity::warning);
                break;
            }
            lua_pop(state, 1);
            lua_pushinteger(state, static_cast<lua_Integer>(i));
            lua_rawset(state, seen);
        }
        lua_settop(state, seen - 1);
    }

    // Moves the elements of a piece so that the first one is at an index.
    void move(const Piece &piece, std::size_t index);

    Reference items_, key_, function_;
    bool has_key_ = false;
    std::vector<Piece *> list_;
};

class When final : public Group {
  public:
    // Takes the condition, the function and the other function on top of the
    // stack.
    When(Elements &elements, const Spot &spot, const Place &place)
        : Group(elements, spot, place, "ui.when") {
        auto *state = elements.engine().state();
        otherwise_ = Reference(state);
        function_ = Reference(state);
        condition_ = Reference(state);
    }
    ~When() override {
        auto *state = elements_.engine().state();
        for (auto *reference : {&condition_, &function_, &otherwise_}) {
            reference->release(state);
        }
    }

    int push_content(lua_State *state, const Piece & /*piece*/) const override {
        (*shown_ ? function_ : otherwise_).push(state);
        if (lua_isnil(state, -1)) {
            return -1; // there is no "otherwise"
        }
        return 0;
    }

  private:
    std::span<Piece *const> pieces() const noexcept override { return {&piece_, piece_ ? 1U : 0U}; }

    void run() override {
        auto &engine = elements_.engine();
        auto *state = engine.state();
        lua_checkstack(state, 8);
        constexpr std::string_view name = "ui.when";
        const Step step(elements_, Step::Kind::group, Block::place(), name);
        if (!step.allowed()) {
            return;
        }
        condition_.push(state);
        bool now = false;
        {
            const Engine::ReadOnly read_only(engine);
            if (engine.call(0, 1, origin())) {
                now = lua_toboolean(state, -1) != 0;
                lua_pop(state, 1);
            }
        }
        // Looks for mistakes in the other one, but only twice in what shows
        // itself again.
        if (engine.rehearses() && !shown_ && step.doubts(Block::place(), name) < 2) {
            const Step other(elements_, Step::Kind::doubt, Block::place(), name);
            const Engine::Doubt doubt(engine);
            const auto count = engine.rehearsal_count();
            show(!now);
            engine.rehearse_since(count);
        }
        if (shown_ != now) {
            show(now);
        }
    }
    void show(bool condition) {
        shown_ = condition;
        remove(std::exchange(piece_, nullptr));
        piece_ = &scope_.add<Piece>(elements_, *this);
    }

    Reference condition_, function_, otherwise_;
    std::optional<bool> shown_;
    Piece *piece_ = nullptr;
};

} // namespace

// ----------------------------------------------------------------- ui.list

// The rows of a list that exist right now.
class ListRows final : public Effect {
  public:
    // Takes the items and the function on top of the stack.
    ListRows(Elements &elements, const ui::Node &list, const Place &place)
        : elements_(elements), list_(list.handle()), place_(place) {
        auto *state = elements.engine().state();
        function_ = Reference(state);
        items_ = Reference(state);
        lua_pushnil(state);
        contents_ = Reference(state);
    }
    ~ListRows() override {
        rows_.clear();
        auto *state = elements_.engine().state();
        for (auto *reference : {&items_, &function_, &contents_}) {
            reference->release(state);
        }
    }

    void fill(std::size_t index, const ui::Node &node) {
        // The list has destroyed those that are far out of sight.
        if (rows_.size() >= enough_) {
            std::erase_if(
                rows_, [&](const auto &row) { return !elements_.context().find(row->parent()); });
            // Not each time, because then many rows would take forever.
            enough_ = rows_.size() * 2 + 16;
        }
        rows_.push_back(std::make_unique<Row>(*this, node, index));
        rows_.back()->scope.add<Piece>(elements_, *rows_.back());
    }

  private:
    struct Row final : Block {
        Row(const ListRows &owner, const ui::Node &node, std::size_t number)
            : Block(node.handle(), owner.place_, "a row"), rows(owner), index(number) {}
        int push_content(lua_State *state, const Piece & /*piece*/) const override {
            rows.function_.push(state);
            rows.contents_.push(state);
            lua_rawgeti(state, -1, static_cast<lua_Integer>(index) + 1);
            lua_remove(state, -2);
            lua_pushinteger(state, static_cast<lua_Integer>(index) + 1);
            return 2;
        }
        std::size_t index_of(const Piece & /*piece*/) const override { return 0; }

        const ListRows &rows;
        std::size_t index;
        Scope scope;
    };

    void run() override {
        auto &engine = elements_.engine();
        auto *state = engine.state();
        lua_checkstack(state, 8);
        auto *list = elements_.context().find(list_);
        if (!push_items(engine, items_, place_.origin("items")) || !list) {
            return;
        }
        const auto count = std::min<std::size_t>(lua_rawlen(state, -1), max_rows);
        contents_.replace(state);
        rows_.clear();
        list->set(Prop::count, ui::Value::number(static_cast<float>(count)));
        list->refresh_rows();
        if (engine.rehearses() && count > 0) {
            sample_ = elements_.context().create(Element::column);
            fill(0, *sample_);
        }
    }
    void pause() noexcept override {
        Effect::pause();
        for (const auto &row : rows_) {
            row->scope.pause();
        }
    }
    void resume() override {
        Effect::resume();
        for (const auto &row : rows_) {
            row->scope.resume();
        }
    }
    void retire() noexcept override {
        Effect::retire();
        for (const auto &row : rows_) {
            row->scope.clear();
        }
    }

    Elements &elements_;
    ui::Handle list_;
    Reference items_, function_, contents_;
    Place place_;
    ui::NodePtr sample_; // a row to check, when there is no list on screen
    std::vector<std::unique_ptr<Row>> rows_;
    std::size_t enough_ = 0; // from here on it looks for rows that are gone
};

void Elements::fill_row(ui::Node & /*list*/, std::uint32_t callback, std::size_t index,
                        ui::Node &row) {
    const auto *found = handler(callback);
    if (found && found->rows()) {
        const Untracked untracked;
        found->rows()->fill(index, row);
    }
}

// ----------------------------------------------------------------- Building

namespace {

void Each::move(const Piece &piece, std::size_t index) {
    const auto *parent = elements_.context().find(Block::parent());
    const auto count = piece.count();
    if (!parent || count == 0 || parent->child(index) == piece.first()) {
        return;
    }
    // Its elements are together somewhere after this place.
    std::size_t from = index + 1;
    while (from < parent->child_count() && parent->child(from) != piece.first()) {
        ++from;
    }
    for (std::size_t i = 0; i < count; ++i) {
        if (auto *node = parent->child(from + i)) {
            node->move_to(index + i);
        }
    }
}

std::size_t Piece::count() const noexcept {
    return group_ ? group_->count() : elements_.context().find(node_) ? 1 : 0;
}

const ui::Node *Piece::first() const {
    return group_ ? group_->first() : elements_.context().find(node_);
}

void Piece::remove_elements() {
    if (group_) {
        group_->remove_elements();
        group_ = nullptr;
    }
    content_.clear();
    if (auto *node = elements_.context().find(std::exchange(node_, {}))) {
        node->remove();
    }
}

void Piece::show(lua_State *state, int index, bool called) {
    auto &engine = elements_.engine();
    if (!lua_toboolean(state, index)) {
        if (called && block_.is_window() && lua_isnil(state, index)) {
            const auto origin = block_.origin();
            const auto call = origin.element.substr(origin.element.find('.') + 1);
            engine.complain(origin,
                            {.message = "the function for 'content' returned nothing. Is 'return' "
                                        "missing before the element?",
                             .word = "content",
                             .call = std::string(call)});
        }
        return;
    }
    const auto *description = description_at(state, index);
    if (block_.takes_text() && lua_type(state, index) != LUA_TUSERDATA) {
        auto text = read_value(state, index, Prop::text, From::function);
        auto *parent = elements_.context().find(block_.parent());
        if (text && parent) {
            if (!text->text().empty()) {
                auto node = elements_.context().create(Element::text);
                node->set(Prop::text, std::move(*text));
                node_ = parent->append(std::move(node))->handle();
            }
            return;
        }
    }
    if (!description) {
        std::string message = "the function must return one element, got " + kind_of(state, index);
        if (can_be_text(state, index)) {
            message += ". To show a text, return ui.text { ... }";
        } else if (lua_istable(state, index)) {
            message += ". To show several elements, return them in a ui.row or ui.column";
        }
        engine.complain(block_.origin(), {.message = std::move(message)});
        return;
    }
    if (description->kind != Description::Kind::element) {
        if (block_.is_window() && description->kind == Description::Kind::each) {
            engine.complain(block_.origin(),
                            {.message = "'content' returns ui.each itself, so the elements are "
                                        "below each other. Put it in a ui.row or ui.column",
                             .word = "content"},
                            Problem::Severity::warning);
        }
        group_ = add_group(elements_, state, index,
                           {.parent = block_.parent(), .outer = &block_, .piece = this});
        return;
    }
    const Untracked untracked;
    auto node = Builder(elements_).element(index);
    if (auto *parent = elements_.context().find(block_.parent())) {
        node_ = node->handle();
        auto *made = parent->insert(std::move(node), block_.index_of(*this));
        if (made && block_.is_window() && !made->is_set(Prop::grow) &&
            made->get(Prop::height).kind() == ui::Value::Kind::automatic) {
            made->set(Prop::grow, ui::Value::number(1)); // as large as the window
        }
    }
}

ui::NodePtr Builder::element(int index) {
    const auto &description = *static_cast<Description *>(lua_touserdata(state_, index));
    const Place place{.line = description.line, .file = description.file, .type = description.type};
    auto node = elements_.context().create(description.type);
    const Step step(elements_, Step::Kind::element, place, place.name());
    if (!step.allowed()) {
        return node;
    }
    lua_checkstack(state_, 20);
    const int top = lua_gettop(state_);
    lua_getiuservalue(state_, index, 1);
    lua_pushliteral(state_, "visible");
    if (lua_rawget(state_, top + 1) == LUA_TFUNCTION) {
        lua_pushvalue(state_, index);
        engine_.scope().add<Visibility>(elements_, *node, place);
    } else {
        lua_pop(state_, 1);
        fill(*node, top + 1, place);
    }
    lua_settop(state_, top);
    return node;
}

// Pushes the tables of the option "style" and returns where they are.
std::vector<int> Builder::styles(int options, const Place &place) {
    std::vector<int> result;
    lua_pushliteral(state_, "style");
    lua_rawget(state_, options);
    const int style = lua_gettop(state_);
    if (lua_isnil(state_, style)) {
        return result;
    }
    const auto wrong = [&](int index) {
        complain(engine_, place,
                 "'style' must be a table with options, or a list of such tables, got " +
                     kind_of(state_, index),
                 "style");
    };
    if (!lua_istable(state_, style)) {
        wrong(style);
    } else if (const auto count = lua_rawlen(state_, style); count == 0) {
        result.push_back(style);
    } else {
        for (std::size_t i = 1; i <= std::min<std::size_t>(count, 20); ++i) {
            lua_checkstack(state_, 10);
            lua_rawgeti(state_, style, static_cast<lua_Integer>(i));
            if (lua_istable(state_, -1)) {
                result.push_back(lua_gettop(state_));
            } else if (lua_toboolean(state_, -1) != 0) {
                wrong(lua_gettop(state_));
            }
        }
    }
    return result;
}

void Builder::unknown_option(const std::string &name, const Place &place, ui::State state,
                             std::string_view only) {
    const auto accepts = [&](Prop prop) {
        return script::accepts(prop, place.type, state) &&
               (only.empty() || in_list(only, ui::info(prop).name));
    };
    const auto *prop = ui::find_prop(name);
    if (prop && !is_internal(*prop) && state == ui::State::tooltip) {
        return complain(engine_, place, "'" + name + "' has no effect on a tooltip", name);
    }
    if (prop && !is_internal(*prop)) {
        std::string others;
        int count = 0;
        for (std::size_t i = 0; i < ui::type_count; ++i) {
            const auto type = static_cast<Element>(i);
            if (ui::info(*prop).accepts(type) && ++count <= 6) {
                others += (others.empty() ? "" : ", ") + std::string(element_name(type));
            }
        }
        return complain(
            engine_, place,
            std::string(place.name()) + " has no option '" + name + "'. It is for " + others, name);
    }
    Suggestion suggestion(name);
    for (std::size_t i = 0; i < ui::prop_count; ++i) {
        if (accepts(static_cast<Prop>(i))) {
            suggestion.consider(ui::info(static_cast<Prop>(i)).name);
        }
    }
    if (state == ui::State::normal) {
        suggestion.consider("style");
    }
    if (place.type == Element::list) {
        suggestion.consider("items");
    }
    suggestion.consider_synonyms(property_synonyms, [&](std::string_view meant) {
        const auto *known = ui::find_prop(meant);
        return known && accepts(*known);
    });
    complain(engine_, place,
             "Unknown option '" + name + "' for " + std::string(place.name()) + "." +
                 suggestion.question(),
             name, std::string(suggestion.best()));
}

// Notes which layer has the last word on each option. own: the table that is not
// a style.
void Builder::choose(int table, int layer, int own, const Place &place, ui::State state,
                     std::string_view only, Chosen &chosen) {
    for (lua_pushnil(state_); lua_next(state_, table) != 0; lua_pop(state_, 1)) {
        if (lua_type(state_, -2) != LUA_TSTRING) {
            continue;
        }
        const std::string_view name = lua_tostring(state_, -2);
        const auto *prop = ui::find_prop(name);
        if (!only.empty() && !in_list(only, name)) {
            if (lua_rawequal(state_, table, own) == 0) {
                unknown_option(std::string(name), place, state, only);
            }
            continue; // Window has checked its own options
        }
        if (prop && accepts(*prop, place.type, state)) {
            chosen[static_cast<std::size_t>(*prop)] = static_cast<std::int8_t>(layer);
        } else if (name != "style" && !(name == "items" && place.type == Element::list)) {
            unknown_option(std::string(name), place, state, only);
        }
    }
}

void Builder::fill(ui::Node &node, int options, const Place &place, std::string_view only) {
    const int top = lua_gettop(state_);
    lua_checkstack(state_, 40);
    auto layers = styles(options, place);
    layers.push_back(options);
    Chosen chosen;
    chosen.fill(-1);
    for (std::size_t i = 0; i < layers.size(); ++i) {
        choose(layers[i], static_cast<int>(i), options, place, ui::State::normal, only, chosen);
    }
    const auto push_chosen = [&](std::size_t prop, const std::vector<int> &tables) {
        const std::string_view name = ui::info(static_cast<Prop>(prop)).name;
        lua_pushlstring(state_, name.data(), name.size());
        lua_rawget(state_, tables[static_cast<std::size_t>(chosen[prop])]);
        return lua_gettop(state_);
    };
    // Functions fail from then on, and each would say so.
    const auto over = [&] { return elements_.step && elements_.step->over(); };
    for (std::size_t i = 0; i < ui::prop_count && !over(); ++i) {
        const auto prop = static_cast<Prop>(i);
        if (chosen[i] < 0 || (ui::info(prop).kinds & ui::PropInfo::is_style) != 0) {
            continue;
        }
        const int value = push_chosen(i, layers);
        // Visibility takes care of the function.
        if (prop != Prop::visible || !lua_isfunction(state_, value)) {
            apply(node, prop, ui::State::normal, value, place);
        }
        lua_settop(state_, value - 1);
    }
    for (const auto &[state_prop, state] : state_names) {
        if (chosen[static_cast<std::size_t>(state_prop)] < 0) {
            continue;
        }
        const std::string_view name = ui::info(state_prop).name;
        const int before = lua_gettop(state_);
        std::vector<int> tables;
        for (const int layer : layers) {
            lua_pushlstring(state_, name.data(), name.size());
            lua_rawget(state_, layer);
            if (lua_istable(state_, -1)) {
                tables.push_back(lua_gettop(state_));
            } else if (lua_toboolean(state_, -1) != 0) {
                complain(engine_, place,
                         "'" + std::string(name) +
                             "' must be a table with options, such as { opacity = 0.5 }, got " +
                             kind_of(state_, lua_gettop(state_)),
                         std::string(name));
            }
        }
        const auto normal = chosen;
        chosen.fill(-1);
        for (std::size_t i = 0; i < tables.size(); ++i) {
            choose(tables[i], static_cast<int>(i), options, place, state, {}, chosen);
        }
        for (std::size_t i = 0; i < ui::prop_count && !over(); ++i) {
            if (chosen[i] >= 0) {
                const int value = push_chosen(i, tables);
                apply(node, static_cast<Prop>(i), state, value, place);
                lua_settop(state_, value - 1);
            }
        }
        chosen = normal;
        lua_settop(state_, before);
    }
    if (only.empty()) {
        inside(node, options, place);
    }
    lua_settop(state_, top);
}

void Builder::apply(ui::Node &node, Prop prop, ui::State state, int value, const Place &place) {
    if (lua_isnil(state_, value)) {
        return;
    }
    const auto &info = ui::info(prop);
    const std::string name(info.name);
    if (!ui::allowed_in(prop, state)) {
        return complain(engine_, place, refusal(prop, state), name);
    }
    if (info.accepts(ui::Value::Kind::callback) &&
        (lua_isfunction(state_, value) || !info.accepts(ui::Value::Kind::text))) {
        if (!lua_isfunction(state_, value)) {
            return complain(engine_, place,
                            "'" + name + "' must be a function, got " + kind_of(state_, value),
                            name);
        }
        lua_pushvalue(state_, value);
        const auto &handler = engine_.scope().add<Handler>(elements_, place, prop);
        node.set(prop, ui::Value::callback(handler.number()), state);
        engine_.rehearse([&elements = elements_, number = handler.number(),
                          element = node.handle()] { elements.rehearse(number, element); });
        return;
    }
    if (lua_isfunction(state_, value)) {
        lua_pushvalue(state_, value);
        engine_.scope().add<PropertyEffect>(elements_, node, prop, state, place);
        return;
    }
    if (prop == Prop::password_for) {
        if (!elements_.set_password_for(node, state_, value)) {
            complain(engine_, place, "'" + name + "' " + no_object(state_, value), name);
        }
        return;
    }
    if (lua_istable(state_, value) && takes_parts(prop, place.type)) {
        lua_pushvalue(state_, value);
        if (parts_change(state_, value)) {
            engine_.scope().add<PropertyEffect>(elements_, node, prop, state, place);
        } else if (auto text = read_parts(elements_, place, engine_.scope(), From::config)) {
            node.set(prop, std::move(*text), state);
        }
        return;
    }
    auto read = read_value(state_, value, prop, From::config);
    if (read) {
        if (prop == Prop::id && engine_.simulated()) {
            elements_.seen_ids.emplace_back(read->text());
        }
        elements_.note_gpu(node, prop, *read, place.file, place.line);
        node.set(prop, std::move(*read), state);
        return;
    }
    auto &error = read.error();
    complain(engine_, place, std::string(place.name()) + ": '" + name + "' " + error.message,
             error.word.empty() ? name : error.word, error.suggestion);
}

// The entries without a name.
void Builder::inside(ui::Node &node, int options, const Place &place) {
    const auto list = positions(state_, options);
    const auto type = node.type();
    if (type == Element::list) {
        lua_pushliteral(state_, "items");
        const int items = lua_rawget(state_, options);
        lua_rawgeti(state_, options, list.empty() ? 1 : list.front());
        if ((items != LUA_TFUNCTION && items != LUA_TTABLE) || !lua_isfunction(state_, -1)) {
            return complain(engine_, place,
                            "ui.list needs 'items', a function that returns the list, and a "
                            "function without a name that makes the element for one of them");
        }
        auto &rows = engine_.scope().add<ListRows>(elements_, node, place);
        lua_pushnil(state_);
        const auto &handler = engine_.scope().add<Handler>(elements_, place, Prop::on_row, &rows);
        node.set(Prop::on_row, ui::Value::callback(handler.number()));
        return;
    }
    if (list.empty()) {
        return;
    }
    lua_rawgeti(state_, options, list.front());
    const int first = lua_gettop(state_);
    if (shows_text(type) && list.size() == 1 && can_be_text(state_, first)) {
        return apply(node, Prop::text, ui::State::normal, first, place);
    }
    if (holds_elements(type)) {
        const Group *previous = nullptr;
        std::uint32_t before = 0;
        return children(node, options, list, place, previous, before);
    }
    if (type == Element::text) {
        lua_createtable(state_, static_cast<int>(std::min<std::size_t>(list.size(), 1000)), 0);
        bool only_text = true;
        for (const auto position : list) {
            lua_rawgeti(state_, options, position);
            only_text = only_text && !lua_isuserdata(state_, -1);
            if (!only_text) {
                lua_replace(state_, first);
                break;
            }
            lua_rawseti(state_, first + 1, position);
        }
        if (only_text) {
            return apply(node, Prop::text, ui::State::normal, first + 1, place);
        }
    }
    if (!lua_toboolean(state_, first)) {
        return;
    }
    std::string message = std::string(place.name()) + " cannot have " +
                          (type == Element::text ? kind_of(state_, first) : "anything") + " inside";
    if ((type == Element::icon || type == Element::image) && can_be_text(state_, first)) {
        message += type == Element::icon ? ". Write ui.icon { name = ... }"
                                         : ". Write ui.image { source = ... }";
    }
    complain(engine_, place, std::move(message));
}

// Adds the entries of a table at these positions. A table without names among
// them counts as if its entries were written here.
void Builder::children(ui::Node &node, int table, const std::vector<lua_Integer> &list,
                       const Place &place, const Group *&previous, std::uint32_t &before) {
    const auto &step = *elements_.step;
    auto count = node.child_count();
    for (const auto position : list) {
        if (step.over()) {
            return;
        }
        if (++count > max_children) {
            return complain(engine_, place, "there are too many elements in one place");
        }
        lua_checkstack(state_, 10);
        lua_rawgeti(state_, table, position);
        const int child = lua_gettop(state_);
        if (const auto *description = description_at(state_, child)) {
            if (description->kind == Description::Kind::element) {
                node.append(element(child));
                ++before;
            } else if (const auto *group = add_group(
                           elements_, state_, child,
                           {.parent = node.handle(), .previous = previous, .before = before})) {
                previous = group;
                before = 0;
            }
        } else if (can_be_text(state_, child)) {
            auto text = elements_.context().create(Element::text);
            auto text_place = place;
            text_place.type = Element::text;
            apply(*text, Prop::text, ui::State::normal, child, text_place);
            node.append(std::move(text));
            ++before;
        } else if (lua_istable(state_, child)) {
            const auto inner = positions(state_, child);
            lua_pushnil(state_);
            bool named = false;
            while (lua_next(state_, child) != 0) {
                named = named || lua_type(state_, -2) == LUA_TSTRING;
                lua_pop(state_, 1);
            }
            const bool endless = step.depth() >= max_depth;
            if (named || endless) {
                complain(engine_, place,
                         "entry " + std::to_string(position) + " of " + std::string(place.name()) +
                             " is a plain table, not an element. Is there a ui.row or something "
                             "like it missing before it?");
                if (endless) {
                    step.stop({});
                }
            } else if (const Step deeper(elements_, Step::Kind::table, place, "a table");
                       deeper.allowed()) {
                children(node, child, inner, place, previous, before);
            }
        } else if (!lua_isboolean(state_, child)) {
            complain(engine_, place,
                     "entry " + std::to_string(position) + " of " + std::string(place.name()) +
                         " must be an element, got " + kind_of(state_, child));
        }
        lua_settop(state_, child - 1);
    }
}

// Checks the options of ui.each or ui.when at an index and starts it. Null if
// something important is wrong.
const Group *add_group(Elements &elements, lua_State *state, int index, const Spot &spot) {
    auto &engine = elements.engine();
    const auto &description = *static_cast<Description *>(lua_touserdata(state, index));
    const bool each = description.kind == Description::Kind::each;
    const Place place{.line = description.line, .file = description.file, .type = {}};
    const auto wrong = [&](std::string message, std::string word) {
        engine.complain({.element = {}, .file = place.file, .line = place.line},
                        {.message = std::move(message),
                         .word = std::move(word),
                         .call = each ? "each" : "when"});
        return nullptr;
    };
    const int top = lua_gettop(state);
    lua_checkstack(state, 12);
    lua_getiuservalue(state, index, 1);
    const int options = lua_gettop(state);
    const auto push_option = [&](const char *name) {
        lua_pushstring(state, name);
        return lua_rawget(state, options);
    };
    const auto list = positions(state, options);
    Group *group = nullptr;
    if (each) {
        const int items = push_option("items");
        const int key = push_option("key");
        lua_rawgeti(state, options, list.empty() ? 1 : list.front());
        if (items != LUA_TFUNCTION && items != LUA_TTABLE) {
            wrong(items == LUA_TNIL ? "ui.each needs 'items', a function that returns a list"
                                    : "ui.each: 'items' must be a function that returns a list, "
                                      "got " +
                                          kind_of(state, options + 1),
                  "items");
        } else if (!lua_isfunction(state, -1)) {
            wrong("ui.each needs a function without a name that returns the element for one entry",
                  {});
        } else if (key != LUA_TNIL && key != LUA_TSTRING && key != LUA_TFUNCTION) {
            wrong("ui.each: 'key' must be the name of a field, or a function, got " +
                      kind_of(state, options + 2),
                  "key");
        } else {
            group = &engine.scope().add<Each>(elements, spot, place);
        }
    } else {
        const int condition = push_option("condition");
        lua_rawgeti(state, options, list.empty() ? 1 : list.front());
        const int otherwise = push_option("otherwise");
        if (condition != LUA_TFUNCTION) {
            wrong("ui.when needs 'condition', a function that returns whether to show something. "
                  "Write condition = function() return ... end",
                  "condition");
        } else if (!lua_isfunction(state, -2) ||
                   (otherwise != LUA_TNIL && otherwise != LUA_TFUNCTION)) {
            wrong("ui.when needs a function without a name that returns the element, and "
                  "'otherwise' can be another one",
                  {});
        } else {
            group = &engine.scope().add<When>(elements, spot, place);
        }
    }
    lua_settop(state, top);
    return group;
}

// The place in a window for its content.
class WindowBlock final : public Block {
  public:
    WindowBlock(const ui::Node &root, const Place &place, const Reference &content,
                std::function<int(lua_State *)> push)
        : Block(root.handle(), place, "content"), content_(content), push_(std::move(push)) {}
    int push_content(lua_State *state, const Piece & /*piece*/) const override {
        content_.push(state);
        if (!lua_isfunction(state, -1)) {
            return -1;
        }
        return push_ ? push_(state) : 0;
    }
    std::size_t index_of(const Piece & /*piece*/) const override { return 0; }
    bool is_window() const noexcept override { return true; }

  private:
    Reference content_; // belongs to the window
    std::function<int(lua_State *)> push_;
};

// The place in a tooltip for what the function of the option "tooltip" returns.
class TooltipBlock final : public Block {
  public:
    // Takes the function on top of the stack.
    TooltipBlock(Engine &engine, const ui::Node &box, const Place &place)
        : Block(box.handle(), place, "tooltip"), engine_(engine), function_(engine.state()) {}
    ~TooltipBlock() override { function_.release(engine_.state()); }
    int push_content(lua_State *state, const Piece & /*piece*/) const override {
        function_.push(state);
        return 0;
    }
    std::size_t index_of(const Piece & /*piece*/) const override { return 0; }
    bool takes_text() const noexcept override { return true; }

  private:
    Engine &engine_;
    Reference function_; // its own, because the element may go first
};

} // namespace

void Elements::note_gpu(gpu::Reason reason) {
    if (engine_.simulated() && !std::ranges::contains(gpu_reasons, reason)) {
        gpu_reasons.push_back(std::move(reason));
    }
}

void Elements::note_gpu(ui::Node &node, Prop prop, const ui::Value &value, std::uint16_t file,
                        std::uint32_t line) {
    std::optional<gpu::Feature> feature;
    if (prop == Prop::code) {
        feature = gpu::Feature::shader;
    } else if (prop == Prop::blur && value.number() > 0) {
        feature = gpu::Feature::blur;
    } else if (prop == Prop::source && value.text().starts_with(ui::live_prefix)) {
        feature = gpu::Feature::live_window;
    }
    if (feature) {
        auto place = engine_.place_name(file, line);
        node.set(Prop::place, ui::Value::text(place));
        note_gpu({*feature, std::move(place)});
    }
}

ui::Defaults &Elements::change_defaults() {
    if (!defaults_) {
        defaults_ = std::make_shared<ui::Defaults>();
    }
    return *defaults_;
}

void Elements::defaults_changed() {
    if (!defaults_) {
        return;
    }
    for (const auto *content : contents_) {
        if (auto *root = context_.find(content->root_)) {
            content->use_defaults(*root);
        }
    }
}

std::optional<Fault> Elements::set_window_default(WindowKind kind, const std::string &option) {
    auto *state = engine_.state();
    if (!lua_isfunction(state, -1)) {
        if (auto fault = Window::check_option(engine_, kind, option)) {
            lua_pop(state, 1);
            return fault;
        }
    }
    auto &table = window_defaults_[static_cast<std::size_t>(kind)];
    if (!table) {
        lua_newtable(state);
        table = Reference(state);
    }
    table.push(state);
    lua_insert(state, -2);
    lua_setfield(state, -2, option.c_str());
    lua_pop(state, 1);
    for (auto *window : windows) {
        if (window->kind() == kind) {
            window->defaults_changed();
        }
    }
    return std::nullopt;
}

void Elements::set_message_content(const Origin &origin) {
    message_content_.function.release(engine_.state());
    message_content_ = {Reference(engine_.state()), origin.file, origin.line};
}

std::unique_ptr<Content> Elements::fill_message(ui::Node &root,
                                                std::function<int(lua_State *)> push) {
    const auto &[function, file, line] = message_content_;
    return function ? std::make_unique<Content>(*this, root, function,
                                                Origin{.file = file, .line = line}, std::move(push))
                    : nullptr;
}

std::unique_ptr<Content> Elements::fill_tooltip(std::uint32_t callback, ui::Node &box) {
    const auto *found = handler(callback);
    return found ? std::make_unique<Content>(*this, box, *found) : nullptr;
}

Elements::Elements(Engine &engine, ui::Context &context)
    : engine_(engine), context_(context),
      turn_ends_(engine.loop().on_prepare([this] { recent_ = {}; })) {
    static_assert(std::tuple_size_v<decltype(window_defaults_)> == std::size(window_types));
}

Elements::~Elements() {
    while (!contents_.empty()) {
        auto &content = *contents_.back();
        contents_.pop_back();
        content.scope_.clear();
        content.block_.reset();
        content.elements_ = nullptr;
    }
}

Content::Content(Elements &elements, const Window &window, ui::Node &root, const Reference &options,
                 std::string_view names, const Reference &content, const Origin &origin,
                 std::function<int(lua_State *)> push)
    : elements_(&elements), window_(&window), root_(root.handle()), surface_() {
    auto &engine = elements.engine();
    auto *state = engine.state();
    elements.contents_.push_back(this);
    const Untracked untracked;
    const Engine::InScope scope(engine, scope_);
    Place place{.line = origin.line, .file = origin.file, .type = root.type()};
    for (std::int8_t kind = 0; kind < std::ssize(window_types); ++kind) {
        if (window_name(static_cast<WindowKind>(kind)) == origin.element) {
            place.window = kind;
        }
    }
    if (const auto *surface = ui::find_surface(origin.element.substr(3))) {
        surface_ = *surface;
    }
    if (elements.defaults()) {
        use_defaults(root);
    }
    lua_checkstack(state, 10);
    options.push(state);
    Builder(elements).fill(root, lua_gettop(state), place, names);
    lua_pop(state, 1);
    block_ = std::make_unique<WindowBlock>(root, place, content, std::move(push));
    scope_.add<Piece>(elements, *block_);
}

Content::Content(Elements &elements, ui::Node &box, const Handler &tooltip)
    : elements_(&elements), root_(box.handle()), surface_(ui::Surface::tooltip) {
    auto &engine = elements.engine();
    elements.contents_.push_back(this);
    const Untracked untracked;
    const Engine::InScope scope(engine, scope_);
    lua_checkstack(engine.state(), 10);
    tooltip.push_function(engine.state());
    block_ = std::make_unique<TooltipBlock>(engine, box, tooltip.place());
    scope_.add<Piece>(elements, *block_);
}

Content::Content(Elements &elements, ui::Node &root, const Reference &function,
                 const Origin &origin, std::function<int(lua_State *)> push)
    : elements_(&elements), window_(nullptr), root_(root.handle()),
      surface_(ui::Surface::mistakes) {
    elements.contents_.push_back(this);
    const Untracked untracked;
    const Engine::InScope scope(elements.engine(), scope_);
    const Place place{.line = origin.line, .file = origin.file, .type = root.type()};
    block_ = std::make_unique<WindowBlock>(root, place, function, std::move(push));
    scope_.add<Piece>(elements, *block_);
}

void Content::use_defaults(ui::Node &root) const {
    if (root.tree()) {
        root.tree()->use(elements_->defaults(), surface_);
    }
}

Content::~Content() {
    scope_.clear();
    if (elements_) {
        std::erase(elements_->contents_, this);
    }
}

void Elements::rehearse(std::uint32_t number, ui::Handle node) {
    if (const auto *found = handler(number)) {
        const bool previous = set_rehearsing(true);
        const auto *element = context_.find(node);
        const bool password =
            element && element->type() == ui::Type::entry && element->get(Prop::password).boolean();
        const auto outer = submitted_;
        if (password) {
            submitted_ = {.entry = node, .number = ++passwords_};
        }
        found->rehearse(password ? std::optional(submitted_.number) : std::nullopt);
        submitted_ = outer;
        set_rehearsing(previous);
    }
}

void Elements::pause(const Window &window, bool paused) {
    for (auto *content : contents_) {
        if (content->window_ == &window) {
            paused ? content->scope_.pause() : content->scope_.resume();
        }
    }
}

Window *Elements::find_window(std::string_view id) const {
    const auto found =
        std::ranges::find_if(windows, [&](Window *window) { return window->id() == id; });
    return found == windows.end() ? nullptr : *found;
}

ui::Node *Elements::find(std::string_view id) const {
    const auto search = [&](const auto &self, ui::Node &node) -> ui::Node * {
        if (node.get(Prop::id).text() == id) {
            return &node;
        }
        for (std::size_t i = 0; i < node.child_count(); ++i) {
            if (auto *found = self(self, *node.child(i))) {
                return found;
            }
        }
        return nullptr;
    };
    for (const auto *content : contents_) {
        auto *root = context_.find(content->root_);
        if (auto *found = root && !id.empty() ? search(search, *root) : nullptr) {
            return found;
        }
    }
    return nullptr;
}

// ------------------------------------------------- What a config calls

int make_element(lua_State *state, Element type) {
    check_count(state, 1);
    if (lua_isnoneornil(state, 1)) {
        lua_settop(state, 0);
        lua_newtable(state);
    } else if ((shows_text(type) && can_be_text(state, 1)) ||
               (holds_elements(type) && description_at(state, 1))) {
        // ui.text("Hello") for ui.text { "Hello" }
        lua_createtable(state, 1, 0);
        lua_insert(state, 1);
        lua_rawseti(state, 1, 1);
    } else if (!lua_istable(state, 1)) {
        raise(state, {.message = std::string(element_name(type)) +
                                 " needs a table: " + std::string(element_name(type)) +
                                 " { ... }, got " + kind_of(state, 1)});
    }
    return push_description(state, Description::Kind::element, type);
}

namespace {

int make_group(lua_State *state, Description::Kind kind, const char *name,
               std::string_view options) {
    check_count(state, 1);
    if (!lua_istable(state, 1)) {
        raise(state, {.message = std::string(name) + " needs a table: " + name + " { ... }, got " +
                                 kind_of(state, 1)});
    }
    for (lua_pushnil(state); lua_next(state, 1) != 0; lua_pop(state, 1)) {
        if (lua_type(state, -2) == LUA_TSTRING && !in_list(options, lua_tostring(state, -2))) {
            const std::string wrong = lua_tostring(state, -2);
            Suggestion suggestion(wrong);
            suggestion.consider_all(options);
            raise(state, {.message = "Unknown option '" + wrong + "' for " + name + "." +
                                     suggestion.question(),
                          .word = wrong,
                          .suggestion = std::string(suggestion.best()),
                          .call = name + 3});
        }
    }
    return push_description(state, kind, {});
}

// What ui.find returns.
class FoundElement final : public api::Element {
  public:
    FoundElement(Elements &elements, ui::Handle handle) : elements_(elements), handle_(handle) {}
    ui::Handle handle() const noexcept { return handle_; }

    std::string text() override {
        const auto *node = elements_.context().find(handle_);
        if (!node) {
            return {};
        }
        return std::string(node->type() == ui::Type::entry ? node->text()
                                                           : node->get(Prop::text).text());
    }
    Result<void> focus() override {
        auto *node = elements_.context().find(handle_);
        if (node && !node->focus()) {
            return failure("elements take the focus from each other without an end. Look at "
                           "on_focus and on_blur of both");
        }
        return node ? Result<void>() : gone();
    }
    Result<void> clear() override { return with(&ui::Node::clear); }
    Result<void> select_all() override { return with(&ui::Node::select_all); }
    Result<void> scroll_into_view() override { return with(&ui::Node::scroll_into_view); }
    Result<void> scroll_to(double position) override {
        return with(&ui::Node::scroll_to, static_cast<float>(std::min(position, 1e9)));
    }
    Result<void> scroll_to_row(std::int64_t row) override {
        return with(&ui::Node::scroll_to_row, static_cast<std::size_t>(row - 1));
    }

  private:
    template <typename Function, typename... Arguments>
    Result<void> with(Function function, Arguments... arguments) {
        auto *node = elements_.context().find(handle_);
        if (!node) {
            return gone();
        }
        (node->*function)(arguments...);
        return {};
    }
    static Result<void> gone() {
        return failure("this element is no longer on screen. Call ui.find again");
    }
    Elements &elements_;
    ui::Handle handle_;
};

} // namespace

api::Element *Elements::found(ui::Node &node) {
    std::erase_if(found_, [&](const auto &element) {
        const auto handle = static_cast<const FoundElement &>(*element).handle();
        return !element->held() || !context_.find(handle);
    });
    for (const auto &element : found_) {
        if (static_cast<const FoundElement &>(*element).handle() == node.handle()) {
            return element.get();
        }
    }
    found_.push_back(std::make_unique<FoundElement>(*this, node.handle()));
    return found_.back().get();
}

namespace custom {

int ui_each(lua_State *state) {
    return make_group(state, Description::Kind::each, "ui.each", "items|key");
}

int ui_when(lua_State *state) {
    return make_group(state, Description::Kind::when, "ui.when", "condition|otherwise");
}

int ui_find(lua_State *state) {
    check_count(state, 1);
    const auto id = argument<std::string>(state, 1, {.name = "id"});
    const auto &engine = Engine::from(state);
    if (engine.rehearses()) {
        push_sample_object(state, Element_type, 0);
        return 1;
    }
    auto *elements = engine.elements();
    auto *node = elements ? elements->find(id) : nullptr;
    if (node) {
        push_object(state, Element_type, elements->found(*node));
    } else {
        lua_pushnil(state);
    }
    return 1;
}

} // namespace custom

} // namespace minnow::script
