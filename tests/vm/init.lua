-- The config that check.py uses: a bit of everything that a shell needs. The
-- plain background colors of the popups tell the test where they are.
local minnow = require("minnow")
local ui = require("minnow.ui")
local time = require("minnow.time")
local windows = require("minnow.windows")
local workspaces = require("minnow.workspaces")
local tray = require("minnow.tray")
local clipboard = require("minnow.clipboard")
local audio = require("minnow.audio")
local apps = require("minnow.apps")
local process = require("minnow.process")

local colors = { back = "#1e1e2e99", text = "#e0e4f4", faint = "#ffffff18", accent = "#89b4fa" }
local state = minnow.state { item = nil, typed = "", entered = "", app = "" }

-- Keeps the history while the panel is closed.
minnow.watch(function() return clipboard.entries end)

local function button(options)
  options.padding = options.padding or { x = 8, y = 4 }
  options.radius = 6
  options.gap = 6
  options.hover = { background = "#ffffff30" }
  options.transition = 0.15
  return ui.button(options)
end

local menu
menu = ui.popup {
  id = "menu", background = "#28283a", radius = 8, padding = 6, border_width = 1,
  border_color = colors.faint, color = colors.text,
  content = function()
    return ui.column {
      ui.each {
        items = function() return state.item and state.item.menu or {} end,
        key = "id",
        function(entry)
          if entry.separator then
            return ui.box { height = 1, margin = { y = 4 }, background = colors.faint }
          end
          return button { id = "entry", function() return entry.label end,
            on_click = function()
              entry:click()
              menu:close()
            end }
        end,
      },
    }
  end,
}
tray.on_menu(function(item)
  state.item = item
  menu:open()
end)

local search = ui.popup {
  id = "search", background = "#29293b", radius = 8, padding = 10, color = colors.text,
  enter = { opacity = 0 }, leave = { opacity = 0 }, transition = 0.2,
  content = function()
    return ui.entry {
      id = "entry", width = 260, autofocus = true, placeholder = "Search",
      on_change = function(text) state.typed = text end,
      on_submit = function(text) state.entered = text end,
    }
  end,
}

local history = ui.panel {
  id = "history", position = "top_right", margin = 12, width = 300, keyboard = "on_click",
  background = "#2a2a3c", radius = 12, padding = 12, color = colors.text,
  shadow = { y = 4, blur = 16, color = "#00000080" },
  enter = { opacity = 0, translate_x = 60 }, leave = { opacity = 0, translate_x = 60 },
  transition = 0.5,
  content = function()
    return ui.column {
      gap = 4,
      ui.text { "Copied", weight = 700 },
      ui.each {
        items = function() return clipboard.entries end,
        key = "id",
        function(entry)
          return button { id = "copied", entry.preview, justify = "start", background = colors.faint,
            on_click = function() entry:copy() end }
        end,
      },
    }
  end,
}

local launcher
launcher = ui.panel {
  id = "launcher", width = 360, keyboard = "always", close_on_click_outside = true,
  background = "#2b2b3d", radius = 12, padding = 12, color = colors.text,
  shadow = { y = 4, blur = 16, color = "#00000080" },
  on_open = function() state.app = "" end,
  content = function()
    local function found() return apps.search(state.app, 5) end
    local function start(app)
      apps.launch { id = app.id }
      launcher:close()
    end
    return ui.column {
      gap = 4,
      ui.entry { autofocus = true, placeholder = "Start an app",
        on_change = function(text) state.app = text end,
        on_submit = function() if found()[1] then start(found()[1]) end end },
      ui.each {
        items = found, key = "id",
        function(app)
          return button { id = "app", justify = "start", ui.icon { name = app.icon }, ui.text { app.name },
            on_click = function() start(app) end }
        end,
      },
    }
  end,
}

local function volume()
  local output = audio.output
  return output.muted and "Muted" or output.percent and math.floor(output.percent + 0.5) .. "%" or "No sound"
end

