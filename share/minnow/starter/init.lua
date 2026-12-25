-- A small bar to start from. Minnow reloads this file when you save it.
-- "minnow check" finds mistakes, and "minnow doc" explains every name.
local ui = require("minnow.ui")
local time = require("minnow.time")

local colors = { back = "#1e1e2e", text = "#cdd6f4", accent = "#89b4fa" }

ui.bar {
  position = "top",
  height = 32,
  content = function(monitor)
    return ui.row {
      background = colors.back,
      padding = { x = 12 },
      gap = 12,
      ui.text { monitor.name, color = colors.accent },
      ui.spacer {},
      ui.text { function() return time.format("%H:%M") end, color = colors.text },
    }
  end,
}
