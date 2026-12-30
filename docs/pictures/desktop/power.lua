local minnow = require("minnow")
local ui = require("minnow.ui")
local power = require("minnow.power")
local lock_screen = require("minnow.lock")

local state = minnow.state { asks = nil, problem = "" }
local menu

local function tell(text)
  state.asks, state.problem = nil, text
  menu:open()
end

local function lock()
  lock_screen.lock(function(problem)
    if problem then tell("The screen could not be locked") end
  end)
end

local function done(problem)
  if problem == "denied" then
    tell("You may not do that")
  elseif problem then
    tell("That did not work")
  end
end

-- With `question`, it asks first.
local actions = {
  { name = "Lock", icon = "system-lock-screen-symbolic", run = lock },
  { name = "Suspend", icon = "weather-clear-night-symbolic", run = function() power.suspend(done) end,
    possible = function() return power.can_suspend end },
  { name = "Restart", icon = "system-reboot-symbolic", run = function() power.restart(done) end,
    possible = function() return power.can_restart end, question = "Restart the computer?" },
  { name = "Turn off", icon = "system-shutdown-symbolic", run = function() power.shut_down(done) end,
    possible = function() return power.can_shut_down end, question = "Turn the computer off?" },
  { name = "Log out", icon = "system-log-out-symbolic", run = function() power.log_out(done) end,
    question = "Log out and close all programs?" },
}

local function run(action)
  menu:close()
  action.run()
end

local button = {
  radius = 12, background = "#313244", hover = { background = "#45475a" }, disabled = { opacity = 0.3 },
}

local function choices()
  local row = { gap = 20 }
  for i, action in ipairs(actions) do
    row[i] = ui.button {
      style = button, width = 130, height = 130, justify = "center",
      id = "power-" .. action.name, autofocus = i == 1, enabled = action.possible,
      on_click = function()
        if action.question then state.asks = action else run(action) end
      end,
      ui.column {
        align = "center", gap = 12,
        ui.icon { name = action.icon, size = 44 }, ui.text { action.name },
      },
    }
  end
  return ui.row(row)
end

local function question(action)
  local answer = { button, { padding = { x = 24, y = 12 } } }
  return ui.column {
    align = "center", gap = 20,
    ui.text { action.question, size = 20 },
    ui.row {
      gap = 12,
      -- The focus is on this one, so Enter alone does nothing bad.
      ui.button { "Cancel", style = answer, autofocus = true, on_click = function() state.asks = nil end },
      ui.button { action.name, style = answer, color = "#f38ba8", on_click = function() run(action) end },
    },
  }
end

menu = ui.panel {
  id = "power", width = "fill", height = "fill", layer = "overlay", keyboard = "always",
  background = "#11111be0", color = "#cdd6f4", enter = { opacity = 0 }, transition = 0.15,
  content = function()
    return ui.box {
      align = "center", justify = "center",
      -- Behind everything else: a click next to the buttons closes the menu.
      ui.box {
        position = "absolute", top = 0, right = 0, bottom = 0, left = 0, cursor = "default",
        focusable = false, on_click = function() menu:close() end,
      },
      ui.column {
        align = "center", gap = 24,
        ui.when {
          condition = function() return state.asks ~= nil end,
          function() return question(state.asks) end,
          otherwise = choices,
        },
        ui.text { function() return state.problem end, color = "#f38ba8" },
      },
    }
  end,
}

local function toggle()
  state.asks, state.problem = nil, ""
  menu:toggle()
end

minnow.command("power", toggle)

-- The bar's button opens it too.
return toggle
