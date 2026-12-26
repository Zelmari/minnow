-- The picture in the README, with the sample values of "minnow shot":
--   minnow shot --config docs/pictures/shell.lua --monitor 1200x330 docs/pictures/shell.png
local ui = require("minnow.ui")
local time = require("minnow.time")
local workspaces = require("minnow.workspaces")
local windows = require("minnow.windows")
local media = require("minnow.media")
local network = require("minnow.network")
local tray = require("minnow.tray")

local colors = {
  back = "#1a1b26", raised = "#24283b", line = "#ffffff14", text = "#c0caf5",
  faint = "#7f88b0", accent = "#7aa2f7", green = "#9ece6a",
}
-- Apps whose icon has another name.
local icons = {
  ["org.mozilla.firefox"] = "firefox",
  ["org.mozilla.Thunderbird"] = "mail-unread-symbolic",
}
local window = {
  background = colors.back, color = colors.text, border_width = 1, border_color = colors.line,
  shadow = { y = 6, blur = 20, color = "#00000070" },
}

local function button(options)
  options.style = { padding = { x = 10, y = 5 }, radius = 8, gap = 8, transition = 0.15,
    hover = { background = "#ffffff18" } }
  return ui.button(options)
end

local function icon(name, options)
  options = options or {}
  options.name = name
  return ui.icon(options)
end

ui.bar {
  height = 44, margin = { 10, 10, 0, 10 }, padding = { x = 6 }, radius = 14, style = window,
  content = function(monitor)
    return ui.row {
      align = "center", gap = 4,
      ui.each {
        items = function() return workspaces.on(monitor.name) end,
        key = "id",
        function(workspace)
          return button {
            function() return workspace.name end,
            background = function() return workspace.active and colors.accent or colors.raised end,
            color = function() return workspace.active and colors.back or colors.text end,
            on_click = function() workspace:activate() end,
          }
        end,
      },
      ui.box { width = 1, height = 20, margin = { x = 6 }, background = colors.line },
      ui.each {
        items = function() return windows.all end,
        key = "id",
        function(entry)
          return button {
            background = function() return entry.active and colors.raised or "#00000000" end,
            icon(function() return icons[entry.app_id] or entry.app_id end),
            ui.text { function() return entry.title end, max_lines = 1 },
            on_click = function() entry:focus() end,
          }
        end,
      },
      ui.spacer {},
      ui.each {
        items = function() return tray.items end,
        key = "id",
        function(item)
          return button { icon(function() return item.icon end), on_click = function() item:click() end }
        end,
      },
      ui.text { function() return time.format("%a %d %b  %H:%M") end, weight = 600, padding = { x = 10 } },
    }
  end,
}

local function heading(text)
  return ui.text { text, size = 11, weight = 700, color = colors.faint, letter_spacing = 0.6 }
end

ui.panel {
  id = "now", open = true, position = "top_right", margin = { 12, 10 }, width = 340,
  padding = 16, radius = 16, style = window,
  content = function()
    -- Something that the player tells about the music, or this if there is no player.
    local function playing(name, otherwise)
      return function() return media.active and media.active[name] or otherwise end
    end
    return ui.column {
      gap = 14,
      heading("PLAYING"),
      ui.row {
        gap = 12, align = "center",
        ui.row {
          width = 52, height = 52, radius = 12, align = "center", justify = "center",
          background = { angle = 135, colors.accent, "#bb9af7" }, color = colors.back,
          icon("media-playback-start-symbolic", { size = 24 }),
        },
        ui.column {
          gap = 3, grow = 1,
          ui.text { playing("title", "Nothing"), weight = 600, size = 14 },
          ui.text { playing("artist", ""), color = colors.faint },
          ui.progress {
            margin = { top = 6 }, height = 4,
            value = playing("position", 0), max = playing("length", 1),
          },
        },
      },
      heading("WI-FI"),
      ui.column {
        gap = 2,
        ui.each {
          items = function() return network.wifi_networks end,
          key = "id",
          function(wifi)
            return button {
              background = function() return wifi.active and colors.raised or "#00000000" end,
              icon("network-wireless-symbolic"),
              ui.text { function() return wifi.name end, grow = 1 },
              ui.text {
                function() return wifi.active and "Connected" or math.floor(wifi.signal) .. "%" end,
                color = function() return wifi.active and colors.green or colors.faint end,
              },
              on_click = function() wifi:connect() end,
            }
          end,
        },
      },
    }
  end,
}
