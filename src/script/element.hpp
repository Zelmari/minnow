#pragma once

#include "api/ui.hpp"
#include "base/reactive.hpp"
#include "script/engine.hpp"
#include "ui/defaults.hpp"
#include "ui/tree.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <lua.hpp>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Turns what a config describes into elements.
//
// ui.row { ... } only makes a description: its table and its place in the
// config. Elements are created from it from the outside in, when a window needs
// them, and once for each window. So one description can be used several times,
// and what is inside of something invisible is not created at all.
//
// Everything that belongs to an element is in a Scope: that of its window, its
// entry in ui.each, or its own if it can be hidden. Effects refer to elements
// with a ui::Handle, because a tree may remove elements by itself.
namespace minnow::script {

struct AnyObject;
class Block;
class ChangingDefaults;
class Content;
class Handler;
class ListRows;
class Step;
class Window;
enum class WindowKind : std::uint8_t;

// "ui.bar" and so on.
std::string_view window_name(WindowKind kind) noexcept;

// The options whose value is a table with other options, for one state.
struct StateName {
    ui::Prop prop;
    ui::State state;
};
inline constexpr std::array state_names{
    StateName{ui::Prop::fallback, ui::State::fallback},
    StateName{ui::Prop::hover, ui::State::hover},
    StateName{ui::Prop::pressed, ui::State::pressed},
    StateName{ui::Prop::focused, ui::State::focused},
    StateName{ui::Prop::disabled, ui::State::disabled},
    StateName{ui::Prop::enter, ui::State::enter},
    StateName{ui::Prop::leave, ui::State::leave},
    StateName{ui::Prop::tooltip_style, ui::State::tooltip},
};
// Properties that a config cannot set.
constexpr bool is_internal(ui::Prop prop) noexcept {
    return prop == ui::Prop::count || prop == ui::Prop::on_row || prop == ui::Prop::place;
}
// Whether an element can have a property in this state.
bool accepts(ui::Prop prop, ui::Type type, ui::State state) noexcept;

class Elements {
  public:
    Elements(Engine &engine, ui::Context &context);
    ~Elements();
    Elements(const Elements &) = delete;
    Elements &operator=(const Elements &) = delete;

    // For ui::Host. Runs a handler of the config.
    bool handle(ui::Node &node, std::uint32_t callback, const ui::Event &event);
    void fill_row(ui::Node &list, std::uint32_t callback, std::size_t index, ui::Node &row);
    // Makes what the tooltip of an element shows, if a function decides that. It
    // stays up to date for as long as the result exists.
    std::unique_ptr<Content> fill_tooltip(std::uint32_t callback, ui::Node &box);
    // The element whose handler is running.
    ui::Handle current() const noexcept { return current_; }
    // The same until the end of the loop turn, when what it changed has an effect.
    ui::Handle recent() const noexcept { return recent_; }
    bool in_handler() const noexcept { return current_ || rehearsing_; }
    // Acts as if one were running. Returns whether it did before.
    bool set_rehearsing(bool rehearsing) noexcept { return std::exchange(rehearsing_, rehearsing); }

    // An element with this id in any window, or null.
    ui::Node *find(std::string_view id) const;
    // What a config gets for it. It stays the same object while the config has it.
    api::Element *found(ui::Node &node);
    // Runs a handler with made up values, to check a config.
    void rehearse(std::uint32_t number, ui::Handle node);
    // The password with this number. It is gone once its on_submit has returned.
    // object: whose function asks, if it is one of an object. Then the entry must say
    // that the password is for this object, and otherwise that it is for none.
    std::expected<std::span<const char>, std::string> password(std::uint32_t number,
                                                               const AnyObject &object);
    // For the option password_for. Takes the object at an index, or nil. If the entry
    // had another one, what is typed there is wiped. Returns whether it is one.
    bool set_password_for(ui::Node &entry, lua_State *state, int index);

    // All windows of the config, also closed ones.
    std::vector<Window *> windows;
    Window *find_window(std::string_view id) const;
    // Stops everything that updates the content of a window, or starts it again.
    void pause(const Window &window, bool paused);

