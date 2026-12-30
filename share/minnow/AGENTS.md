# Writing a Minnow config

Minnow is a desktop shell for Wayland: bars, menus, launchers, notifications and widgets. It runs `~/.config/minnow/init.lua`, which is written in Lua 5.5. This page is for people and AI agents who write or change that config.

## How to work

1. **Read what you need, not everything.** This page is the start and the index. Then:
   - `minnow doc ui` lists all windows, elements and options by name. Read it before your first config.
   - `minnow doc ui.popup tray "Size and place"` explains modules, elements, groups of options or single names in full. Each part fits into one read.
   - `minnow doc "example configs"` lists whole configs to copy from, and `minnow doc "An app launcher"` prints one.
   - To search, use `grep` on `/usr/share/minnow/reference.md`. Don't read that file as a whole, it has more than 130 KB.
2. **Never guess a name.** Names from CSS, GTK or other shells often differ.
3. **Write the config.** `init.lua` may load other files of its folder: `require("theme")` loads `theme.lua`.
4. **Run `minnow check`** until it finds nothing. It runs the config with sample values and without a window, and lists mistakes with file, line and a suggestion. An error ends the function it is in, so run it again after you corrected one. `minnow check FILE` checks another config.
5. **Look at it.** `minnow shot picture.png` draws the open windows into a file, also without a desktop, and warns about missing icons. `--window ID` draws one that is closed, `--click ID` clicks on something first, `--click ID:TEXT` on a link or another part of its text, `--type TEXT` types, `--key enter` presses a key, `--right-click ID` and `--hover ID` do what they say, and `--samples FILE` shows other values, such as no battery or many networks. `minnow doc shot` explains them. Don't change your config only to see something.

Minnow notices changed files and reloads by itself. If the new config has a mistake, the old one keeps running.

<!-- guide -->
## How a config works

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local time = require("minnow.time")

local state = minnow.state { clicks = 0 }

local menu = ui.popup {
  id = "menu", background = "#202028", color = "#e0e0e8", radius = 8, padding = 12,
  content = function() return ui.text { function() return state.clicks .. " clicks" end } end,
}

