#pragma once

#include "api/ui.hpp"
#include "base/reactive.hpp"
#include "script/engine.hpp"
#include "ui/tree.hpp"

#include <cstdint>
#include <functional>
#include <lua.hpp>
#include <memory>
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

class Block;
class Content;
class Handler;
class ListRows;
class Step;
class Window;
enum class WindowKind : std::uint8_t;

// "ui.bar" and so on.
std::string_view window_name(WindowKind kind) noexcept;

class Elements {
  public:
    Elements(Engine &engine, ui::Context &context) noexcept : engine_(engine), context_(context) {}
    ~Elements();
    Elements(const Elements &) = delete;
    Elements &operator=(const Elements &) = delete;

    // For ui::Host. Runs a handler of the config.
    bool handle(ui::Node &node, std::uint32_t callback, const ui::Event &event);
    void fill_row(ui::Node &list, std::uint32_t callback, std::size_t index, ui::Node &row);
    // The element whose handler is running.
    ui::Handle current() const noexcept { return current_; }
    bool in_handler() const noexcept { return current_ || rehearsing_; }
    // Acts as if one were running. Returns whether it did before.
    bool set_rehearsing(bool rehearsing) noexcept { return std::exchange(rehearsing_, rehearsing); }

    // An element with this id in any window, or null.
    ui::Node *find(std::string_view id) const;
    // What a config gets for it. It stays the same object while the config has it.
    api::Element *found(ui::Node &node);
    // Runs a handler with made up values, to check a config.
    void rehearse(std::uint32_t number);

    // All windows of the config, also closed ones.
    std::vector<Window *> windows;
    Window *find_window(std::string_view id) const;
    // Stops everything that updates the content of a window, or starts it again.
    void pause(const Window &window, bool paused);

    ui::Context &context() const noexcept { return context_; }
    Engine &engine() const noexcept { return engine_; }

    // Gives a handler the number that elements know it by.
    std::uint32_t add(Handler &handler);
    void remove(std::uint32_t number) noexcept;
    // What is being made right now, or null.
    const Step *step = nullptr;
    // While checking a config: every id that an element ever had.
    std::vector<std::string> seen_ids;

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
    std::vector<std::unique_ptr<api::Element>> found_;
    std::uint32_t generation_ = 0;
    ui::Handle current_;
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
    ~Content();
    Content(const Content &) = delete;
    Content &operator=(const Content &) = delete;

  private:
    friend Elements;
    Elements *elements_; // null once the config is gone
    const Window *window_;
    ui::Handle root_;
    std::unique_ptr<Block> block_;
    Scope scope_;
};

} // namespace minnow::script
