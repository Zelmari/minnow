# Example configs

Each example is a whole config. Copy it into `~/.config/minnow/init.lua`, or into [a file of its own](files.md) that you load with `require`.

- [A clock with a calendar](#a-clock-with-a-calendar)
- [A bar with workspaces, volume and battery](#a-bar-with-workspaces-volume-and-battery)
- [A bar that hides itself](#a-bar-that-hides-itself)
- [A taskbar](#a-taskbar)
- [A dock](#a-dock)
- [An app launcher](#an-app-launcher)
- [Clipboard history with search](#clipboard-history-with-search)
- [Choosing the sound output](#choosing-the-sound-output)
- [Pairing Bluetooth devices](#pairing-bluetooth-devices)
- [Popups for volume and brightness](#popups-for-volume-and-brightness)
- [Notification popups](#notification-popups)
- [A notification list with a bell](#a-notification-list-with-a-bell)
- [A power menu](#a-power-menu)
- [A power menu over the whole screen](#a-power-menu-over-the-whole-screen)
- [A window that asks for passwords](#a-window-that-asks-for-passwords)
- [Lock the screen when nobody is there](#lock-the-screen-when-nobody-is-there)
- [Music in the bar](#music-in-the-bar)
- [How busy the computer is](#how-busy-the-computer-is)
- [A timer](#a-timer)
- [A clock on the desktop](#a-clock-on-the-desktop)
- [A to-do list on the desktop](#a-to-do-list-on-the-desktop)
- [The output of a program](#the-output-of-a-program)
- [A shader behind the clock](#a-shader-behind-the-clock)
- [Frosted glass](#frosted-glass)
- [Previews of all windows](#previews-of-all-windows)
- [A window switcher](#a-window-switcher)
- [Colors from the wallpaper](#colors-from-the-wallpaper)
- [Moving from Waybar](#moving-from-waybar)
- [Keys, and starting with the session](#keys-and-starting-with-the-session)

## A clock with a calendar

A click on the clock opens a calendar, whose arrows go to other months.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local time = require("minnow.time")

local shown = minnow.state { offset = 0 } -- months from now

local function first_of_month()
  return os.time { year = time.year, month = time.month + shown.offset, day = 1, hour = 12 }
end

-- Six weeks of days, starting on a Monday.
local function days()
  local first = os.date("*t", first_of_month())
  local before = (first.wday + 5) % 7 -- days of the month before in the first week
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
  return ui.text { width = 28, padding = { y = 4 }, text_align = "center", radius = 6, style = options }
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
          background = day.today and "#89b4fa" or "#00000000",
          color = day.today and "#11111b" or "#cdd6f4",
        }
      end,
    },
  }
end

local arrow = { padding = { x = 8, y = 4 }, radius = 6, hover = { background = "#ffffff20" } }

local calendar = ui.popup {
  id = "calendar", background = "#1e1e2e", color = "#cdd6f4", radius = 12, padding = 12,
  on_open = function() shown.offset = 0 end,
  content = function()
    local weekdays = { opacity = 0.6 }
    for _, name in ipairs { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" } do
      table.insert(weekdays, cell { text = name })
    end
    return ui.column {
      gap = 8,
      ui.row {
        ui.button { "‹", style = arrow, on_click = function() shown.offset = shown.offset - 1 end },
        ui.text { function() return os.date("%B %Y", first_of_month()) end, grow = 1, text_align = "center", weight = 700 },
        ui.button { "›", style = arrow, on_click = function() shown.offset = shown.offset + 1 end },
      },
      ui.row(weekdays),
      ui.column { week(1), week(2), week(3), week(4), week(5), week(6) },
    }
  end,
}

ui.bar {
  height = 32, background = "#1e1e2e", color = "#cdd6f4",
  content = function()
    return ui.row {
      justify = "center",
      ui.button { function() return time.format("%a %d %b  %H:%M") end, style = arrow, on_click = function() calendar:toggle() end },
    }
  end,
}
```

## A bar with workspaces, volume and battery

Scroll over the volume to change it, and click it to mute.

```lua
local ui = require("minnow.ui")
local time = require("minnow.time")
local workspaces = require("minnow.workspaces")
local audio = require("minnow.audio")
local battery = require("minnow.battery")

local pill = { padding = { x = 10, y = 4 }, radius = 99, background = "#313244" }

local function workspace_buttons(monitor)
  return ui.row {
    gap = 4,
    ui.each {
      items = function() return workspaces.on(monitor) end,
      key = "id",
      function(workspace)
        return ui.button {
          function() return workspace.name end,
          style = pill, transition = 0.15,
          background = function() return workspace.active and "#89b4fa" or "#313244" end,
          color = function() return workspace.active and "#11111b" or "#cdd6f4" end,
          on_click = function() workspace:activate() end,
        }
      end,
    },
  }
end

local function volume()
  return ui.button {
    visible = function() return audio.output.percent ~= nil end,
    style = pill,
    function()
      if audio.output.muted then return "Muted" end
      return "Volume " .. (audio.output.percent or 0) .. "%"
    end,
    on_click = function() audio.output.muted = not audio.output.muted end,
    on_scroll = function(event) audio.output:change(-5 * event.steps_y) end,
  }
end

local function battery_level()
  return ui.text {
    visible = function() return battery.available end,
    style = pill,
    color = function() return battery.warning == "none" and "#cdd6f4" or "#f38ba8" end,
    function()
      local sign = battery.state == "charging" and "+" or ""
      return "Battery " .. (battery.percent or 0) .. "%" .. sign
    end,
  }
end

ui.bar {
  height = 36, background = "#1e1e2e", color = "#cdd6f4", padding = { x = 8 },
  content = function(monitor)
    return ui.row {
      ui.row { grow = 1, basis = 0, shrink = 0, workspace_buttons(monitor) },
      ui.text { function() return time.format("%H:%M") end, weight = 700 },
      ui.row { grow = 1, basis = 0, shrink = 0, gap = 8, justify = "end", volume(), battery_level() },
    }
  end,
}
```

## A bar that hides itself

Windows get the whole screen. When the pointer touches the upper edge, the bar slides out, and it goes away again after the pointer has left.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local time = require("minnow.time")

local look = {
  height = 36,
  edge = 1, -- how much of the edge waits for the pointer
  slide = 0.2, -- seconds to slide in or out
  wait = 0.5, -- seconds until it hides after the pointer has left
}

-- "shown" is the monitor whose bar is out. The window itself is high only while it has to be,
-- because what is below it gets no clicks.
local state = minnow.state { shown = "", high = false }

local shrink = minnow.after(look.slide, function() state.high = false end)
local hide = minnow.after(look.wait, function()
  state.shown = ""
  shrink:restart()
end)

local function show(monitor)
  hide:stop()
  shrink:stop()
  state.shown, state.high = monitor.name, true
end

ui.bar {
  id = "hiding", position = "top",
  reserve = false, -- other windows leave no room for it
  height = function() return state.high and look.height or look.edge end,
  content = function(monitor)
    return ui.box {
      id = "edge-" .. monitor.name, overflow = "hidden",
      on_enter = function() show(monitor) end,
      on_leave = function() hide:restart() end,
      ui.row {
        position = "absolute", top = 0, left = 0, right = 0, height = look.height,
        padding = { x = 12 }, background = "#1e1e2e", color = "#cdd6f4",
        translate_y = function() return state.shown == monitor.name and 0 or -look.height end,
        transition = { translate_y = { duration = look.slide, easing = "ease_out" } },
        ui.text { "Hello" },
        ui.spacer(),
        ui.text { function() return time.format("%a %d %b  %H:%M") end },
      },
    }
  end,
}
```

- **At another edge:** change `position`. At the bottom, use `bottom = 0` instead of `top = 0`, and `look.height` without the minus. On the left or right, use `width` instead of `height`, `ui.column` and `translate_x`.
- **With a popup:** the pointer leaves the bar when it goes to the popup. Start the function of `hide` with `if menu.is_open then return end`, and give the popup `on_close = function() hide:restart() end`.

## A taskbar

One button for each open window, with the icon of its app. A click focuses the window, or minimizes it if it has the focus already and the compositor can do that. The middle mouse button closes it.

```lua
local ui = require("minnow.ui")
local windows = require("minnow.windows")
local apps = require("minnow.apps")

local function icon_of(window)
  local app = apps.find(window.app_id)
  return { app and app.icon, "application-x-executable" } -- the first that exists
end

ui.bar {
  position = "bottom", height = 40, background = "#1e1e2e", color = "#cdd6f4", padding = 4,
  content = function()
    return ui.row {
      gap = 4,
      ui.each {
        items = function() return windows.all end,
        key = "id",
        function(window)
          return ui.button {
            max_width = 200, padding = { x = 10 }, gap = 8, radius = 6, transition = 0.15,
            background = function() return window.active and "#45475a" or "#00000000" end,
            hover = { background = "#313244" },
            ui.icon { name = function() return icon_of(window) end, size = 20, shrink = 0 },
            ui.text { function() return window.title end },
            on_click = function()
              if window.active and windows.supports("minimize") then
                window.minimized = true
              else
                window:focus()
              end
            end,
            on_middle_click = function() window:close() end,
          }
        end,
      },
    }
  end,
}
```

## A dock

Icons at the bottom: apps that are always there, and those that have a window. A dot shows which are open. A click starts an app, or goes to its next window.

```lua
local ui = require("minnow.ui")
local apps = require("minnow.apps")
local windows = require("minnow.windows")

-- Always there, in this order. The names are those of the .desktop files.
local pinned = { "firefox", "foot", "org.mozilla.Thunderbird" }
local look = { icon = 40, dot = 4, accent = "#89b4fa", open = "#cdd6f4" }

-- One name for an app, whether it comes from a window or from the list above.
local function key_of(id)
  local app = apps.find(id)
  return app and app.id or id
end

local function windows_of(key)
  local result = {}
  for _, window in ipairs(windows.all) do
    if key_of(window.app_id) == key then result[#result + 1] = window end
  end
  return result
end

-- The pinned apps, then the others that have a window, each one once.
local function entries()
  local result, seen = {}, {}
  local function add(id)
    local key = key_of(id)
    if id ~= "" and not seen[key] then
      seen[key] = true
      result[#result + 1] = key
    end
  end
  for _, id in ipairs(pinned) do add(id) end
  for _, window in ipairs(windows.all) do add(window.app_id) end
  return result
end

-- Starts the app, or goes to its next window.
local function press(key)
  local open = windows_of(key)
  if #open == 0 then return apps.launch { id = key } end
  local next_one = open[1]
  for i, window in ipairs(open) do
    if window.active then next_one = open[i % #open + 1] end
  end
  next_one:focus()
end

local function item(key)
  local function name()
    local app = apps.find(key)
    return app and app.name or key
  end
  local function dot()
    local open = windows_of(key)
    for _, window in ipairs(open) do
      if window.active then return look.accent end
    end
    return #open > 0 and look.open or "#00000000"
  end
  return ui.button {
    padding = 6, radius = 10, hover = { background = "#ffffff20" },
    label = name, tooltip = name, tooltip_side = "top",
    on_click = function() press(key) end,
    ui.column {
      align = "center", gap = 4,
      ui.icon {
        size = look.icon,
        name = function()
          local app = apps.find(key)
          return { app and app.icon, "application-x-executable" } -- the first that exists
        end,
      },
      ui.box { width = look.dot, height = look.dot, radius = look.dot / 2, background = dot },
    },
  }
end

ui.panel {
  id = "dock", position = "bottom", monitor = "all", open = true,
  reserve = true, -- other windows leave room for it
  margin = { bottom = 6 }, padding = { x = 8, y = 4 }, radius = 16,
  background = "#1e1e2ee0", color = "#cdd6f4",
  content = function()
    return ui.row { gap = 4, ui.each { items = entries, item } }
  end,
}
```

On several monitors, the same dock is on all of them. To show only the windows of one, compare `window.monitors` with `monitor.name`, which `content` gets.

## An app launcher

Bind a [key](#keys-and-starting-with-the-session) of your compositor to `minnowctl call launcher`. Type, choose with the arrow keys, and press Enter.

```lua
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
```

## Clipboard history with search

Bind a [key](#keys-and-starting-with-the-session) to `minnowctl call clipboard`. Type to search, and choose with a click, or with the arrow keys and Enter. Then paste as usual.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local clipboard = require("minnow.clipboard")

-- Keeps the history going while the panel is closed.
minnow.watch(function() return clipboard.entries end)

local state = minnow.state { typed = "", selected = 1 }
local panel

local found = minnow.computed(function()
  local typed, result = state.typed:lower(), {}
  for _, entry in ipairs(clipboard.entries) do
    -- Pictures have no text, so "picture" finds them. Of long texts, the beginning is enough.
    local text = entry.picture and "picture" or (entry.text or entry.preview):sub(1, 10000):lower()
    if text:find(typed, 1, true) then result[#result + 1] = entry end
  end
  return result
end)

local function copy(entry)
  if entry then
    entry:copy() -- it can be pasted, also after the panel has closed
    panel:close()
  end
end

local function move(steps)
  state.selected = math.max(1, math.min(#found(), state.selected + steps))
  local list = ui.find("clipboard-list")
  if list and #found() > 0 then list:scroll_to_row(state.selected) end
end

local function row(entry)
  return ui.button {
    justify = "start", gap = 8, padding = { x = 10, y = 6 }, radius = 6,
    background = function()
      local selected = found()[state.selected]
      return selected and selected.id == entry.id and "#45475a" or "#00000000"
    end,
    hover = { background = "#313244" },
    on_click = function() copy(entry) end,
    entry.picture and ui.image { source = entry.picture, height = 80, fit = "contain", grow = 1 }
      or ui.text { entry.preview, grow = 1 },
    ui.button {
      "×", padding = { x = 6 }, shrink = 0, label = "Forget",
      on_click = function() entry:remove() end,
    },
  }
end

panel = ui.panel {
  id = "clipboard", position = "center", width = 520, height = 460,
  keyboard = "always", close_on_click_outside = true,
  background = "#1e1e2e", color = "#cdd6f4", radius = 12, padding = 12,
  on_open = function() state.typed = "" state.selected = 1 end,
  -- The window gets these keys before the entry does.
  on_key = function(event)
    if event.key == "down" then move(1) return true end
    if event.key == "up" then move(-1) return true end
  end,
  content = function()
    return ui.column {
      gap = 8,
      ui.entry {
        id = "clipboard-search", autofocus = true, placeholder = "Search what you copied",
        padding = 10, radius = 8, background = "#313244",
        on_change = function(text) state.typed = text state.selected = 1 end,
        on_submit = function() copy(found()[state.selected]) end,
      },
      ui.text {
        visible = function() return #found() == 0 end,
        "Nothing found", opacity = 0.6, text_align = "center", padding = 16,
      },
      ui.list {
        id = "clipboard-list", grow = 1, row_height = 34, row_height_varies = true,
        items = found, row,
      },
    }
  end,
}

minnow.command("clipboard", function() panel:toggle() end)
```

## Choosing the sound output

The bar shows the volume. A click opens a slider and all speakers and headphones, and a click on one of them uses it from now on.

```lua
local ui = require("minnow.ui")
local audio = require("minnow.audio")

local colors = { back = "#1e1e2e", text = "#cdd6f4", raised = "#313244", accent = "#89b4fa" }

local function percent() return math.floor((audio.output.percent or 0) + 0.5) end

local function device_button(device)
  return ui.button {
    justify = "start", gap = 10, padding = 8, radius = 8,
    background = function() return device.active and colors.raised or "#00000000" end,
    hover = { background = "#ffffff20" },
    ui.icon { name = function() return { device.icon, "audio-card" } end, size = 20, shrink = 0 },
    ui.column {
      grow = 1, shrink = 1,
      ui.text { function() return device.name end },
      ui.text {
        visible = function() return device.detail ~= "" end,
        function() return device.detail end, size = 11, opacity = 0.7,
      },
    },
    ui.text { "✓", color = colors.accent, visible = function() return device.active end },
    on_click = function() device:activate() end,
  }
end

local menu = ui.popup {
  id = "sound", width = 300, background = colors.back, color = colors.text, radius = 12, padding = 12,
  content = function()
    return ui.column {
      gap = 8,
      ui.row {
        gap = 10,
        ui.slider {
          grow = 1, label = "Volume", fill_color = colors.accent,
          value = percent,
          on_change = function(value) audio.output.percent = value end,
        },
        ui.text { function() return percent() .. "%" end, width = 40, text_align = "end" },
      },
      ui.each { items = function() return audio.outputs end, key = "id", device_button },
    }
  end,
}

ui.bar {
  height = 32, background = colors.back, color = colors.text, padding = { x = 8 },
  content = function()
    return ui.row {
      justify = "end",
      ui.button {
        padding = { x = 8, y = 4 }, radius = 6, hover = { background = "#ffffff20" },
        visible = function() return audio.output.percent ~= nil end,
        function() return audio.output.muted and "Muted" or "Volume " .. percent() .. "%" end,
        on_click = function() menu:toggle() end,
        on_right_click = function() audio.output.muted = not audio.output.muted end,
        on_scroll = function(event) audio.output:change(-5 * event.steps_y) end,
      },
    }
  end,
}
```

Microphones work the same way with `audio.inputs` and `audio.input`. Scrolling stops at 100%. `audio.output:change(5, 150)` goes further.

## Pairing Bluetooth devices

A button in the bar opens a panel that looks for devices nearby. A click on one pairs it, and a second click cancels that. If the device needs a code or a yes, a second panel asks for it. The search ends when the panel closes, or after `discovery_limit`.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local bluetooth = require("minnow.bluetooth")

local colors = { back = "#1e1e2e", text = "#cdd6f4", raised = "#313244", accent = "#89b4fa" }
local words = {
  enter_pin = "Type the PIN of the device. Old ones often use 0000.",
  enter_passkey = "Type the number that the device shows.",
  show_pin = "Type this code on the device, then press Enter there.",
  show_passkey = "Type this code on the device, then press Enter there.",
  confirm = "Does the device show this number?",
  allow_pairing = "This device wants to pair.",
  allow_service = "This device wants to use this computer.",
  rejected = "The code was wrong, or the device said no.",
  no_answer = "The device did not answer. Is it on and close?",
}
-- What the last attempt to pair each device said.
local last = minnow.state {}

local function device_row(device)
  return ui.button {
    justify = "start", gap = 10, padding = 8, radius = 8,
    hover = { background = "#ffffff20" },
    ui.icon { name = function() return { device.icon, "bluetooth" } end, size = 20, shrink = 0 },
    ui.column {
      grow = 1, shrink = 1,
      -- Anybody can give a device any name, so the address is shown too.
      ui.text { function() return device.name end, max_lines = 1 },
      ui.text { device.id, size = 11, opacity = 0.6 },
    },
    ui.text {
      function()
        if device.state == "pairing" then return "Cancel" end
        return last[device.id] or (device.signal and device.signal .. "%" or "")
      end,
      color = colors.accent,
    },
    on_click = function()
      if device.state == "pairing" then device:cancel_pairing() return end
      device:pair(function(problem)
        last[device.id] = problem and (words[problem] or problem) or nil
        if not problem then device:trust(true) device:connect() end
      end)
    end,
  }
end

local search = ui.panel {
  id = "bluetooth-search", position = "center", width = 360, background = colors.back,
  color = colors.text, radius = 12, padding = 12, close_on_click_outside = true,
  on_open = function() bluetooth.start_discovery() end,
  content = function()
    return ui.column {
      gap = 6,
      ui.row {
        ui.text { "Devices nearby", weight = 700, grow = 1 },
        ui.text { function() return bluetooth.discovering and "Searching…" or "" end, opacity = 0.7 },
      },
      ui.each {
        items = function() return bluetooth.nearby end, key = "id",
        -- Most devices nearby have no name and cannot be paired.
        function(device)
          return ui.column { visible = function() return device.name ~= device.id end, device_row(device) }
        end,
      },
      ui.button {
        "Search again", padding = 6, radius = 6, background = colors.raised,
        visible = function() return not bluetooth.discovering end,
        on_click = function() bluetooth.start_discovery() end,
      },
    }
  end,
}

ui.panel {
  id = "bluetooth-question", position = "center", width = 320, keyboard = "always",
  background = colors.back, color = colors.text, radius = 12, padding = 16,
  open = function() return bluetooth.prompt ~= nil end,
  content = function()
    return ui.column {
      ui.each {
        items = function() return { bluetooth.prompt } end, key = "id",
        function(prompt)
          local enter = prompt.question == "enter_pin" or prompt.question == "enter_passkey"
          local yes = prompt.question == "confirm" or prompt.question:sub(1, 6) == "allow_"
          local wrong = minnow.state { value = false }
          return ui.column {
            gap = 10,
            ui.text { prompt.name, weight = 700, max_lines = 2 },
            ui.text { prompt.device_id, size = 11, opacity = 0.6 },
            ui.text { words[prompt.question], wrap = true },
            ui.text { prompt.code, size = 28, visible = prompt.code ~= "" },
            ui.text {
              function() return prompt.entered .. " of 6 typed" end,
              visible = prompt.question == "show_passkey", opacity = 0.7,
            },
            ui.entry {
              visible = enter, autofocus = true, background = colors.raised, padding = 6, radius = 6,
              on_submit = function(text) wrong.value = not prompt:answer(text) end,
            },
            ui.text { "That cannot be the code.", visible = function() return wrong.value end },
            ui.row {
              gap = 8, justify = "end",
              ui.button { "Cancel", padding = 6, radius = 6, on_click = function() prompt:refuse() end },
              ui.button {
                "Yes", padding = 6, radius = 6, background = colors.accent, color = colors.back,
                visible = yes, on_click = function() prompt:accept() end,
              },
            },
          }
        end,
      },
    }
  end,
}

ui.bar {
  height = 32, background = colors.back, color = colors.text, padding = { x = 8 },
  content = function()
    return ui.row {
      justify = "end",
      ui.button {
        ui.icon { name = "bluetooth-active-symbolic" }, label = "Add a Bluetooth device",
        visible = function() return bluetooth.available end,
        on_click = function() search:toggle() end,
      },
    }
  end,
}
```

The question panel reads `bluetooth.prompt` all the time, so BlueZ asks Minnow while this config runs. A question that nobody answers in `answer_limit` seconds counts as no. Questions that no program on this computer has begun, such as a phone that wants to pair, are refused unless you set `bluetooth.default_agent = true`.

## Popups for volume and brightness

One small window for the volume, the microphone, the monitor and the light under the keys. It appears when one of them changes, whoever changed it, and goes away a moment later. It ignores the mouse and never takes the keyboard. It stays away when Minnow starts, and when you only plug in headphones.

Everything about it is in the table at the top. `window`, `icon`, `bar` and `number` are options of [`ui.panel`](reference/ui.md#uipanel), `ui.icon`, `ui.progress` and `ui.text`, so you can add any other option of these.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local audio = require("minnow.audio")
local brightness = require("minnow.brightness")

local look = {
  -- What it appears for.
  shows = { volume = true, microphone = true, brightness = true, keyboard = true },
  seconds = 1.5, -- how long it stays after the last change
  window = {
    id = "levels", position = "bottom", margin = 60, monitor = "focused",
    layer = "top", -- "overlay" is also in front of fullscreen windows
    click_through = true,
    background = "#1e1e2ef0", color = "#cdd6f4", radius = 16, padding = { x = 20, y = 14 },
    border_width = 1, border_color = "#ffffff20",
    transition = 0.15, enter = { opacity = 0, translate_y = 12 }, leave = { opacity = 0 },
  },
  -- What is in it. Without one of these lines, that part is not there.
  icon = { size = 22 },
  bar = { width = 200, thickness = 6, max = 100, track_color = "#ffffff20", transition = 0.1 },
  number = { width = 48, text_align = "end", weight = 600 },
  arrange = ui.row, gap = 14, -- ui.column puts them below each other
  text = function(percent, muted) return muted and "Muted" or math.floor(percent) .. "%" end,
  colors = { normal = "#89b4fa", muted = "#6c7086", loud = "#fab387" }, -- loud: more than bar.max
  -- From low to high, as many as you like.
  icons = {
    volume = {
      "audio-volume-low-symbolic", "audio-volume-medium-symbolic", "audio-volume-high-symbolic",
      muted = "audio-volume-muted-symbolic",
    },
    microphone = {
      "microphone-sensitivity-low-symbolic", "microphone-sensitivity-medium-symbolic",
      "microphone-sensitivity-high-symbolic", muted = "microphone-sensitivity-muted-symbolic",
    },
    brightness = { "display-brightness-symbolic" },
    keyboard = { "keyboard-brightness-symbolic" },
  },
  -- For the commands at the end.
  step = 5, loudest = 100, -- up to 150
  -- A new device sets its own volume at first. Changes in these seconds are not shown.
  settle = 1,
}

-- Each gives the percent, whether it is muted, and which device it is about.
local function sound(name)
  return function()
    local device = audio[name]
    return device.percent, device.muted, device.id .. " " .. device.detail
  end
end
local levels = {
  volume = sound("output"),
  microphone = sound("input"),
  brightness = function() return brightness.percent, false, "monitor" end,
  keyboard = function() return brightness.keyboard_percent, false, "keyboard" end,
}

local state = minnow.state { open = false, kind = "volume" }
local hide = minnow.after(look.seconds, function() state.open = false end)

local function show(kind)
  if look.shows[kind] then
    state.kind, state.open = kind, true
    hide:restart()
  end
end

local function level()
  local percent, muted = levels[state.kind]()
  return percent or 0, muted
end

local function icon()
  local percent, muted = level()
  local names = look.icons[state.kind]
  local place = math.ceil(percent / 100 * #names)
  return muted and names.muted or names[math.max(1, math.min(place, #names))]
end

local function color()
  local percent, muted = level()
  if muted then return look.colors.muted end
  return percent > (look.bar.max or 100) and look.colors.loud or look.colors.normal
end

look.window.open = function() return state.open end
look.window.content = function()
  return look.arrange {
    gap = look.gap, align = "center",
    look.icon and ui.icon { style = look.icon, name = icon },
    look.bar and ui.progress { style = look.bar, value = level, fill_color = color },
    look.number and ui.text { style = look.number, function() return look.text(level()) end },
  }
end
ui.panel(look.window)

for kind, read in pairs(levels) do
  if look.shows[kind] then
    local settling = minnow.after(look.settle, function() end)
    local old = {}
    minnow.watch(function()
      local percent, muted, device = read()
      if device ~= old.device then
        settling:restart()
      elseif old.percent and percent and not settling.running
        and (percent ~= old.percent or muted ~= old.muted) then
        show(kind)
      end
      old = { percent = percent, muted = muted, device = device }
    end)
  end
end

-- For keys. These show the popup also if nothing changes, such as at 100 %.
local function command(name, kind, change)
  minnow.command(name, function()
    change()
    show(kind)
  end)
end
command("louder", "volume", function() audio.output:change(look.step, look.loudest) end)
command("quieter", "volume", function() audio.output:change(-look.step) end)
command("mute", "volume", function() audio.output.muted = not audio.output.muted end)
command("mute-microphone", "microphone", function() audio.input.muted = not audio.input.muted end)
command("brighter", "brightness", function() brightness.change(look.step) end)
command("darker", "brightness", function() brightness.change(-look.step) end)
```

Some changes to the table:

- **Upright, on the right:** `position = "right"` in `window`, `arrange = ui.column`, `text_align = "center"` in `number`, and `vertical = true, width = 6, height = 160` in `bar`.
- **Only the number:** remove the lines `icon` and `bar`, and `width` in `number`.
- **A bar up to 150 %:** `max = 150` in `bar`, and `loudest = 150`.
- **On all monitors:** `monitor = "all"` in `window`.
- **Over fullscreen windows:** `layer = "overlay"` in `window`. Seaside also has to allow it: `seasidectl settings set render.overlays_over_fullscreen true`.

### Keys

The popup appears whatever changes the volume, so keys that run `wpctl` or `brightnessctl` can stay as they are. The commands of this config do the same and need no other program. They also show the popup when there is nothing left to change.

Seaside, in `[keybinds]` of `~/.config/seaside/config.toml`:

```toml
"XF86AudioRaiseVolume" = "exec minnowctl call louder"
"XF86AudioLowerVolume" = "exec minnowctl call quieter"
"XF86AudioMute" = "exec minnowctl call mute"
"XF86AudioMicMute" = "exec minnowctl call mute-microphone"
"XF86MonBrightnessUp" = "exec minnowctl call brighter"
"XF86MonBrightnessDown" = "exec minnowctl call darker"
```

sway, in `~/.config/sway/config`:

```
bindsym --locked XF86AudioRaiseVolume exec minnowctl call louder
bindsym --locked XF86AudioLowerVolume exec minnowctl call quieter
bindsym --locked XF86AudioMute exec minnowctl call mute
bindsym --locked XF86AudioMicMute exec minnowctl call mute-microphone
bindsym --locked XF86MonBrightnessUp exec minnowctl call brighter
bindsym --locked XF86MonBrightnessDown exec minnowctl call darker
```

Hyprland, in `~/.config/hypr/hyprland.lua`:

```
hl.bind("XF86AudioRaiseVolume", hl.dsp.exec_cmd("minnowctl call louder"), { locked = true, repeating = true })
hl.bind("XF86AudioLowerVolume", hl.dsp.exec_cmd("minnowctl call quieter"), { locked = true, repeating = true })
hl.bind("XF86AudioMute", hl.dsp.exec_cmd("minnowctl call mute"), { locked = true })
hl.bind("XF86AudioMicMute", hl.dsp.exec_cmd("minnowctl call mute-microphone"), { locked = true })
hl.bind("XF86MonBrightnessUp", hl.dsp.exec_cmd("minnowctl call brighter"), { locked = true, repeating = true })
hl.bind("XF86MonBrightnessDown", hl.dsp.exec_cmd("minnowctl call darker"), { locked = true, repeating = true })
```

niri, in `binds` of `~/.config/niri/config.kdl`:

```kdl
XF86AudioRaiseVolume  allow-when-locked=true { spawn "minnowctl" "call" "louder"; }
XF86AudioLowerVolume  allow-when-locked=true { spawn "minnowctl" "call" "quieter"; }
XF86AudioMute         allow-when-locked=true repeat=false { spawn "minnowctl" "call" "mute"; }
XF86AudioMicMute      allow-when-locked=true repeat=false { spawn "minnowctl" "call" "mute-microphone"; }
XF86MonBrightnessUp   allow-when-locked=true { spawn "minnowctl" "call" "brighter"; }
XF86MonBrightnessDown allow-when-locked=true { spawn "minnowctl" "call" "darker"; }
```

## Notification popups

Popups in a corner, with everything that programs send: pictures, progress, links, buttons and answers. They stay while the pointer is on them. `minnowctl call quiet` turns "do not disturb" on and off.

Where they are, how they look and how long they stay is in the table at the top.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local process = require("minnow.process")
local notifications = require("minnow.notifications")

local look = {
  position = "top_right", margin = 12, width = 380, gap = 8,
  most = 5, -- popups at once, the others wait until there is room
  background = "#1e1e2ef0", color = "#cdd6f4", link = "#89b4fa",
  border = { low = "#45475a", normal = "#89b4fa", critical = "#f38ba8" },
  padding = 12, radius = 12, icon_size = 40,
  title_size = 14, text_size = 13, small_size = 11, body_lines = 6,
  time = "%H:%M", close = "×",
}

-- Seconds, if a program does not ask for a time of its own.
notifications.timeout = 6
notifications.popup_limit = look.most
notifications.resume_timeout = 1 -- at least this long after the pointer has left
-- Programs ask what they can use, so only say this if your popups have it.
notifications.shows_links = true
notifications.takes_replies = true

local small_button = {
  grow = 1, padding = { x = 10, y = 6 }, radius = 6, justify = "center",
  background = "#ffffff18", hover = { background = "#ffffff30" },
}

local function open_link(link)
  process.launch { command = { "xdg-open", link } }
end

local function header(n)
  return ui.row {
    gap = 10, align = "start",
    ui.icon {
      visible = function() return n.image ~= "" or n.icon ~= "" end,
      name = function() return n.image ~= "" and n.image or n.icon end,
      size = look.icon_size, shrink = 0,
    },
    ui.column {
      gap = 2, grow = 1, shrink = 1, size = look.text_size,
      ui.text {
        function() return n.app_name .. "  " .. os.date(look.time, n.time) end,
        size = look.small_size, opacity = 0.6,
      },
      ui.text { function() return n.title end, size = look.title_size, weight = 700, wrap = true, max_lines = 2 },
      ui.text {
        visible = function() return n.body ~= "" end,
        function() return n.body_parts end, -- with bold words and links
        wrap = true, max_lines = look.body_lines,
        link_style = { color = look.link, underline = true }, on_link = open_link,
      },
    },
    ui.button { look.close, shrink = 0, padding = { x = 6 }, on_click = function() n:dismiss() end },
  }
end

local function links(n)
  return ui.each {
    -- The address itself, because the text of a link may promise something else.
    items = function() return n.links end,
    function(link)
      return ui.button {
        link, color = look.link,
        on_click = function() open_link(link) end,
      }
    end,
  }
end

local function buttons(n)
  return ui.row {
    visible = function() return #n.actions > 0 end,
    gap = look.gap,
    ui.each {
      items = function() return { table.unpack(n.actions, 1, 3) } end,
      key = "id",
      function(action)
        return ui.button {
          style = small_button,
          on_click = function() n:invoke(action.id) end,
          action.icon ~= "" and ui.icon { name = action.icon } or ui.text { action.label },
        }
      end,
    },
  }
end

local function card(n)
  local typing = false
  return ui.button {
    -- A click does what the program wants, usually to open its window.
    on_click = function() n:activate() end,
    on_middle_click = function() n:dismiss() end,
    on_enter = function() n.paused = true end,
    on_leave = function() n.paused = typing end,
    padding = look.padding, radius = look.radius, background = look.background,
    border_width = 1, border_color = function() return look.border[n.urgency] end,
    ui.column {
      gap = look.gap, grow = 1,
      header(n),
      ui.progress {
        visible = function() return n.percent ~= nil end,
        value = function() return n.percent or 0 end,
      },
      links(n),
      buttons(n),
      ui.entry {
        visible = function() return n.can_reply end,
        placeholder = function() return n.reply_placeholder end,
        padding = 8, radius = 6, background = "#ffffff18",
        -- It also stays while you type.
        on_focus = function() typing = true; n.paused = true end,
        on_blur = function() typing = false; n.paused = false end,
        on_submit = function(text) n:reply(text) end,
      },
    },
  }
end

local popups = ui.panel {
  id = "notifications", layer = "overlay", keyboard = "on_click",
  position = look.position, margin = look.margin, width = look.width, color = look.color,
  content = function()
    return ui.column {
      gap = look.gap,
      ui.each {
        items = function() return notifications.popups end,
        key = "id",
        card,
      },
    }
  end,
}

-- The panel exists only while there is something to show.
minnow.watch(function()
  if #notifications.popups > 0 then popups:open() else popups:close() end
end)

minnow.command("quiet", function()
  notifications.do_not_disturb = not notifications.do_not_disturb
end)
```

## A notification list with a bell

A bell in the bar with the number of notifications. It opens a list of all that have arrived, with a switch for "do not disturb".

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local process = require("minnow.process")
local settings = require("minnow.settings")
local notifications = require("minnow.notifications")

local button = {
  padding = { x = 8, y = 4 }, radius = 6, hover = { background = "#ffffff20" },
}

-- "Do not disturb" is saved, so it is still on after a restart.
local function quiet() return settings.get("quiet", false) end
minnow.watch(function() notifications.do_not_disturb = quiet() end)

local function card(n)
  return ui.button {
    padding = 10, radius = 8, background = "#313244", hover = { background = "#45475a" },
    -- A click does what the program wants, usually to open its window.
    on_click = function() n:activate() end,
    ui.column {
      gap = 2, grow = 1,
      ui.row {
        gap = 8,
        ui.text { function() return n.title end, weight = 700, grow = 1 },
        ui.text { function() return os.date("%H:%M", n.time) end, size = 11, opacity = 0.6, shrink = 0 },
        -- A click on this one does not reach the button around it.
        ui.button {
          "×", style = button, padding = { x = 6 }, shrink = 0, label = "Remove",
          on_click = function() n:dismiss() end,
        },
      },
      ui.text {
        visible = function() return n.body ~= "" end,
        function() return n.body_parts end, wrap = true, max_lines = 4,
        link_style = { color = "#89b4fa", underline = true },
        on_link = function(link) process.launch { command = { "xdg-open", link } } end,
        -- Where the links lead, because their text may promise something else. Each has a
        -- line of its own, so that a long one does not push the others off the screen.
        tooltip = function()
          return #n.links > 0 and ui.column {
            ui.each { items = function() return n.links end, function(link) return ui.text { link } end },
          } or nil
        end,
      },
    },
  }
end

local list = ui.popup {
  id = "notification-list", width = 380,
  background = "#1e1e2e", color = "#cdd6f4", radius = 12, padding = 12, gap = 10,
  content = function()
    return ui.column {
      gap = 10,
      ui.row {
        gap = 8,
        ui.text { "Notifications", weight = 700, grow = 1 },
        ui.button {
          "Remove all", style = button, shrink = 0,
          visible = function() return #notifications.all > 0 end,
          on_click = function() notifications.dismiss_all() end,
        },
      },
      ui.row {
        ui.text { "Do not disturb", grow = 1 },
        ui.switch {
          label = "Do not disturb", checked = quiet,
          on_change = function(on) settings.set("quiet", on) end,
        },
      },
      ui.text {
        visible = function() return #notifications.all == 0 end,
        "Nothing here", opacity = 0.6, text_align = "center", padding = 16,
      },
      ui.scroll {
        max_height = 500, -- as high as its content until then
        ui.column {
          gap = 12,
          ui.each {
            items = function() return notifications.groups end,
            key = "id",
            function(group)
              return ui.column {
                gap = 6,
                ui.text { group.name, size = 11, opacity = 0.6 },
                ui.each { items = function() return group.notifications end, key = "id", card },
              }
            end,
          },
        },
      },
    }
  end,
}

local function bell()
  return ui.button {
    id = "bell", style = button, gap = 6, label = "Notifications",
    on_click = function() list:toggle() end,
    ui.icon {
      name = function()
        return quiet() and "notifications-disabled-symbolic" or "preferences-system-notifications-symbolic"
      end,
    },
    ui.text {
      visible = function() return #notifications.all > 0 end,
      function() return tostring(#notifications.all) end,
    },
  }
end

ui.bar {
  height = 32, background = "#1e1e2e", color = "#cdd6f4", padding = { x = 8 },
  content = function() return ui.row { justify = "end", bell() } end,
}
```

For popups too, add the example above. Both are in the same corner, so close the popups while the list is open: use `#notifications.popups > 0 and not list.is_open` in its `minnow.watch`.

## A power menu

A button is grey if the computer cannot do it.

```lua
local ui = require("minnow.ui")
local power = require("minnow.power")

local function entry(name, icon, allowed, action)
  return ui.button {
    justify = "start", gap = 10, padding = { x = 12, y = 8 }, radius = 6,
    enabled = allowed,
    hover = { background = "#ffffff20" }, disabled = { opacity = 0.4 },
    ui.icon { name = icon }, ui.text { name },
    on_click = action,
  }
end

local menu = ui.popup {
  id = "power", width = 180, background = "#1e1e2e", color = "#cdd6f4", radius = 10, padding = 6,
  content = function()
    return ui.column {
      entry("Suspend", "weather-clear-night-symbolic",
        function() return power.can_suspend end, function() power.suspend() end),
      entry("Restart", "system-reboot-symbolic",
        function() return power.can_restart end, function() power.restart() end),
      entry("Turn off", "system-shutdown-symbolic",
        function() return power.can_shut_down end, function() power.shut_down() end),
      ui.separator { margin = { y = 4 }, color = "#ffffff20" },
      entry("Log out", "system-log-out-symbolic", true, function() power.log_out() end),
    }
  end,
}

ui.bar {
  height = 32, background = "#1e1e2e", color = "#cdd6f4", padding = { x = 8 },
  content = function()
    return ui.row {
      justify = "end",
      ui.button { ui.icon { name = "system-shutdown-symbolic" }, label = "Power menu", on_click = function() menu:toggle() end },
    }
  end,
}
```

## A power menu over the whole screen

It covers everything, also the bar. Restarting, turning off and logging out ask first. Bind a [key](#keys-and-starting-with-the-session) to `minnowctl call power`, or let a button in the bar open it.

```lua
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

minnow.command("power", function()
  state.asks, state.problem = nil, ""
  menu:toggle()
end)
```

## A window that asks for passwords

Programs that need more rights, for example to install updates, ask for your password here. The config never sees it: `on_submit` gets a value that it can only pass on. If another program such as polkit-gnome does this already, the window stays closed until that program ends.

Look at the action before you type: it is what the program gets if the password is right. The program's name and file are only a hint, because a program can call itself anything and, with some effort, make its file look like another one. Other programs that run as you can also draw a window that looks like this one. [`minnow.admin`](reference/admin.md) says what else is not protected. Closing the window before you press Enter never counts as a failed login. If you have a fingerprint reader, read about `ask_at_once` in [`minnow.admin`](reference/admin.md) first.

```lua
local ui = require("minnow.ui")
local admin = require("minnow.admin")

-- How it goes, and below that everything the system says about it.
local function text(prompt)
  local lines = {}
  if prompt.checking then lines[1] = "Checking…" end
  if prompt.problem == "rejected" then lines[1] = "That was not right. Try again." end
  if prompt.problem == "failed" then lines[1] = "The password could not be checked." end
  if prompt.info ~= "" then lines[#lines + 1] = prompt.info end
  return table.concat(lines, "\n")
end

-- The file of the program. If another user runs it, only the name it has given itself is known.
local function who(prompt)
  if prompt.path ~= "" then return prompt.path end
  if prompt.program ~= "" then return prompt.program .. " (run by another user)" end
  return "A program that hides what it is"
end

-- A long text loses its middle, because the end of a command matters as much as its start.
local function detail(name, value, lines)
  return ui.row {
    gap = 8, visible = value ~= "",
    ui.text { name, width = 70, shrink = 0, opacity = 0.6 },
    ui.text { value, grow = 1, basis = 0, wrap = "anywhere", max_lines = lines, shorten = "middle", tooltip = value },
  }
end

local function button(name, action)
  return ui.button {
    name, padding = { x = 14, y = 6 }, radius = 6, background = "#ffffff14",
    hover = { background = "#ffffff28" }, on_click = action,
  }
end

local function ask(prompt)
  return ui.column {
    gap = 12,
    ui.text { prompt.message, size = 15, weight = 700, wrap = true, max_lines = 6 },
    detail("Program", who(prompt), 3),
    detail("Runs", prompt.command, 5),
    detail("Action", prompt.action, 2),
    ui.row {
      gap = 6, visible = #prompt.users > 1,
      ui.each {
        items = prompt.users,
        function(user)
          return ui.button {
            user, padding = { x = 10, y = 4 }, radius = 6,
            background = function() return prompt.user == user and "#89b4fa40" or "#ffffff14" end,
            on_click = function() prompt.user = user end,
          }
        end,
      },
    },
    ui.entry {
      autofocus = true, padding = { x = 10, y = 8 }, radius = 6, background = "#11111b",
      password = function() return prompt.hidden end,
      -- Nothing but this prompt can get what is typed here.
      password_for = prompt,
      read_only = function() return prompt.checking end,
      placeholder = function() return prompt.question or "Password of " .. prompt.user end,
      on_submit = function(password) prompt:answer(password) end,
    },
    ui.text { function() return text(prompt) end, color = "#f9e2af", wrap = true, max_lines = 8 },
    ui.row { gap = 8, justify = "end", button("Cancel", function() prompt:cancel() end) },
  }
end

ui.panel {
  id = "admin", layer = "overlay", position = "center", keyboard = "always", width = 380,
  background = "#1e1e2e", color = "#cdd6f4", radius = 12, padding = 20,
  open = function() return admin.prompt ~= nil end,
  -- Escape.
  on_close = function() if admin.prompt then admin.prompt:cancel() end end,
  content = function()
    return ui.column {
      -- A new prompt gets new elements, so that nothing typed for one ends up in another.
      ui.each { items = function() return { admin.prompt } end, key = "id", ask },
    }
  end,
}
```

## Lock the screen when nobody is there

After 4 minutes the screen gets darker, after 5 it is locked, and after 10 the monitors go off. Before the computer sleeps it is locked as well. A video keeps all of this from happening, and so does the button in the bar.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local idle = require("minnow.idle")
local lock = require("minnow.lock")
local monitors = require("minnow.monitors")

lock.before_sleep = true
lock.lock_on_request = true -- loginctl lock-session

if idle.available then
  local dim = idle.watch { after = 240 }
  ui.panel {
    id = "dim", layer = "overlay", width = "fill", height = "fill", reserve = false,
    background = "#000000b0", enter = { opacity = 0 }, transition = 1,
    open = function() return dim.idle and not lock.locked end,
    content = function() return ui.box {} end,
  }

  idle.watch { after = 300, on_idle = function() lock.lock() end }

  -- A minute is enough if the screen is locked already.
  local long, short = idle.watch { after = 600 }, idle.watch { after = 60 }
  if monitors.can_sleep then
    minnow.watch(function()
      monitors.asleep = long.idle or (lock.locked and short.idle)
    end)
  end
end

ui.bar {
  height = 32, background = "#1e1e2e", color = "#cdd6f4", padding = { x = 8 },
  content = function()
    return ui.row {
      justify = "end", gap = 12,
      ui.button {
        function() return idle.keep_awake and "Stays awake" or "May sleep" end,
        on_click = function()
          -- Not every compositor can do it.
          if not pcall(function() idle.keep_awake = not idle.keep_awake end) then
            print("This compositor cannot keep the computer awake")
          end
        end,
      },
      ui.button { "Lock", on_click = function() lock.lock() end },
    }
  end,
}
```

To let the computer sleep after an hour, add this. It is locked before:

```lua
local power = require("minnow.power")
idle.watch { after = 3600, on_idle = function() power.suspend() end }
```

| Compositor | What works |
|---|---|
| sway, labwc, Hyprland, niri | Everything |
| Seaside | Everything except `monitors.asleep`. It turns monitors off by itself, with `[idle]` in its config |
| Others | Look at `idle.available`, `lock.available` and `monitors.can_sleep`. Without the protocol for it, that part is left out |

If another program does the same, such as `swayidle` or `hypridle`, stop it, or both lock the screen.

## Music in the bar

Only there while a player runs.

```lua
local ui = require("minnow.ui")
local media = require("minnow.media")

local function control(icon, label, action)
  return ui.button {
    ui.icon { name = icon }, label = label, padding = 6, radius = 6,
    hover = { background = "#ffffff20" },
    on_click = function() if media.active then action(media.active) end end,
  }
end

ui.bar {
  height = 36, background = "#1e1e2e", color = "#cdd6f4", padding = { x = 8 },
  content = function()
    return ui.row {
      gap = 4,
      ui.when {
        condition = function() return media.active ~= nil end,
        function()
          return ui.row {
            gap = 4,
            control("media-skip-backward-symbolic", "Previous", function(player) player:previous() end),
            control("media-playback-start-symbolic", "Play or pause", function(player) player:toggle() end),
            control("media-skip-forward-symbolic", "Next", function(player) player:next() end),
            ui.text {
              max_width = 300,
              function()
                local player = media.active
                if not player then return "" end
                return player.artist ~= "" and player.artist .. " – " .. player.title or player.title
              end,
            },
          }
        end,
      },
    }
  end,
}
```

## How busy the computer is

A graph of the last minute. `minnow.system` measures only what something shows, here the text next to the graph. (In a picture of `minnow shot` the graph is empty, because no time passes.) Reading a value in a timer alone does not keep it up to date.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local system = require("minnow.system")

-- One history for all monitors: 30 points, one every 2 seconds.
local history = minnow.state { cpu = {} }

minnow.every(2, function()
  local points = { table.unpack(history.cpu, math.max(1, #history.cpu - 28)) }
  points[#points + 1] = system.cpu_percent or 0
  history.cpu = points
end)

ui.bar {
  height = 36, background = "#1e1e2e", color = "#cdd6f4", padding = { x = 8 },
  content = function()
    return ui.row {
      gap = 12,
      ui.graph {
        width = 120, height = 24, min = 0, max = 100, thickness = 1.5,
        color = "#89b4fa", fill_color = "#89b4fa40",
        points = function() return history.cpu end,
      },
      ui.text { function() return "CPU " .. (system.cpu_percent or 0) .. "%" end },
      ui.text { function() return "Memory " .. system.memory_percent .. "%" end },
    }
  end,
}
```

## A timer

Click to start and stop, scroll to change the minutes.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")

local timer = minnow.state { minutes = 25, left = 25 * 60, running = false }

local ticking = minnow.every(1, function()
  timer.left = timer.left - 1
  if timer.left <= 0 then
    timer.running = false
    timer.left = timer.minutes * 60
    print("Time is up")
  end
end)
ticking:stop()

-- Nothing runs while the timer is stopped.
minnow.watch(function() return timer.running end, function(running)
  if running then ticking:restart() else ticking:stop() end
end)

ui.bar {
  height = 40, background = "#1e1e2e", color = "#cdd6f4", padding = { x = 8 },
  content = function()
    return ui.button {
      gap = 10, align_self = "start", padding = { x = 8 }, radius = 6,
      hover = { background = "#ffffff20" },
      ui.ring {
        width = 24, height = 24, thickness = 4, track_color = "#ffffff20", fill_color = "#a6e3a1",
        max = function() return timer.minutes * 60 end,
        value = function() return timer.left end,
      },
      ui.text { function() return string.format("%d:%02d", timer.left // 60, timer.left % 60) end },
      on_click = function() timer.running = not timer.running end,
      on_scroll = function(event)
        if not timer.running then
          timer.minutes = math.max(1, timer.minutes - (event.steps_y > 0 and 1 or -1))
          timer.left = timer.minutes * 60
        end
      end,
    }
  end,
}
```

## A clock on the desktop

A panel on the layer `"bottom"` is behind all windows and in front of the wallpaper.

```lua
local ui = require("minnow.ui")
local time = require("minnow.time")

ui.panel {
  id = "desktop-clock", open = true, position = "bottom_right", margin = 48,
  layer = "bottom", click_through = true, color = "#ffffff",
  content = function()
    return ui.column {
      align = "end",
      ui.text { function() return time.format("%H:%M") end, size = 96, weight = 200 },
      ui.text { function() return time.format("%A, %d %B") end, size = 24, opacity = 0.8 },
    }
  end,
}
```

## A to-do list on the desktop

A card behind your windows. Click into the line, type and press Enter. A click on a task ticks it off. The list is saved and still there after a restart. It is on the monitor where you work when Minnow starts, and `monitor = "DP-1"` puts it on a certain one.

```lua
local ui = require("minnow.ui")
local settings = require("minnow.settings")

local colors = { back = "#1e1e2ee0", text = "#cdd6f4", raised = "#313244", accent = "#a6e3a1" }

-- Each call of "get" gives a new table. Changing it saves nothing until "set" gets it.
local function tasks() return settings.get("tasks", {}) end

local function add(text)
  if not text:find("%S") then return end
  local list, id = tasks(), 1
  for _, task in ipairs(list) do id = math.max(id, task.id + 1) end
  list[#list + 1] = { id = id, text = text, done = false }
  settings.set("tasks", list)
end

local function tick(id)
  local list = tasks()
  for _, task in ipairs(list) do
    if task.id == id then task.done = not task.done end
  end
  settings.set("tasks", list)
end

local function remove(id)
  local list = {}
  for _, task in ipairs(tasks()) do
    if task.id ~= id then list[#list + 1] = task end
  end
  settings.set("tasks", list)
end

local function row(task)
  return ui.row {
    gap = 4,
    ui.button {
      id = "task-" .. task.id, grow = 1, shrink = 1, justify = "start", gap = 10, padding = 8, radius = 8,
      hover = { background = "#ffffff18" },
      on_click = function() tick(task.id) end,
      ui.text { task.done and "✓" or "○", width = 16, shrink = 0, color = colors.accent },
      ui.text {
        task.text, grow = 1, shrink = 1, wrap = true,
        strikethrough = task.done, opacity = task.done and 0.5 or 1,
      },
    },
    ui.button {
      "×", label = "Delete", shrink = 0, padding = { x = 8, y = 4 }, radius = 6,
      hover = { background = "#ffffff18" },
      on_click = function() remove(task.id) end,
    },
  }
end

ui.panel {
  id = "tasks", open = true, position = "top_right", margin = 48, width = 320,
  layer = "bottom", -- behind windows, in front of the wallpaper
  keyboard = "on_click", -- it can be typed into, but never takes the keyboard by itself
  close_on_escape = false,
  background = colors.back, color = colors.text, radius = 16, padding = 16,
  content = function()
    return ui.column {
      gap = 10,
      ui.text { "To do", size = 18, weight = 700 },
      ui.entry {
        id = "new-task", placeholder = "Add a task", padding = 8, radius = 8, background = colors.raised,
        on_submit = function(text)
          add(text)
          ui.find("new-task"):clear()
        end,
      },
      ui.scroll {
        max_height = 400,
        ui.column { ui.each { items = tasks, key = "id", row } },
      },
    }
  end,
}
```

## The output of a program

Use this only for things that no module of Minnow knows. This program stays and prints a line for each change, which costs much less than to start one again and again.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local process = require("minnow.process")

local state = minnow.state { layout = "" }

process.run {
  command = { "swaymsg", "--monitor", "--type", "subscribe", '["input"]' },
  on_line = function(line)
    state.layout = line:match('"xkb_active_layout_name": "([^"]+)"') or state.layout
  end,
}

ui.bar {
  height = 32, padding = { x = 12 },
  content = function()
    return ui.row { ui.text { function() return state.layout end } }
  end,
}
```

## A shader behind the clock

Light that moves slowly behind the time. This needs the graphics card, see [How Minnow draws](drawing.md). Without one, the `fallback` is a plain color. A higher `frame_rate` looks smoother and costs more, and without `time` in the shader nothing is ever drawn again.

```lua
local ui = require("minnow.ui")
local time = require("minnow.time")

local light = [[
  uniform float time;
  uniform vec4 left;
  uniform vec4 right;
  vec4 color(vec2 position) {
    float x = position.x / size.x;
    float wave = 0.5 + 0.5 * sin(x * 4.0 + time * 0.8);
    return mix(left, right, wave);
  }
]]

ui.bar {
  height = 36, background = "#1e1e2e", color = "#ffffff", padding = 4,
  content = function()
    return ui.row {
      justify = "center",
      ui.box {
        width = 160, height = 28, align = "center", justify = "center",
        ui.shader {
          position = "absolute", left = 0, top = 0, width = 160, height = 28, radius = 14,
          code = light, frame_rate = 15,
          inputs = { left = "#5080d0", right = "#a050c0" },
          fallback = { background = "#5080d0" },
        },
        ui.text { function() return time.format("%H:%M") end, weight = 700 },
      },
    }
  end,
}
```

## Frosted glass

The cover of the song, and its title on a pane of glass. `blur` is for what the same window has drawn below an element, which needs the graphics card, see [How Minnow draws](drawing.md). The `fallback` is less transparent, so the title can be read without blur too.

```lua
local ui = require("minnow.ui")
local media = require("minnow.media")

ui.panel {
  id = "cover", position = "bottom_right", margin = 16, layer = "bottom",
  background = "#00000000", color = "#ffffff",
  open = function() return media.active ~= nil end,
  content = function()
    return ui.box {
      width = 240, height = 240, radius = 16, overflow = "hidden", background = "#313244",
      ui.image {
        position = "absolute", left = 0, top = 0, width = 240, height = 240, fit = "cover",
        source = function() return media.active and media.active.art or "" end,
      },
      ui.column {
        position = "absolute", left = 12, right = 12, bottom = 12, padding = 10, radius = 10,
        background = "#00000040", blur = 12,
        fallback = { background = "#1e1e2ee0" },
        ui.text { function() return media.active and media.active.title or "" end, weight = 700 },
        ui.text { function() return media.active and media.active.artist or "" end, size = 12 },
      },
    }
  end,
}
```

## Previews of all windows

An overview that shows what each window is doing. A click on one goes there. Bind `minnowctl call overview` to a key.

The compositor copies the pictures, and only while the overview is open and something in a window changes. Seaside, Sway and labwc can do this. Where that is not possible, or without a graphics card, there is only the icon of the app. See [How Minnow draws](drawing.md).

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local windows = require("minnow.windows")
local apps = require("minnow.apps")

local state = minnow.state { open = false }
minnow.command("overview", function() state.open = not state.open end)

local function icon_of(window)
  local app = apps.find(window.app_id)
  return { app and app.icon, "application-x-executable" }
end

ui.panel {
  id = "overview", keyboard = "always", close_on_click_outside = true,
  background = "#1e1e2ef0", color = "#cdd6f4", radius = 16, padding = 16,
  open = function() return state.open end,
  on_close = function() state.open = false end,
  content = function()
    return ui.row {
      gap = 12, wrap = true, max_width = 1000,
      ui.each {
        items = function() return windows.all end,
        key = "id",
        function(window)
          return ui.button {
            padding = 8, radius = 10, transition = 0.15,
            hover = { background = "#ffffff18" },
            on_click = function()
              window:focus()
              state.open = false
            end,
            ui.column {
              gap = 8, width = 224,
              ui.image {
                width = 224, height = 126, radius = 6, background = "#313244",
                source = function() return window.live_picture or "" end,
              },
              ui.row {
                gap = 6,
                ui.icon { name = function() return icon_of(window) end, size = 16, shrink = 0 },
                ui.text { function() return window.title end, shrink = 1 },
              },
            },
          }
        end,
      },
    }
  end,
}
```

## A window switcher

Pictures of all windows, the one you used last first. Bind a key of your compositor to `minnowctl call switcher`. Tab, Shift+Tab and the arrow keys choose, Enter goes there, Escape closes it.

These are still pictures: the processor draws them, so they work without a graphics card, and they cost nothing while the switcher is closed. Each one is taken again every 5 seconds while you look. A window that gives no picture shows the icon of its app. Seaside, Sway and labwc can do this, also for minimized windows and those on other workspaces.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local windows = require("minnow.windows")
local apps = require("minnow.apps")

local state = minnow.state { used = {}, selected = 1 }
local switcher

-- The ids of windows, the last one that was active first.
minnow.watch(function() return windows.active and windows.active.id end, function(id)
  if not id then return end
  local used = { id }
  for _, other in ipairs(state.used) do
    if other ~= id then used[#used + 1] = other end
  end
  state.used = used
end)

local ordered = minnow.computed(function()
  local rank = {}
  for place, id in ipairs(state.used) do rank[id] = place end
  local list = {}
  for _, window in ipairs(windows.all) do list[#list + 1] = window end
  table.sort(list, function(a, b) return (rank[a.id] or math.huge) < (rank[b.id] or math.huge) end)
  return list
end)

local function chosen() return ordered()[state.selected] end

local function move(steps)
  local count = #ordered()
  if count > 0 then state.selected = (state.selected - 1 + steps) % count + 1 end
end

local function icon_of(window)
  local app = apps.find(window.app_id)
  return "icon:" .. (app and app.icon or "application-x-executable")
end

switcher = ui.panel {
  id = "switcher", position = "center", keyboard = "always", close_on_click_outside = true,
  background = "#1e1e2ef0", color = "#cdd6f4", radius = 16, padding = 16,
  on_open = function() state.selected = #ordered() > 1 and 2 or 1 end,
  on_key = function(event)
    if event.key == "tab" then move(event.shift and -1 or 1) return true end
    if event.key == "right" then move(1) return true end
    if event.key == "left" then move(-1) return true end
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
      ui.each {
        items = ordered,
        key = "id",
        function(window)
          return ui.column {
            gap = 8, width = 240, padding = 8, radius = 10,
            background = function()
              local selected = chosen()
              return selected and selected.id == window.id and "#45475a" or "#00000000"
            end,
            ui.image {
              width = 224, height = 126, radius = 6,
              source = function() return window.picture or "" end,
              refresh_every = 5,
              fallback = { source = function() return icon_of(window) end, padding = 30 },
            },
            ui.text { function() return window.title end, shorten = "end" },
          }
        end,
      },
    }
  end,
}

minnow.command("switcher", function() switcher:toggle() end)
```

## Colors from the wallpaper

Seaside picks colors from the wallpaper and writes them to `~/.cache/seaside/colors/` (see [Colors from the wallpaper](https://github.com/Zelmari/seaside/blob/main/docs/user-guide.md#colors-from-the-wallpaper) in its guide). `colors.sh` there has one line for each color, such as `accent='#d9821e'`. Read it with `minnow.files`, and the bar changes with the wallpaper. Until the file exists, the colors after `or` are used.

The names are `background`, `surface`, `surface_variant`, `foreground`, `foreground_muted`, `accent`, `accent_variant`, `on_accent`, `color0` to `color15`, and `accent_100` (light) to `accent_900` (dark). They follow `color_scheme` in Seaside's `[appearance]`.

```lua
local ui = require("minnow.ui")
local time = require("minnow.time")
local files = require("minnow.files")
local workspaces = require("minnow.workspaces")

local function wallpaper(name, fallback)
  local text = files.read("~/.cache/seaside/colors/colors.sh") or ""
  return text:match("\n" .. name .. "='(#%x+)'") or fallback
end

ui.bar {
  height = 36, padding = { x = 8 }, transition = 0.3,
  background = function() return wallpaper("background", "#1e1e2e") end,
  color = function() return wallpaper("foreground", "#cdd6f4") end,
  content = function(monitor)
    return ui.row {
      gap = 4,
      ui.each {
        items = function() return workspaces.on(monitor) end,
        key = "id",
        function(workspace)
          return ui.button {
            function() return workspace.name end,
            padding = { x = 10, y = 4 }, radius = 99, transition = 0.15,
            background = function()
              return workspace.active and wallpaper("accent", "#89b4fa") or wallpaper("surface", "#313244")
            end,
            color = function()
              return workspace.active and wallpaper("on_accent", "#11111b") or wallpaper("foreground", "#cdd6f4")
            end,
            on_click = function() workspace:activate() end,
          }
        end,
      },
      ui.row {
        grow = 1, justify = "end",
        ui.text {
          function() return time.format("%H:%M") end,
          weight = 700, color = function() return wallpaper("accent", "#89b4fa") end,
        },
      },
    }
  end,
}
```

Seaside can tell when the colors change, too: `seasidectl events colors.changed` prints a line for each change, with all colors in JSON.

## Moving from Waybar

Minnow does not read the files of Waybar. This is where you find what its modules do:

| Waybar | Minnow |
|---|---|
| `sway/workspaces`, `hyprland/workspaces`, `ext/workspaces` | [`workspaces.on(monitor)`](reference/workspaces.md) |
| `sway/window`, `hyprland/window` | [`windows.active`](reference/windows.md) |
| `wlr/taskbar` | [A taskbar](#a-taskbar) |
| `sway/mode`, `sway/language` | A [program that reports changes](#the-output-of-a-program), such as `swaymsg --monitor` |
| `clock` | [`time.format`](reference/time.md) with the same `%` letters. For `{calendar}`, see [the calendar](#a-clock-with-a-calendar) |
| `cpu`, `memory`, `temperature`, `disk`, `load` | [`minnow.system`](reference/system.md) |
| `network`, `bluetooth` | [`minnow.network`](reference/network.md), [`minnow.bluetooth`](reference/bluetooth.md) |
| `pulseaudio`, `wireplumber` | [`minnow.audio`](reference/audio.md) |
| `battery`, `backlight` | [`minnow.battery`](reference/battery.md), [`minnow.brightness`](reference/brightness.md) |
| `power-profiles-daemon` | [`power.profile`](reference/power.md) |
| `mpris` | [Music in the bar](#music-in-the-bar) |
| `tray` | [`minnow.tray`](reference/tray.md) |
| `idle_inhibitor` | [`idle.keep_awake`](reference/idle.md) |
| `custom/...` with `interval` | [`minnow.every`](reference/minnow.md) and [`process.run`](reference/process.md) |
| `custom/...` without it | [`process.run`](reference/process.md) with `on_line` |
| `states`, `format-icons` | An `if` in the function of `color`, `background` or the text |
| `tooltip-format` | `tooltip`, with a text or a function that returns an element |
| `format-alt` | A value in `minnow.state` that `on_click` changes |
| `on-click`, `on-click-right`, `on-scroll-up` | `on_click`, `on_right_click`, `on_scroll` |
| `style.css` | Options of the elements, see [Colors, fonts and animations](styling.md) |

## Keys, and starting with the session

The compositor owns the keys. Give your config a command:

```lua
local minnow = require("minnow")
minnow.command("launcher", function() print("open a window here, such as launcher:toggle()") end)
```

Then let a key run `minnowctl call launcher`. Another key works the same way, and a key that has a job already needs its old line removed.

**Seaside**, in `~/.config/seaside/config.toml`. Super and Space start wofi there at first, so change that line:

```toml
[keybinds]
"Super+Space" = "exec minnowctl call launcher"
"Super+Escape" = "exec minnow-lock"
```

`systemctl --user enable --now minnow` starts Minnow, now and with each login.

**Sway**, in `~/.config/sway/config`. `$mod+d` opens a menu there at first:

```
bindsym $mod+d exec minnowctl call launcher
bindsym $mod+Escape exec minnow-lock
exec minnow
```

**niri**, in `~/.config/niri/config.kdl`:

```kdl
binds {
    Mod+D { spawn "minnowctl" "call" "launcher"; }
    Super+Alt+L { spawn "minnow-lock"; }
}
```

`systemctl --user add-wants niri.service minnow.service` starts Minnow with niri. Remove the line `spawn-at-startup "waybar"`, or there are two bars.

**Hyprland**, in `~/.config/hypr/hyprland.lua`:

```
hl.bind("SUPER + D", hl.dsp.exec_cmd("minnowctl call launcher"))
hl.bind("SUPER + Escape", hl.dsp.exec_cmd("minnow-lock"))
hl.on("hyprland.start", function() hl.exec_cmd("minnow") end)
```

**labwc:** put `minnow &` into `~/.config/labwc/autostart`, and this into `<keyboard>` of `~/.config/labwc/rc.xml`:

```xml
<keybind key="W-d"><action name="Execute" command="minnowctl call launcher" /></keybind>
```

`minnow-lock` is [the lock screen](lock-screen.md) of Minnow. As a key of its own it also works if Minnow has a problem. Another screen locker, such as `swaylock -f`, works the same way.
