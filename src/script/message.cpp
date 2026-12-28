#include "script/message.hpp"

#include "script/binding.hpp"
#include "script/element.hpp"

#include <memory>

namespace minnow::script {
namespace {

void set_text(lua_State *state, const char *name, const std::string &text) {
    if (!text.empty()) {
        push(state, text);
        lua_setfield(state, -2, name);
    }
}

void set_number(lua_State *state, const char *name, int number) {
    if (number != 0) {
        lua_pushinteger(state, number);
        lua_setfield(state, -2, name);
    }
}

} // namespace

int push_message(lua_State *state, const Message &message) {
    lua_checkstack(state, 6);
    lua_createtable(state, 0, 4);
    lua_pushstring(state, message.kind == Message::Kind::slow ? "slow" : "mistakes");
    lua_setfield(state, -2, "kind");
    push(state, message.title);
    lua_setfield(state, -2, "title");
    push(state, message.text);
    lua_setfield(state, -2, "text");
    lua_createtable(state, static_cast<int>(message.mistakes.size()), 0);
    lua_Integer number = 0;
    for (const auto &mistake : message.mistakes) {
        lua_createtable(state, 0, 6);
        push(state, mistake.message);
        lua_setfield(state, -2, "message");
        push(state, mistake.text());
        lua_setfield(state, -2, "text");
        set_text(state, "file", mistake.file);
        set_text(state, "suggestion", mistake.suggestion);
        set_number(state, "line", mistake.line);
        set_number(state, "column", mistake.column);
        lua_rawseti(state, -2, ++number);
    }
    lua_setfield(state, -2, "mistakes");
    return 1;
}

void rehearse_message(Elements &elements) {
    const Message mistakes{.title = "The config has a mistake",
                           .text = "init.lua:1:1: error: a sample",
                           .mistakes = {{.file = "init.lua",
                                         .line = 1,
                                         .column = 1,
                                         .message = "a sample",
                                         .suggestion = "sample"},
                                        {.message = "another sample"}}};
    const Message slow{
        .kind = Message::Kind::slow, .title = "Checking the config", .text = "a sample"};
    for (const auto &message : {mistakes, slow}) {
        const auto root = elements.context().create(ui::Type::column);
        const auto content = elements.fill_message(
            *root, [&message](lua_State *state) { return push_message(state, message); });
        Reactor::run_effects();
    }
}

} // namespace minnow::script
