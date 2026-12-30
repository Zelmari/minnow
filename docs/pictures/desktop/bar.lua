local minnow = require("minnow")
local ui = require("minnow.ui")
local time = require("minnow.time")
local workspaces = require("minnow.workspaces")
local windows = require("minnow.windows")
local theme = require("theme")
local power_menu = require("power")

local button = {
  padding = { x = 10, y = 5 }, radius = 8, gap = 8, transition = 0.15,
  hover = { background = theme.raised },
}

-- A calendar under the clock, like the example config "A clock with a calendar".
local shown = minnow.state { offset = 0 } -- months from now

local function first_of_month()
  return os.time { year = time.year, month = time.month + shown.offset, day = 1, hour = 12 }
end

local function days()
  local first = os.date("*t", first_of_month())
  local before = (first.wday + 5) % 7
  local result = {}
  for i = 1, 42 do
    local day = os.date("*t", os.time { year = first.year, month = first.month, day = i - before, hour = 12 })
    result[i] = {
      id = i, number = day.day, other_month = day.month ~= first.month,
      today = day.day == time.day and day.month == time.month and day.year == time.year,
    }
  end
  return result
end

local function cell(options)
  return ui.text { width = 30, padding = { y = 5 }, text_align = "center", radius = 6, style = options }
end

local function week(number)
  return ui.row {
    ui.each {
      items = function() return table.move(days(), number * 7 - 6, number * 7, 1, {}) end,
      key = "id",
      function(day)
        return cell {
          text = day.number,
          opacity = day.other_month and 0.4 or 1,
          background = day.today and theme.accent or "#00000000",
          color = day.today and theme.back or theme.text,
        }
      end,
    },
  }
end

local calendar = ui.popup {
  id = "calendar", background = theme.back, color = theme.text, radius = 14, padding = 14,
  border_width = 1, border_color = theme.high,
  transition = 0.15, enter = { opacity = 0, translate_y = -8 },
  on_open = function() shown.offset = 0 end,
  content = function()
    local weekdays = { opacity = 0.6 }
    for _, name in ipairs { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" } do
      table.insert(weekdays, cell { text = name })
    end
    return ui.column {
      gap = 8,
      ui.row {
        ui.button { "‹", style = button, on_click = function() shown.offset = shown.offset - 1 end },
        ui.text { function() return os.date("%B %Y", first_of_month()) end, grow = 1, text_align = "center", weight = 700 },
        ui.button { "›", style = button, on_click = function() shown.offset = shown.offset + 1 end },
      },
      ui.row(weekdays),
      ui.column { week(1), week(2), week(3), week(4), week(5), week(6) },
    }
  end,
}

ui.bar {
  height = 44, margin = { 8, 8, 0, 8 }, padding = { x = 6 }, radius = 12,
  background = theme.back, color = theme.text, border_width = 1, border_color = theme.high,
  content = function(monitor)
    return ui.row {
      align = "center",
      ui.row {
        grow = 1, basis = 0, align = "center", gap = 4,
        ui.each {
          -- Only the workspace on screen, and those with windows.
          items = function()
            local shown = {}
            for _, workspace in ipairs(workspaces.on(monitor.name)) do
              if workspace.active or #windows.on(workspace) > 0 then table.insert(shown, workspace) end
            end
            return shown
          end,
          key = "id",
          function(workspace)
            return ui.button {
              function() return workspace.name end,
              style = button, padding = { x = 13, y = 5 },
              background = function() return workspace.active and theme.accent or theme.raised end,
              color = function() return workspace.active and theme.back or theme.text end,
              on_click = function() workspace:activate() end,
            }
          end,
        },
        ui.box { width = 1, height = 20, margin = { x = 6 }, background = theme.high },
        ui.each {
          items = function() return windows.all end,
          key = "id",
          function(entry)
            return ui.button {
              style = button, max_width = 240,
              background = function() return entry.active and theme.raised or "#00000000" end,
              ui.icon { name = function() return { entry.app_id, "application-x-executable" } end },
              ui.text { function() return entry.title end, max_lines = 1 },
              on_click = function() entry:focus() end,
            }
          end,
        },
      },
      ui.button {
        function() return time.format("%a %d %b  %H:%M") end,
        style = button, weight = 600,
        on_click = function() calendar:toggle() end,
      },
      ui.row {
        grow = 1, basis = 0, justify = "end",
        ui.button { style = button, ui.icon { name = "system-shutdown-symbolic" }, on_click = power_menu },
      },
    }
  end,
}
