#include "stage.hpp"

namespace minnow::script {
namespace {

// Configs that make each kind of object once. Under AddressSanitizer this finds
// everything that breaks when memory runs out in the middle of something.
class MemoryTest : public Stage {
  protected:
    int refuse_each(const std::string &config, const std::string &command = {}) {
        return refuse_each_allocation([this] { restart_with_windows(); },
                                      [&] {
                                          show(config);
                                          update();
                                          if (!command.empty()) {
                                              static_cast<void>(engine->run_command(command, {}));
                                              update();
                                          }
                                      });
    }
};

TEST_F(MemoryTest, ValuesAndTimers) {
    EXPECT_GT(refuse_each(R"(
local state = minnow.state { list = { 1, { 2 } }, name = "a" }
local double = minnow.computed(function() return #state.list * 2 end)
minnow.watch(function() return state.list end, function(now) print(#now) end)
minnow.watch(function() print(state.name, double()) end)
local timer = minnow.after(60, function() end)
minnow.every(60, function() end)
minnow.command("change", function()
    state.list[3] = { "new" }
    state.name = "b"
    timer:stop()
    minnow.after(1, function() print(state.name) end)
end))",
                          "change"),
              50);
    // The last round did everything.
    EXPECT_TRUE(printed.ends_with("b\t6\n")) << printed;
}

TEST_F(MemoryTest, Windows) {
    EXPECT_GT(refuse_each(R"(
local state = minnow.state { on = true, list = { { id = 1 }, { id = 2 } } }
local menu = ui.popup { attach_to = "b", content = function() return ui.text { "menu" } end }
ui.panel { id = "p", open = function() return state.on end, content = function(monitor)
    return ui.column {
        style = { gap = 4 }, hover = { opacity = 0.5 }, transition = 0.2,
        ui.button { "b", id = "b", on_click = function() menu:toggle() end },
        ui.text { function() return monitor.name .. #state.list end },
        ui.row { visible = function() return state.on end, ui.icon { name = "x" } },
        ui.when { condition = function() return state.on end, function() return ui.spacer() end },
        ui.each { items = function() return state.list end, key = "id",
                  function(item) return ui.text { function() return item.id end } end },
        ui.list { items = function() return state.list end, row_height = 20, height = 50,
                  function(item) return ui.text { item.id } end },
    }
end }
minnow.command("change", function()
    table.insert(state.list, 1, { id = 3 })
    menu:open()
    ui.find("b"):focus()
end))",
                          "change"),
              100);
}

TEST_F(MemoryTest, Library) {
    EXPECT_GT(refuse_each(R"(
local lamp = require("minnow.lamp")
local time = require("minnow.time")
minnow.watch(function() print(lamp.percent, lamp.color, time.format("%H:%M")) end)
lamp.on_switch(function(on) print(on) end)
local wrapped = coroutine.wrap(function(...)
    local closing <close> = setmetatable({}, { __close = function() print("closed") end })
    coroutine.yield(select("#", ...))
    error("stop")
end)
print(wrapped(1, 2), pcall(wrapped))
print(xpcall(error, function(m) return m .. "!" end, "x"))
print(load("return { 1, 2 }")()[2], string.format("%5.1f", 2.25), ("a,b"):gsub(",", ";"))
local file <close> = io.open("/etc/passwd")
print(#file:read("a") > 0, os.date("%Y", 0)))"),
              50);
    EXPECT_TRUE(printed.ends_with("true\t1970\n")) << printed;
}

} // namespace
} // namespace minnow::script
