-- A small bar to start from. Minnow reloads this file when you save it.
-- "minnow check" finds mistakes, and "minnow doc" explains every name.
local ui = require("minnow.ui")
local time = require("minnow.time")
local workspaces = require("minnow.workspaces")

local colors = { back = "#1e1e2e", text = "#cdd6f4", accent = "#89b4fa" }

ui.bar {
  position = "top",
  height = 32,
  content = function(monitor)
    return ui.row {
      background = colors.back,
      padding = { x = 12 },
      gap = 12,
      ui.each {
        items = function() return workspaces.on(monitor.name) end,
        key = "id",
        function(workspace)
          return ui.button {
            function() return workspace.name end,
            color = function() return workspace.active and colors.accent or colors.text end,
            on_click = function() workspace:activate() end,
          }
        end,
      },
      ui.spacer {},
      ui.text { function() return time.format("%H:%M") end, color = colors.text },
    }
  end,
}
