#pragma once

#include <array>
#include <ostream>
#include <string>
#include <string_view>

// Configs that once made Minnow crash, hang or take all memory.
namespace minnow::test {

struct Runaway {
    std::string_view text;
    std::string_view message; // part of the only problem, or empty if it is fine
};
inline void PrintTo(const Runaway &runaway, std::ostream *stream) {
    *stream << runaway.text;
}

constexpr std::string_view runaway_start =
    R"(local minnow, ui = require("minnow"), require("minnow.ui") )";

constexpr std::array runaways = std::to_array<Runaway>({
    {R"(
local function again() return ui.when { condition = function() return true end, again } end
ui.bar { content = again })",
     "ui.when is inside of itself 101 times"},
    {R"(
local function again() return ui.each { items = { 1 }, again } end
ui.bar { content = function() return ui.row { again() } end })",
     "ui.each is inside of itself 100 times"},
    {R"(
local function node() return ui.column { ui.each { items = { 1, 2 }, node } } end
ui.bar { content = node })",
     "ui.column is inside of itself 51 times"},
    {R"(
local function again()
  return ui.column { ui.when { condition = function() return true end, again } }
end
ui.bar { content = again })",
     "ui.column is inside of itself 51 times"},
    {R"(
local r = ui.text { "x" }
for _ = 1, 26 do r = ui.row { r, r } end
ui.bar { content = function() return r end })",
     "ui.row is inside of itself 22 times"},
    {R"(
local co = coroutine.create(function()
  local held <close> = setmetatable({}, { __close = function() while true do end end })
  coroutine.yield()
end)
coroutine.resume(co)
coroutine.close(co))",
     "a loop that never ends"},
    {R"(
coroutine.wrap(function()
  local held <close> = setmetatable({}, { __close = function() while true do end end })
  error("x")
end)())",
     "a loop that never ends"},
    {R"(
xpcall(function() while true do end end, function() while true do end end))",
     "a loop that never ends"},
    {"table.move({}, 1, math.maxinteger - 1, 2)", "a loop that never ends"},
    {"table.concat({}, '', 1, math.maxinteger)", "invalid value (nil) at index 1"},
    {R"(
local list
for i = 1, 40000 do list = { next = list, value = i } end
minnow.state { list = list })",
     ""},
    {R"(
local rows = {}
for i = 1, 1000000 do rows[i] = i end
ui.bar { content = function()
  return ui.scroll { ui.list { items = rows, row_height = 1, function(i) return ui.text { i } end } }
end })",
     ""},
    {R"(
local function again() minnow.after(0, again) end
again())",
     ""},
});

inline std::string runaway_config(const Runaway &runaway) {
    return std::string(runaway_start) + std::string(runaway.text);
}

} // namespace minnow::test
