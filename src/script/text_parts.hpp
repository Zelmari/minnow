#pragma once

#include "script/engine.hpp"
#include "script/value.hpp"
#include "ui/value.hpp"

#include <deque>
#include <functional>
#include <lua.hpp>
#include <optional>
#include <string>
#include <vector>

// Texts whose parts have a style of their own: { "Hello ", { "world", weight = 700 } }.
//
// An entry can be a text, a table with entries and options for all of them, a function
// that returns one of these, or nil or false for nothing.
namespace minnow::script {

// Whether the table at an index has functions or state in it, so that the text must be
// read again when something changes. Handlers do not count.
bool parts_change(lua_State *state, int index);

// The table for link_style: what a part can have, but no text.
std::expected<ui::Value, ValueError> read_link_style(lua_State *state, int index, From from);

class PartsReader {
  public:
    struct Reports {
        // Takes the function for on_click on top of the stack. Returns its number.
        std::function<std::uint32_t()> add_handler;
        // The message names the part.
        std::function<void(ValueError)> complain;
    };
    PartsReader(Engine &engine, Reports reports)
        : engine_(engine), state_(engine.state()), reports_(std::move(reports)) {}

    // Reads the table on top of the stack and takes it off. All of it together has the
    // time limit of one call, and what is over the limits is left out. Mistakes in one part
    // leave the others as they are. Empty if nothing can be shown, which was reported.
    std::optional<ui::Value> read(const Origin &origin, From from);

  private:
    // Where something is, for messages: the third entry of the second one is "2.3".
    struct Path {
        const Path *outer = nullptr;
        lua_Integer position = 0;
        int depth = 0;
    };
    void add(int index, const ui::StyledPart &style, const Path &path, From from);
    void add_table(int index, ui::StyledPart style, const Path &path, From from);
    void add_text(int index, ui::StyledPart style);
    void set_option(ui::StyledPart &style, const std::string &name, int index, const Path &path,
                    From from, int table);
    // Calls the function at an index and leaves its result on the stack.
    bool call(int index, const std::string &role);
    void complain(const Path &path, int table, ValueError error);
    void stop(const std::string &message);

    Engine &engine_;
    lua_State *state_;
    Reports reports_;
    Origin origin_;
    std::string text_;
    std::vector<ui::StyledPart> parts_;
    std::deque<std::string> words_; // what parts_ refers to
    std::size_t entries_ = 0, words_size_ = 0;
    bool stopped_ = false;
};

} // namespace minnow::script