    // What the config said with ui.defaults, or null.
    const std::shared_ptr<ui::Defaults> &defaults() const noexcept { return defaults_; }
    // Makes them if there are none yet.
    ui::Defaults &change_defaults();
    const gpu::Settings &settings_for_gpu() const noexcept {
        return (defaults_ ? defaults_->parts : ui::first_parts).gpu;
    }
    // Call it after a change: what is on screen looks again.
    void defaults_changed();
    ChangingDefaults *changing_defaults = nullptr; // those that are functions
    // The same for an option of a window itself, such as its position. Takes the
    // value on top of the stack, and returns what is wrong with it.
    std::optional<Fault> set_window_default(WindowKind kind, const std::string &option);
    // What makes the message about mistakes in a config. Takes the function on top
    // of the stack.
    void set_message_content(const Origin &origin);
    // Puts it into a column and keeps it up to date for as long as the result
    // exists. push: adds the argument of the function and returns 1. Null if the
    // config leaves it to Minnow.
    std::unique_ptr<Content> fill_message(ui::Node &root, std::function<int(lua_State *)> push);
    // A table with them, or nothing.
    const Reference &window_defaults(WindowKind kind) const noexcept {
        return window_defaults_[static_cast<std::size_t>(kind)];
    }

    ui::Context &context() const noexcept { return context_; }
    Engine &engine() const noexcept { return engine_; }

    // Gives a handler the number that elements know it by.
    std::uint32_t add(Handler &handler);
    void remove(std::uint32_t number) noexcept;
    // The handlers in texts that are read again when something changes, by what reads
    // them. Few texts have any, so those that do not should not pay for it.
    std::map<const Effect *, std::unique_ptr<Scope>> part_handlers;
    // What is being made right now, or null.
    const Step *step = nullptr;
    // While checking a config: every id that an element ever had.
    std::vector<std::string> seen_ids;
    // Everything that needs the GPU, with its place in the config.
    std::vector<gpu::Reason> gpu_reasons;
    // Remembers it for the list, but only while checking.
    void note_gpu(gpu::Reason reason);
    // Notes the place if this value needs the GPU, for messages and for the list.
    void note_gpu(ui::Node &node, ui::Prop prop, const ui::Value &value, std::uint16_t file,
                  std::uint32_t line);

  private:
    friend Content;
    struct Slot {
        Handler *handler = nullptr;
        std::uint32_t number = 0;
    };
    Handler *handler(std::uint32_t number) const noexcept;

    Engine &engine_;
    ui::Context &context_;
    std::vector<Slot> handlers_;
    std::vector<std::uint32_t> free_;
    std::vector<Content *> contents_;
    std::shared_ptr<ui::Defaults> defaults_;
    std::array<Reference, 6> window_defaults_; // one for each WindowKind
    struct {
        Reference function;
        std::uint16_t file = 0;
        std::uint32_t line = 0;
    } message_content_;
    std::vector<std::unique_ptr<api::Element>> found_;
    std::uint32_t generation_ = 0;
    ui::Handle current_, recent_;
    Loop::Hook turn_ends_;
    // The password entry whose on_submit is running.
    struct Submitted {
        ui::Handle entry;
        std::uint32_t number = 0; // 0: none is running
        bool taken = false;
    };
    Submitted submitted_;
    // Whom each password is for. Few configs have any.
    struct Recipient {
        ui::Handle entry;
        const Type *type;
        Object::Handle object;
    };
    std::vector<std::unique_ptr<Recipient>> recipients_;
    std::uint32_t passwords_ = 0;
    bool rehearsing_ = false;
};

// What one window shows on one monitor. Destroying it ends everything that
// updates the elements. The elements themselves belong to their tree.
class Content {
  public:
    // window: whose content it is.
    // root: a column, usually Tree::root(). options: a table whose entries from
    // names, such as "background|", are for the root. content: a function that
    // returns the element, or the element itself. push adds the arguments of the
    // function and returns how many.
    // origin: the call that made the window, whose element is "ui.bar" or so.
    Content(Elements &elements, const Window &window, ui::Node &root, const Reference &options,
            std::string_view names, const Reference &content, const Origin &origin,
            std::function<int(lua_State *)> push = {});
    // The same for a tooltip. The function of the handler may also return a text.
    Content(Elements &elements, ui::Node &box, const Handler &tooltip);
    // The same for the message about mistakes, whose function belongs to elements.
    Content(Elements &elements, ui::Node &root, const Reference &function, const Origin &origin,
            std::function<int(lua_State *)> push);
    ~Content();
    Content(const Content &) = delete;
    Content &operator=(const Content &) = delete;

    // While nobody can see it, but should find it as it was.
    void pause() noexcept { scope_.pause(); }
    void resume() { scope_.resume(); }
    // For ui::Host. Does nothing once the config is gone.
    void fill_row(ui::Node &list, std::uint32_t callback, std::size_t index, ui::Node &row) const {
        if (elements_) {
            elements_->fill_row(list, callback, index, row);
        }
    }

  private:
    friend Elements;
    void use_defaults(ui::Node &root) const;
    Elements *elements_; // null once the config is gone
    const Window *window_;
    ui::Handle root_;
    ui::Surface surface_;
    std::unique_ptr<Block> block_;
    Scope scope_;
};

} // namespace minnow::script
