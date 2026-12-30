# Minnow

A desktop shell you script in Lua: bars, taskbars, menus, launchers and
notifications for Wayland. It is built for
[Seaside](https://github.com/Zelmari/seaside), and works on other compositors
through standard protocols.

![A bar with a calendar and a notification, next to its Lua code and a mistake that minnow check found](docs/pictures/hero.png)

- **Small.** Minnow draws everything on the CPU. A bar takes about 1 MiB of
  memory of its own, and nothing wakes up while nothing changes.
- **Everything comes from Lua.** Colors, sizes, places, texts, icons,
  animations and what a click does are all in your config.
- **Mistakes are cheap.** A broken config never replaces a working one. The
  message names the line, and often what you meant.

## Install

In a terminal, as your normal user:

```sh
curl -L zelmari.github.io/minnow/i | bash
```

This works on x86-64 **Arch Linux**, **CachyOS**, **Ubuntu 26.04 LTS** and
**Fedora 45**. On Arch and CachyOS, Minnow then updates with the rest of the
system through `sudo pacman -Syu`. On Ubuntu and Fedora, run the same command
again to update.

![The installer finishing on Arch Linux](docs/pictures/install.png)

Then make an empty config to start from, and let your compositor start Minnow. On
Seaside:

```sh
minnow init
systemctl --user enable --now minnow
```

The installer verifies what it downloads. Arch and CachyOS use a signed pacman
repository, and Ubuntu and Fedora packages are checked against the release's
checksums. [Read the installer](install.sh) ·
[Other compositors](#start-it-with-your-desktop) ·
[Build it from source](#build-from-source)

## Features

**Save, and the screen follows.** Minnow reloads your config the moment you
save it. A mistake shows a message and keeps the last working config on the
screen, until you fix it.

![Changing a color in the theme, then a typo that Minnow points out, then undoing it](docs/pictures/reload.gif)

**An app launcher.** Type to search your apps, choose with the arrow keys and
press Enter. Any key of your compositor can open it.

![Opening the launcher with Super+Space, searching and starting the calculator](docs/pictures/launcher.gif)

**Notifications.** Popups with icons, progress, buttons and replies. They stay
while the pointer is on them.

![Notifications arriving, a progress bar filling up, and a critical one staying](docs/pictures/notifications.gif)

**Menus that cover the screen.** This power menu asks before it restarts,
turns off or logs out.

![Opening the power menu from the bar, choosing Restart, then cancelling](docs/pictures/power.gif)

Each of these is an [example config](docs/example-configs.md): a whole config to
copy and change. The desktop in these pictures is
[one folder of Lua](docs/pictures/desktop/), made from the example configs.

**And also:**

- Workspaces, a taskbar, a dock and previews of all windows, on every monitor.
- Volume, brightness, battery, Wi-Fi, Bluetooth, music players and the tray.
- A lock screen, `minnow-lock`, and a window that asks for admin passwords.
- Clipboard history, a calendar, timers and the output of any program.
- Animations, gradients, shadows, shaders and frosted glass. Minnow only
  [loads a graphics driver](docs/drawing.md) while something needs it.
- `minnow check` finds mistakes without showing the config, and
  `minnow shot` draws a config into a picture with sample values.
- `minnowctl` to call your config's commands from keys and scripts.
- `minnow init` puts [a page for AI agents](share/minnow/AGENTS.md) next to
  your config, so they can change it for you.

![A bar and a panel with music and Wi-Fi](docs/pictures/shell.png)

*Drawn by `minnow shot` from [one Lua file](docs/pictures/shell.lua).*

## A first bar in five minutes

1. `minnow init` creates `~/.config/minnow/init.lua`. It is empty, so Minnow
   shows nothing yet.
2. `minnow` in a terminal starts it.
3. Open `init.lua` in an editor and put this in it:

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

Save it, and the new bar appears. Click the clock to see the seconds.

- `ui.bar` is a window, and its `content` function returns what is in it, for
  each monitor.
- `ui.row`, `ui.text` and `ui.button` are elements. Entries with a name are
  options, and entries without a name are what is inside.
- **A function instead of a value stays up to date.** Minnow runs it again when
  something it read has changed: the time, or `state.seconds`.

4. Did you make a mistake? `minnow check` tries the config without showing it:

<!-- wrong -->
```lua
ui.text { "Hello", colour = "#ffffff" }
```

```
init.lua:1:20: error: Unknown option 'colour' for ui.text. Did you mean 'color'?
```

## Start it with your desktop

| Compositor | How |
|---|---|
| Seaside | `systemctl --user enable --now minnow` |
| niri | `systemctl --user add-wants niri.service minnow.service` |
| Hyprland | `hl.on("hyprland.start", function() hl.exec_cmd("minnow") end)` in `~/.config/hypr/hyprland.lua` |
| sway | `exec minnow` in `~/.config/sway/config` |
| labwc | `minnow &` in `~/.config/labwc/autostart` |

With systemd, `journalctl --user -u minnow` shows its messages, and it starts
again if it should ever crash. To do something with a key, add a
[`minnow.command`](docs/reference/minnow.md) to your config, and let the
compositor run `minnowctl call NAME` for that key.
[Keys for each compositor](docs/example-configs.md#keys-and-starting-with-the-session)

## Docs

- [Values that change](docs/values.md): state, functions and lists. Read this
  one first.
- [Example configs](docs/example-configs.md): a calendar, a launcher, a taskbar, a
  power menu and more, each a whole config.
- [Placing elements](docs/layout.md), [colors, fonts and animations](docs/styling.md),
  and [splitting a config into files](docs/files.md).
- [How Minnow draws](docs/drawing.md): on the processor, and when it loads a
  graphics driver.
- [The lock screen](docs/lock-screen.md) and [compositors](docs/compositors.md).
- [Reference](docs/reference/README.md): every module, element and option.
  `minnow doc NAME` prints one part of it, or an example config.
- [For AI agents](share/minnow/AGENTS.md): how to work on a config.
- [How Minnow is built](docs/architecture.md), [adding a module](docs/adding-a-module.md)
  and [publishing a release](docs/releasing.md), for people who work on Minnow.
- [The design doc](Design_Doc.md): the plan, and what is still to come.

## Build from source

Minnow needs Linux, a Wayland compositor with the layer shell protocol, and a
compiler for C++23. On Arch:

```sh
sudo pacman -S --needed git base-devel meson python fontconfig freetype2 harfbuzz libjpeg-turbo \
  librsvg libwebp libxkbcommon systemd-libs wayland wayland-protocols wlr-protocols yyjson zlib
git clone https://github.com/Zelmari/minnow && cd minnow
meson setup build --buildtype=release -Db_lto=true -Dtests=disabled
meson install -C build
```

This installs to `/usr/local`, and asks for your password at the end. With
`--prefix ~/.local` after `meson setup build` it needs none.
`sudo ninja -C build uninstall` removes it again.

To work on Minnow, build with the tests:

```sh
meson setup build
meson compile -C build
meson test -C build
tools/check-code --since main
```

`tools/measure` reports the memory and wakeups of a program. The accepted
numbers are in `tests/budget/budget.json`, and count for release builds:

```sh
meson setup build-release --buildtype=release -Db_lto=true
meson test -C build-release --suite budget
```

## License

Minnow is licensed under the [MIT License](LICENSE).