ui.bar {
  position = "top", height = 32, background = "#181820e6", color = "#e0e0e8", padding = { x = 12 },
  content = function(monitor)
    return ui.row {
      gap = 8,
      ui.button {
        "Menu on " .. monitor.name,
        padding = { x = 8, y = 2 }, radius = 6, hover = { background = "#ffffff20" },
        on_click = function() state.clicks = state.clicks + 1 menu:toggle() end,
      },
      ui.spacer(),
      ui.text { function() return time.format("%a %d %b  %H:%M") end, weight = 700 },
    }
  end,
}
```

- **A window** is `ui.bar`, `ui.panel`, `ui.popup` or `ui.window`. Its `content` is a function that returns one element. It runs once for each monitor. Bars are open from the start, the others are closed until `open = true`, `:open()` or `:toggle()`.
- **An element** is made with one table. Entries with a name are options. Entries without a name are what is inside, in order. `nil` and `false` are skipped, so `condition and ui.text { "x" }` works.
- **What changes is a function.** `ui.text { function() return time.format("%H:%M") end }` stays up to date. Without the function, the whole `content` is made again for each new value, and what is read outside of `content` never changes. `minnow check` warns about both. Every option works like this, except handlers: `visible = function() return battery.available end`. Minnow runs the function again when something it read has changed.
- **Your own values** that change belong in `minnow.state { ... }`. A plain local variable does not update anything on screen.
- **Lists** are `ui.each { items = function() return list end, key = "id", function(item) return ui.text { ... } end }`. A `for` loop builds a list only once.
- **Handlers** start with `on_`. They may change state, call functions and open windows. Functions for other options may only read.
- **Shared styles** are plain tables: `local card = { radius = 8, padding = 12 }`, then `ui.column { style = card, ... }`.

**Nothing about looks is fixed.** Colors, sizes, places, times and formats are options, and `ui.defaults { text = { size = 14 }, button = { radius = 6 } }` changes what counts if an option is missing, also for tooltips, focus rings and scrollbars. `minnow doc styling` has a list of all these defaults, and `minnow doc "What Minnow does if you say nothing"` prints only that list.

## Popups, keys and monitors

- **A popup** appears at the element whose handler opens it. To open it from an event, timer or `minnow.command`, give it `attach_to`. The menu of a tray icon needs this: copy the example of `minnow doc tray`.
- **Typing** needs `autofocus = true` in the entry and a window with the keyboard. A popup with an entry has it if a click opened it. A `ui.panel`, and a popup that a command opens, need `keyboard = "always"`, and `"on_click"` is for something that stays on the desktop. `close_on_click_outside = true` makes a panel go away like a popup.
- **Keys of the desktop** belong to the compositor. Add `minnow.command("launcher", function() launcher:toggle() end)`, and let the compositor run `minnowctl call launcher`. `minnow doc "Keys, and starting with the session"` has the lines for each compositor.
- **Several monitors:** a bar is on all of them, and `monitor = "DP-1"` puts it on one. Sizes are logical pixels, so the scale of a monitor needs no work. An `id` that exists once for each monitor should contain `monitor.name`.
- **The CPU draws everything:** elements, shadows, gradients, pictures and animations. A graphics driver costs more memory than the whole bar, so it is loaded only while one of three things is shown: `ui.shader`, `blur = 12` of an element, or `window.live_picture` in `ui.image`. Use them only if the user wants such an effect, and always with a `fallback` for computers without a graphics card. `minnow check` lists the lines that load the driver, and `minnow shot` shows the `fallback`. `blur = true` on a window is done by the compositor and loads nothing. `minnow doc drawing` has the costs. For window switchers and taskbars, `window.picture` with `refresh_every` and `fallback = { source = "icon:" .. app.icon }` is drawn by the CPU and loads nothing.

## Rules

- Declare every variable with `local`. Reading or setting a name that does not exist is an error. A window that uses itself, as in `menu:close()`, needs `local menu` on a line before `menu = ui.popup { ... }`.
- Fields use a dot and functions of objects a colon: `battery.percent`, `window:focus()`.
- Times are seconds, and levels such as volume are `percent`, whole numbers from 0 to 100. Colors are `"#rrggbb"` or `"#rrggbbaa"`. Color names such as `"red"` do not work.
- A function that cannot do its work raises an error, which ends the handler and appears as a message. To go on, use `local ok, message = pcall(window.focus, window)`. Functions that take longer tell `on_done` instead.
- Windows, networks and other objects have `exists`, which is false once they are gone. You only need it for those you keep.
- An icon that the theme does not have stays empty. Name others to fall back to: `name = { app.icon, "application-x-executable" }`.
- Things that may be missing have `available`, or are `nil`. Check that before you use them: `(battery.percent or 0) .. "%"`.
- `string.format("%d", x)` fails if `x` has a fraction. Use `math.floor(x)`.
- Use the modules instead of running programs again and again. They update by themselves and cost nothing while nobody looks.
- `os.execute`, `io.popen` and C modules do not exist. For the current time use `minnow.time`, because `os.date()` and `os.time()` do not update. With a time of your own, such as `os.date("%H:%M", entry.time)`, they are fine.
- To read or write files, prefer `minnow.files` to `io.open`: what you show updates, and a network drive that is gone cannot hold up Minnow.
- A file that is loaded with `require` returns a table, like any Lua module.
<!-- /guide -->

## Modules

`minnow doc NAME` explains one, such as `minnow doc battery`.

<!-- modules -->
- `minnow`: Values that update what is shown, timers, and control over Minnow itself.
- `minnow.ui`: Windows, and the elements inside them.
- `minnow.admin`: Asks for a password when a program needs one, for example to install updates.
- `minnow.apps`: Installed apps: search them and start them.
- `minnow.audio`: The volume of speakers, microphones and programs.
- `minnow.battery`: The battery of this computer, and those of mice, headsets and other devices.
- `minnow.bluetooth`: The Bluetooth radio, its devices, and pairing with new ones.
- `minnow.brightness`: The brightness of built-in monitors and of keyboards.
- `minnow.clipboard`: What was copied: text and pictures, with a history.
- `minnow.files`: Read, write and watch files.
- `minnow.idle`: Do something when nobody uses the computer, and when somebody returns.
- `minnow.lock`: Lock the screen, and lock it before the computer sleeps.
- `minnow.lock_screen`: What the lock screen has to say. Only for `lock.lua`.
- `minnow.media`: What music and video players are playing, and buttons to control them.
- `minnow.monitors`: Turn the monitors off, and on again.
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

## More to read

- `minnow doc values`: state, lists, and showing something only sometimes.
- `minnow doc layout`: rows, columns, the middle of a bar, long texts, scrolling.
- `minnow doc drawing`: what loads the graphics driver, what that costs, and how to forbid it.
- `minnow doc styling`: colors, shared styles, defaults, animations, themes that change.
- `minnow doc "Splitting a config into files"`.
- `minnow doc "example configs"`: calendar, taskbar, launcher, volume popups, notifications, power menu, locking the screen when nobody is there, music, a bar that hides itself, a to-do list, and what the modules of Waybar are called here.
