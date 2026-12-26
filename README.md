# Minnow

A desktop shell you script in Lua: bars, taskbars, menus, launchers and notifications for Wayland. It is built for [Seaside](https://github.com/Zelmari/seaside), and works on other compositors through standard protocols.

Minnow draws bars, menus and popups on the CPU. It loads the graphics driver only when something on screen needs it, and `minnow check` tells you which line of your config caused that.

**Minnow is not ready to use yet.** The plan and its progress are in the [design doc](Design_Doc.md).

## A first bar in five minutes

1. `minnow init` creates `~/.config/minnow/init.lua` with a small bar, and next to it `AGENTS.md`, which tells AI agents how to change it.
2. `minnow` starts it.
3. Open `init.lua` in an editor and replace it with this:

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")
local time = require("minnow.time")

local state = minnow.state { seconds = false }

ui.bar {
  position = "top", height = 32, padding = { x = 12 },
  background = "#1e1e2e", color = "#cdd6f4",
  content = function(monitor)
    return ui.row {
      align = "center",
      ui.text { "Hello from " .. monitor.name },
      ui.spacer(),
      ui.button {
        function() return time.format(state.seconds and "%H:%M:%S" or "%H:%M") end,
        padding = { x = 8, y = 4 }, radius = 6,
        hover = { background = "#ffffff20" },
        on_click = function() state.seconds = not state.seconds end,
      },
    }
  end,
}
```

Minnow notices that you saved the file and shows the new bar. Click the clock to see the seconds.

- `ui.bar` is a window, and its `content` function returns what is in it, for each monitor.
- `ui.row`, `ui.text` and `ui.button` are elements. Entries with a name are options, and entries without a name are what is inside.
- **A function instead of a value stays up to date.** Minnow runs it again when something it read has changed: the time, or `state.seconds`.

4. Did you make a mistake? `minnow check` tries the config without showing it, and says what you may have meant:

<!-- wrong -->
```lua
ui.text { "Hello", colour = "#ffffff" }
```

```
init.lua:1:20: error: Unknown option 'colour' for ui.text. Did you mean 'color'?
```

## Docs

- [Values that change](docs/values.md): state, functions and lists. Read this one first.
- [Placing elements](docs/layout.md): rows, columns, sizes and windows.
- [Colors, fonts and animations](docs/styling.md).
- [Splitting a config into files](docs/files.md).
- [Recipes](docs/recipes.md): a calendar, a launcher, a taskbar, a power menu and more, each a whole config.
- [The lock screen](docs/lock-screen.md): how to lock the screen, and how to change its look.
- [Reference](docs/reference/README.md): every module, element and option. `minnow doc NAME` prints one part of it.
- [For AI agents](share/minnow/AGENTS.md): how to work on a config, with the [whole reference in one file](share/minnow/reference.md).
- [How Minnow is built](docs/architecture.md) and [adding a module](docs/adding-a-module.md), for people who work on Minnow.

## Build and test

```sh
meson setup build
meson compile -C build
meson test -C build
tools/check-code --since main
```

`tools/measure` reports the memory and wakeups of a program. The accepted numbers are in `tests/budget/budget.json`, and count for release builds:

```sh
meson setup build-release --buildtype=release -Db_lto=true
meson test -C build-release --suite budget
```
