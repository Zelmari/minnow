-- A lock screen without a clock, so nothing should wake it up.
local ui = require("minnow.ui")
local lock_screen = require("minnow.lock_screen")

ui.lock_screen {
  background = "#101218",
  color = "#eceff4",
  align = "center",
  justify = "center",
  gap = 16,
  content = function(monitor)
    return ui.column {
      gap = 12,
      align = "center",
      ui.text { monitor.name, size = 32 },
      ui.entry { width = 320, padding = 12, radius = 12, background = "#ffffff12", placeholder = "Password" },
      ui.text { function() return lock_screen.layout or "" end },
      ui.text { color = "#ff8078", function() return lock_screen.problem or "" end },
    }
  end,
}
