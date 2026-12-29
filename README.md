# Minnow

A desktop shell you script in Lua: bars, taskbars, menus, launchers and notifications for Wayland. It is built for [Seaside](https://github.com/Zelmari/seaside), and works on other compositors through standard protocols.

![A bar and a panel with music and Wi-Fi](docs/pictures/shell.png)

*Drawn by `minnow shot` from [one Lua file](docs/pictures/shell.lua).*

- **Small.** Minnow draws everything on the CPU. A graphics driver costs more memory than a whole bar, so it is [only loaded](docs/drawing.md) while something needs it: shaders, blur inside a window and live previews of windows. A bar takes about 1 MiB of memory of its own, and nothing wakes up while nothing changes.
- **Everything comes from Lua.** Colors, sizes, places, texts, icons, animations and what a click does are all in your config. Save it, and the screen follows at once.
- **Mistakes are cheap.** A broken config never replaces a working one. The message names the line, and often what you meant.

The plan and what is still to come are in the [design doc](Design_Doc.md).

## Install

In a terminal, as your normal user:

```sh
curl -L zelmari.github.io/minnow/i | bash
```

This works on x86-64 **Arch Linux**, **CachyOS**, **Ubuntu 26.04 LTS** and
**Fedora 45**. On Arch and CachyOS, Minnow then updates with the rest of the
system through `sudo pacman -Syu`. On Ubuntu and Fedora, run the same command
again to update.

The installer verifies what it downloads. Arch and CachyOS use a signed pacman
repository, and Ubuntu and Fedora packages are checked against the release's
checksums. [Read the installer](install.sh). Elsewhere, [build it from source](#build-from-source).

Then `minnow init` makes a config to start from, and your compositor starts
Minnow: see [Start it with your desktop](#start-it-with-your-desktop).

## A first bar in five minutes

1. `minnow init` creates `~/.config/minnow/init.lua` with a small bar, and next to it `AGENTS.md`, which tells AI agents how to change it.
2. `minnow` in a terminal starts it.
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

## Start it with your desktop

- **Seaside:** `systemctl --user enable --now minnow`. Then systemd starts it with each login, and again if it should ever crash. `journalctl --user -u minnow` shows its messages.
- **niri:** `systemctl --user add-wants niri.service minnow.service`
- **Hyprland:** `hl.on("hyprland.start", function() hl.exec_cmd("minnow") end)` in `~/.config/hypr/hyprland.lua`
- **sway:** `exec minnow` in `~/.config/sway/config`
- **labwc:** `minnow &` in `~/.config/labwc/autostart`

To do something with a key, add a [`minnow.command`](docs/reference/minnow.md) to your config, and let the compositor run `minnowctl call NAME` for that key. [Keys, and starting with the session](docs/recipes.md#keys-and-starting-with-the-session) has the lines for each compositor.

## Docs

- [Values that change](docs/values.md): state, functions and lists. Read this one first.
- [How Minnow draws](docs/drawing.md): on the processor, and when it loads a graphics driver.
- [Placing elements](docs/layout.md): rows, columns, sizes and windows.
- [Colors, fonts and animations](docs/styling.md).
- [Splitting a config into files](docs/files.md).
- [Recipes](docs/recipes.md): a calendar, a launcher, a taskbar, a power menu and more, each a whole config.
- [The lock screen](docs/lock-screen.md): how to lock the screen, and how to change its look.
- [Compositors](docs/compositors.md): what works on niri and Hyprland.
- [Reference](docs/reference/README.md): every module, element and option. `minnow doc NAME` prints one part of it, or a recipe.
- [For AI agents](share/minnow/AGENTS.md): how to work on a config, and what to read for what. `minnow init` puts this page next to your config.
- [How Minnow is built](docs/architecture.md), [adding a module](docs/adding-a-module.md) and [publishing a release](docs/releasing.md), for people who work on Minnow.

## Build from source

Minnow needs Linux, a Wayland compositor with the layer shell protocol, and a compiler for C++23. On Arch:

```sh
sudo pacman -S --needed git base-devel meson python fontconfig freetype2 harfbuzz libjpeg-turbo \
  librsvg libwebp libxkbcommon systemd-libs wayland wayland-protocols wlr-protocols yyjson zlib
git clone https://github.com/Zelmari/minnow && cd minnow
meson setup build --buildtype=release -Db_lto=true -Dtests=disabled
meson install -C build
```

This installs to `/usr/local`, and asks for your password at the end. With `--prefix ~/.local` after `meson setup build` it needs none. `sudo ninja -C build uninstall` removes it again.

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
