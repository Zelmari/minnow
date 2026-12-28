# Recipes

Each recipe is a whole config. Copy it into `~/.config/minnow/init.lua`, or into [a file of its own](files.md) that you load with `require`.

- [A clock with a calendar](#a-clock-with-a-calendar)
- [A bar with workspaces, volume and battery](#a-bar-with-workspaces-volume-and-battery)
- [A taskbar](#a-taskbar)
- [An app launcher](#an-app-launcher)
- [Popups for volume and brightness](#popups-for-volume-and-brightness)
- [Notification popups](#notification-popups)
- [A power menu](#a-power-menu)
- [Music in the bar](#music-in-the-bar)
- [How busy the computer is](#how-busy-the-computer-is)
- [A timer](#a-timer)
- [A clock on the desktop](#a-clock-on-the-desktop)
- [The output of a program](#the-output-of-a-program)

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

## A taskbar

One button for each open window, with the icon of its app. A click focuses the window, or minimizes it if it has the focus already. The middle mouse button closes it.

```lua
local ui = require("minnow.ui")
local windows = require("minnow.windows")
local apps = require("minnow.apps")

local function icon_of(window)
  local app = apps.find(window.app_id)
  return app and app.icon or "application-x-executable"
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
              if window.active then window.minimized = true else window:focus() end
            end,
            on_middle_click = function() window:close() end,
          }
        end,
      },
    }
  end,
}
```

## An app launcher

Bind a key of your compositor to `minnowctl call launcher`. Type, choose with the arrow keys, and press Enter.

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
            ui.icon { name = app.icon, size = 28 },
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
        function() return n.body end,
        wrap = true, max_lines = look.body_lines,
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
        on_click = function() process.launch { command = { "xdg-open", link } } end,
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
      entry("Suspend", "system-suspend-symbolic",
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

A graph of the last minute. `minnow.system` measures only while something shows it.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local system = require("minnow.system")

local history = minnow.state { cpu = {} }

ui.bar {
  height = 36, background = "#1e1e2e", color = "#cdd6f4", padding = { x = 8 },
  content = function()
    minnow.watch(function() return system.cpu_percent end, function(percent)
      local points = { table.unpack(history.cpu, math.max(1, #history.cpu - 28)) }
      points[#points + 1] = percent or 0
      history.cpu = points
    end)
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

A panel on the layer `"background"` is behind all windows.

```lua
local ui = require("minnow.ui")
local time = require("minnow.time")

ui.panel {
  id = "desktop-clock", open = true, position = "bottom_right", margin = 48,
  layer = "background", click_through = true, color = "#ffffff",
  content = function()
    return ui.column {
      align = "end",
      ui.text { function() return time.format("%H:%M") end, size = 96, weight = 200 },
      ui.text { function() return time.format("%A, %d %B") end, size = 24, opacity = 0.8 },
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
