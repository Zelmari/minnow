-- A small bar without a clock, so nothing should wake it up.
local minnow = require("minnow")
local ui = require("minnow.ui")

local state = minnow.state { clicks = 0 }

ui.bar {
  id = "main",
  height = 32,
  content = function(monitor)
    return ui.row {
      background = "#1e1e2e",
      padding = { x = 12 },
      gap = 12,
      align = "center",
      color = "#cdd6f4",
      ui.text { monitor.name, weight = 700 },
      ui.spacer {},
      ui.button {
        function() return "Clicked " .. state.clicks .. " times" end,
        padding = { x = 10, y = 4 },
        radius = 6,
        hover = { background = "#313244" },
        on_click = function() state.clicks = state.clicks + 1 end,
      },
    }
  end,
}
