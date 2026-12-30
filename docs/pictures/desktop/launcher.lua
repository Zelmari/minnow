local minnow = require("minnow")
local ui = require("minnow.ui")
local apps = require("minnow.apps")

local state = minnow.state { typed = "", selected = 1 }
local found = minnow.computed(function() return apps.search(state.typed, 8) end)
local launcher

local function start(app)
  if app then
    apps.launch { id = app.id }
    launcher:close()
  end
end

local function move(steps)
  state.selected = math.max(1, math.min(#found(), state.selected + steps))
end

launcher = ui.panel {
  id = "launcher", position = "center", width = 480, keyboard = "always",
  close_on_click_outside = true,
  background = "#1e1e2e", color = "#cdd6f4", radius = 12, padding = 12, gap = 8,
  transition = 0.15, enter = { opacity = 0, translate_y = -12 },
  on_open = function() state.typed = "" state.selected = 1 end,
  on_key = function(event)
    if event.key == "down" then move(1) return true end
    if event.key == "up" then move(-1) return true end
  end,
  content = function()
    return ui.column {
      gap = 8,
      ui.entry {
        autofocus = true, placeholder = "Start an app", size = 16,
        padding = 10, radius = 8, background = "#313244",
        on_change = function(text) state.typed = text state.selected = 1 end,
        on_submit = function() start(found()[state.selected]) end,
      },
      ui.each {
        items = found,
        key = "id",
        function(app)
          return ui.button {
            justify = "start", gap = 12, padding = 8, radius = 8,
            background = function()
              local selected = found()[state.selected]
              return selected and selected.id == app.id and "#45475a" or "#00000000"
            end,
            hover = { background = "#313244" },
            ui.icon { name = { app.icon, "application-x-executable" }, size = 28 },
            ui.column { ui.text { app.name }, ui.text { app.description, size = 11, opacity = 0.7 } },
            on_click = function() start(app) end,
          }
        end,
      },
    }
  end,
}

minnow.command("launcher", function() launcher:toggle() end)
