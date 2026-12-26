# Recipes

Each recipe is a whole config. Copy it into `~/.config/minnow/init.lua`, or into [a file of its own](files.md) that you load with `require`.

- [A clock with a calendar](#a-clock-with-a-calendar)
- [A bar with workspaces, volume and battery](#a-bar-with-workspaces-volume-and-battery)
- [A taskbar](#a-taskbar)
- [An app launcher](#an-app-launcher)
- [A popup when the volume changes](#a-popup-when-the-volume-changes)
- [Notifications](#notifications)
- [A power menu](#a-power-menu)
- [A window that asks for passwords](#a-window-that-asks-for-passwords)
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
      items = function() return workspaces.on(monitor.name) end,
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
      return "Volume " .. math.floor(audio.output.percent or 0) .. "%"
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
      return "Battery " .. math.floor(battery.percent or 0) .. "%" .. sign
    end,
  }
end

ui.bar {
  height = 36, background = "#1e1e2e", color = "#cdd6f4", padding = { x = 8 },
  content = function(monitor)
    return ui.row {
      ui.row { grow = 1, basis = 0, workspace_buttons(monitor) },
      ui.text { function() return time.format("%H:%M") end, weight = 700 },
      ui.row { grow = 1, basis = 0, gap = 8, justify = "end", volume(), battery_level() },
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

## A popup when the volume changes

It appears at the bottom of the screen, ignores the mouse, and goes away after two seconds.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local audio = require("minnow.audio")

local popup = ui.panel {
  id = "volume", position = "bottom", margin = 60, layer = "overlay", click_through = true,
  background = "#1e1e2ee0", color = "#cdd6f4", radius = 99, padding = { x = 20, y = 12 },
  transition = 0.2, enter = { opacity = 0 }, leave = { opacity = 0 },
  content = function()
    return ui.row {
      gap = 12,
      ui.icon { name = "audio-volume-high-symbolic", size = 20 },
      ui.progress {
        width = 200, thickness = 6, fill_color = "#89b4fa", track_color = "#ffffff20",
        value = function() return audio.output.muted and 0 or audio.output.percent or 0 end,
      },
    }
  end,
}

local hide = minnow.after(2, function() popup:close() end)

minnow.watch(
  function() return tostring(audio.output.percent) .. tostring(audio.output.muted) end,
  function()
    popup:open()
    hide:restart()
  end
)
```

## Notifications

Popups in a corner, with everything that programs send: pictures, progress, links, buttons and answers. They stay while the pointer is on them. `minnowctl quiet` turns "do not disturb" on and off.

Where they are, how they look and how long they stay is in the table at the top.

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local process = require("minnow.process")
local notifications = require("minnow.notifications")

local look = {
  position = "top_right", margin = 12, width = 380, gap = 8,
  most = 5, -- popups at once, the others wait
  background = "#1e1e2ef0", color = "#cdd6f4", link = "#89b4fa",
  border = { low = "#45475a", normal = "#89b4fa", critical = "#f38ba8" },
  padding = 12, radius = 12, icon_size = 40,
  title_size = 14, text_size = 13, small_size = 11, body_lines = 6,
  time = "%H:%M", close = "×",
}

-- Seconds, if a program does not ask for a time of its own.
notifications.timeout = 6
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
        items = function() return { table.unpack(notifications.popups, 1, look.most) } end,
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

## A window that asks for passwords

Programs that need more rights, for example to install updates, ask for your password here. The config never sees it: `on_submit` gets a value that it can only pass on. If another program such as polkit-gnome does this already, the window stays closed until that program ends.

```lua
local ui = require("minnow.ui")
local admin = require("minnow.admin")

local function text(prompt)
  if prompt.checking then return "Checking…" end
  if prompt.info ~= "" then return prompt.info end
  if prompt.problem == "rejected" then return "That was not right. Try again." end
  if prompt.problem == "failed" then return "The password could not be checked." end
  return ""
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
    ui.text { prompt.message, size = 15, weight = 700, wrap = true },
    ui.text { prompt.command ~= "" and prompt.command or prompt.program, opacity = 0.6, wrap = true },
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
      placeholder = function() return prompt.question or "Password" end,
      on_submit = function(password) prompt:answer(password) end,
    },
    ui.text { function() return text(prompt) end, color = "#f9e2af", wrap = true },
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
      ui.text { function() return "CPU " .. math.floor(system.cpu_percent or 0) .. "%" end },
      ui.text { function() return "Memory " .. math.floor(system.memory_percent) .. "%" end },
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