ui.bar {
  id = "bar", height = 36, background = colors.back, blur = true, color = colors.text,
  padding = { x = 8 },
  content = function(monitor)
    return ui.row {
      align = "center", gap = 4,
      ui.each {
        items = function() return workspaces.on(monitor.name) end,
        key = "id",
        function(workspace)
          return button {
            id = "workspace",
            function() return workspace.name end,
            background = function() return workspace.active and colors.accent or colors.faint end,
            color = function() return workspace.active and "#1e1e2e" or colors.text end,
            on_click = function() workspace:activate() end,
          }
        end,
      },
      ui.box { width = 1, height = 20, margin = { x = 6 }, background = colors.faint },
      ui.each {
        items = function() return windows.all end,
        key = "id",
        function(window)
          return button {
            id = "window", max_width = 220,
            background = function() return window.active and "#ffffff30" or "#00000000" end,
            tooltip = function() return window.title end,
            ui.icon { name = function() return window.app_id end },
            ui.text { function() return window.title end, max_lines = 1 },
            on_click = function() window:focus() end,
          }
        end,
      },
      ui.spacer {},
      button { id = "volume", volume,
        on_click = function() audio.output.muted = not audio.output.muted end,
        on_scroll = function(event) audio.output:change(-5 * event.steps_y) end },
      button { id = "launcher-button", ui.icon { name = "view-app-grid-symbolic" },
        on_click = function() launcher:toggle() end },
      button { id = "search-button", ui.icon { name = "edit-find-symbolic" },
        on_click = function() search:toggle() end },
      button { id = "history-button", ui.icon { name = "edit-paste-symbolic" },
        on_click = function() history:toggle() end },
      ui.each {
        items = function() return tray.items end,
        key = "id",
        function(item)
          return button {
            id = "tray", ui.icon { name = function() return item.icon end },
            tooltip = function() return item.tooltip or item.name end,
            on_click = function() item:click() end,
            on_right_click = function() item:click("right") end,
            on_middle_click = function() item:click("middle") end,
          }
        end,
      },
      ui.text { id = "clock", function() return time.format("%H:%M") end, padding = { x = 6 },
        tooltip = function() return time.format("%A, %d %B %Y") end },
    }
  end,
}

minnow.command("typed", function() return state.typed .. "|" .. state.entered end)
-- Opens the panel without a click, for the test with a fullscreen window.
minnow.command("history", function() history:toggle() end)

-- Two that belong to Minnow, and two that do not.
minnow.command("programs", function()
  process.run { shell = "sleep 7001 & exec sleep 7002" }
  process.launch { shell = "sleep 7003 & exec foot -T kept sleep 7004" }
end)
minnow.command("leave", function()
  process.launch { command = { "sleep", "7003" } }
  minnow.quit()
end)
-- The drive does not answer, see dead_drive.cpp.
minnow.command("save", function(text)
  require("minnow.files").write { path = os.getenv("HOME") .. "/minnow-test/drive/note", text = text }
  process.launch { command = { "sleep", "7005" } }
end)

-- The window switcher from docs/example-configs.md, with still pictures of windows.
do
  local switch = minnow.state { used = {}, selected = 1 }
  local switcher
  minnow.watch(function() return windows.active and windows.active.id end, function(id)
    if not id then return end
    local used = { id }
    for _, other in ipairs(switch.used) do
      if other ~= id then used[#used + 1] = other end
    end
    switch.used = used
  end)
  local ordered = minnow.computed(function()
    local rank = {}
    for place, id in ipairs(switch.used) do rank[id] = place end
    local list = {}
    for _, window in ipairs(windows.all) do list[#list + 1] = window end
    table.sort(list, function(a, b) return (rank[a.id] or math.huge) < (rank[b.id] or math.huge) end)
    return list
  end)
  local function chosen() return ordered()[switch.selected] end
  local function move(steps)
    local count = #ordered()
    if count > 0 then switch.selected = (switch.selected - 1 + steps) % count + 1 end
  end
  switcher = ui.panel {
    id = "switcher", position = "center", keyboard = "always", close_on_click_outside = true,
    background = "#1e1e2ef0", color = colors.text, radius = 16, padding = 16,
    on_open = function() switch.selected = #ordered() > 1 and 2 or 1 end,
    on_key = function(event)
      if event.key == "tab" then move(event.shift and -1 or 1) return true end
      if event.key == "escape" then switcher:close() return true end
      if event.key == "enter" then
        local window = chosen()
        if window then window:focus() end
        switcher:close()
        return true
      end
    end,
    content = function()
      return ui.row {
        gap = 12, wrap = true, max_width = 1000,
        ui.each { items = ordered, key = "id", function(window)
          return ui.column {
            gap = 8, width = 240, padding = 8, radius = 10,
            background = function()
              local selected = chosen()
              return selected and selected.id == window.id and "#45475a" or "#00000000"
            end,
            ui.image {
              id = "switcher-picture", width = 224, height = 126, radius = 6,
              source = function() return window.picture or "" end,
              refresh_every = 5,
              fallback = { source = "icon:utilities-terminal", padding = 30 },
            },
            ui.text { function() return window.title end, shorten = "end" },
          }
        end },
      }
    end,
  }
  minnow.command("switcher", function() switcher:toggle() end)
end
