#pragma once

#include "script/problem.hpp"

#include <cstdint>
#include <lua.hpp>
#include <string>
#include <vector>

namespace minnow::script {

class Elements;

// What Minnow tells the user about the config.
struct Message {
    enum class Kind : std::uint8_t { mistakes, slow } kind = Kind::mistakes;
    // In English, for configs that have no words of their own.
    std::string title = {}, text = {};
    std::vector<Problem> mistakes = {};
};

// Pushes the argument of the function for the content, and returns 1.
int push_message(lua_State *state, const Message &message);
// While checking a config: runs that function with a message of each kind.
void rehearse_message(Elements &elements);

} // namespace minnow::script
