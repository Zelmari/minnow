# Writing a Minnow config

Minnow is a desktop shell for Wayland: bars, menus, launchers, notifications and widgets. It runs `~/.config/minnow/init.lua`, which is written in Lua 5.5. This page is for people and AI agents who write or change that config.

## How to work

1. **Look names up, never guess them.** `minnow doc` prints the whole reference, which you can read in one go. `minnow doc ui.text` or `minnow doc battery` prints one part.
2. **Change the config.** `init.lua` may load other files of its folder: `require("theme")` loads `theme.lua`.
3. **Run `minnow check`.** It runs the config with sample values and without a window, and lists every mistake with its file, line and a suggestion. Go on until it finds nothing. `minnow check --json` is for tools.
4. **Look at it.** `minnow shot picture.png` draws the open windows into a file, also without a desktop. `--window ID` draws one that is closed, such as a popup, and `--scale 2` shows more detail.

Minnow notices changed files and reloads by itself. If the new config has a mistake, the old one keeps running.

<!-- guide -->
Minnow draws bars, menus and popups on the CPU. It loads the graphics driver only when something on screen needs it, and `minnow check` tells you which line of your config caused that.

**The config decides everything.** Colors, sizes, places, times and formats are never fixed in Minnow. Every element takes them as options, and `ui.defaults { text = { size = 14 }, button = { radius = 6 } }` changes what Minnow does if an option is missing.

## How a config works

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local time = require("minnow.time")

local state = minnow.state { clicks = 0 }

ui.bar {
  position = "top", height = 32, background = "#181820e6", color = "#e0e0e8",
  content = function(monitor)
    return ui.row {
      padding = { 0, 12 }, gap = 8,
      ui.button {
        function() return "Clicked " .. state.clicks .. " times" end,
        padding = { 2, 8 }, radius = 6, hover = { background = "#ffffff20" },
        on_click = function() state.clicks = state.clicks + 1 end,
      },
      ui.spacer(),
      ui.text { function() return time.format("%a %d %b  %H:%M") end, weight = 700 },
    }
  end,
}
```

- **A window** is `ui.bar`, `ui.panel`, `ui.popup` or `ui.window`. Its `content` is a function that returns one element. It runs once for each monitor.
- **An element** is made with one table. Entries with a name are options. Entries without a name are what is inside, in order. `nil` and `false` are skipped, so `condition and ui.text { "x" }` works.
- **What changes is a function.** `ui.text { time.format("%H:%M") }` shows the time once and `ui.text { function() return time.format("%H:%M") end }` keeps it up to date. Every option works like this, except handlers: `visible = function() return battery.available end`. Minnow runs the function again when something it read has changed.
- **Your own values** that change belong in `minnow.state { ... }`. A plain local variable does not update anything on screen.
- **Lists** are `ui.each { items = function() return list end, key = "id", function(item) return ui.text { ... } end }`. A `for` loop builds a list only once.
- **Handlers** start with `on_`. They may change state, call functions and open windows. Functions for other options may only read.
- **Popups:** `local menu = ui.popup { ... }`, then `on_click = function() menu:toggle() end`. It appears at the element that was clicked.
- **Shared styles** are plain tables: `local card = { radius = 8, padding = 12 }`, then `ui.column { style = card, ... }`.

## Rules

- Declare every variable with `local`. Reading or setting a name that does not exist is an error.
- Fields use a dot and functions of objects a colon: `battery.percent`, `window:focus()`.
- Sizes are logical pixels, times are seconds, and levels such as volume are `percent` from 0 to 100. Colors are `"#rrggbb"` or `"#rrggbbaa"`. Color names such as `"red"` do not work.
- Things that may be missing have `available`, or are `nil`. Check that before you use them: `battery.available and battery.percent .. "%" or ""`.
- Use the modules instead of running programs again and again. They update by themselves and cost nothing while nobody looks.
- `os.execute`, `io.popen` and C modules do not exist. `os.date()` does not update, so use `minnow.time`.
- To read or write files, prefer `minnow.files` to `io.open`: what you show updates, and a network drive that is gone cannot hold up Minnow.
- A file that is loaded with `require` returns a table, like any Lua module.
<!-- /guide -->

## Modules

<!-- modules -->
- `minnow`: Values that update what is shown, timers, and control over Minnow itself.
- `minnow.ui`: Windows, and the elements inside them.
- `minnow.apps`: Installed apps: search them and start them.
- `minnow.audio`: The volume of speakers, microphones and programs.
- `minnow.battery`: The battery of this computer, and those of mice, headsets and other devices.
- `minnow.bluetooth`: The Bluetooth radio and the devices that are paired with it.
- `minnow.brightness`: The brightness of built-in monitors and of keyboards.
- `minnow.clipboard`: What was copied: text and pictures, with a history.
- `minnow.files`: Read, write and watch files.
- `minnow.media`: What music and video players are playing, and buttons to control them.
- `minnow.network`: The connection in use, Wi-Fi networks, VPNs and airplane mode.
- `minnow.notifications`: Receives notifications from programs, for you to show.
- `minnow.power`: Suspend, restart, turn off, and how the computer trades speed for power.
- `minnow.process`: Run programs, read what they print, and start others that stay.
- `minnow.settings`: Values that your config remembers after a restart.
- `minnow.system`: How busy the computer is: processor, memory, disks, network and temperatures.
- `minnow.time`: The time and date, updated by one clock for the whole shell.
- `minnow.tray`: Icons that running programs put into the bar, and their menus.
- `minnow.windows`: The open windows of all apps, the same on every compositor.
- `minnow.workspaces`: The workspaces of the compositor, the same on every compositor.
<!-- /modules -->
