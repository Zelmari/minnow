# The lock screen

`minnow-lock` locks the screen until you type your password. It is a program of its own: it works without Minnow's shell, and a mistake in your config or a crash cannot unlock anything.

```sh
minnow-lock                                         # returns when it is unlocked
minnow-lock --background                            # returns as soon as the desktop is hidden
minnow-lock --background && systemctl suspend       # so the desktop never shows after waking up
```

Your compositor must support `ext-session-lock-v1`. Seaside, sway, labwc, Hyprland and niri do.

| Key | What it does |
|---|---|
| Enter | Checks the password. Without one it starts a check that needs none, such as a fingerprint |
| Escape | Clears the password, or leaves a check that takes too long |
| Ctrl+U, Ctrl+Backspace | Clears the password |

You can go on typing while a password is being checked.

After a wrong password, PAM waits a moment, so that nobody can try many. Escape does not skip that: you can type at once, but the next check starts when the last one has ended, or after 8 seconds.

## From your config

Minnow never locks the screen by itself. Your `init.lua` says when:

```lua
local idle = require("minnow.idle")
local lock = require("minnow.lock")

lock.before_sleep = true
idle.watch { after = 300, on_idle = function() lock.lock() end }
```

- [minnow.lock](reference/lock.md) starts `minnow-lock` and tells whether the screen is locked.
- [minnow.idle](reference/idle.md) notices when nobody uses the computer.
- [An example config](example-configs.md#lock-the-screen-when-nobody-is-there) also dims the screen and turns the monitors off.

The lock screen does not need Minnow once it runs. It stays when Minnow ends, crashes or loads another config, and the next Minnow sees that the screen is locked. If another program such as `swaylock` has locked it, `lock.locked` is `false`, and `lock.lock()` fails with the problem `refused`.

## From another program

```sh
minnow-lock --ready-fd 3 3>&1    # writes an empty line once the desktop is hidden
minnow-lock --unlock-fd 3 3<pipe # unlocks when something can be read, without a password
```

Use `--unlock-fd` only if you know who can write there. With `minnow.lock`, that is nobody, unless your config sets `unlock_on_request`. Read [why it is off](reference/lock.md) before you do.

## What it looks like

Without a config you get a clock, the password, Caps Lock, the keyboard layout and messages. To change that, create `lock.lua` next to `init.lua`. Files that you load with `require`, such as a `theme.lua`, work in both.

```lua
-- lock.lua
local ui = require("minnow.ui")
local time = require("minnow.time")
local lock_screen = require("minnow.lock_screen")

ui.lock_screen {
  background = { from = "#1e1e2e", to = "#11111b", angle = 180 },
  color = "#cdd6f4", padding = 40, justify = "center", align = "center", gap = 24,
  content = function(monitor)
    return ui.column {
      align = "center", gap = 20,
      ui.text { size = 96, weight = 200, function() return time.format("%H:%M") end },
      ui.text { size = 18, function() return time.format("%A, %-d %B") end },
      ui.entry {
        width = 300, padding = { x = 16, y = 10 }, radius = 20, background = "#ffffff14",
        border_width = 1,
        border_color = function() return lock_screen.problem and "#f38ba8" or "#ffffff30" end,
        placeholder = function() return lock_screen.checking and "Checking…" or "Password" end,
      },
      ui.row {
        gap = 12,
        ui.text { "Caps Lock is on", color = "#f9e2af", visible = function() return lock_screen.caps_lock end },
        ui.text { function() return lock_screen.layout or "" end },
      },
      ui.text { color = "#f38ba8", function() return lock_screen.problem or "" end },
      ui.text { function() return lock_screen.message or "" end },
    }
  end,
}
```

Try it out before you lock the screen. The first command finds mistakes, the second draws a picture of it:

```sh
minnow check ~/.config/minnow/lock.lua
minnow shot --config ~/.config/minnow/lock.lua lock.png
```

If the file has a mistake, also one that only shows up later, Minnow goes back to the plain lock screen and you can still type. The same happens after 5 seconds if the file hangs, for example because it is on a network drive that is gone. The desktop is hidden before the file is read. The plain one uses nothing from your config and no defaults that you have changed, so it works when everything else is broken. If that one hangs too, because your home folder is on such a drive, the next one leaves out your own fonts and compose sequences. You can type again after about 12 seconds.

- [minnow.lock_screen](reference/lock_screen.md) lists everything it can show.
- `ui.entry` shows a dot for each letter. Your config never gets the password.
- The desktop is always hidden. Where your colors are see-through, there is black behind them.
- Nothing can be clicked, so buttons and handlers do nothing here.
- Only `minnow`, `minnow.ui`, `minnow.time` and `minnow.lock_screen` exist in this file.

## How passwords are checked

`minnow-auth` asks PAM, the part of Linux that also checks your login. The rules are in `/etc/pam.d/minnow-lock`, which says that everything is as for a normal login. Fingerprint readers and security keys work if they are set up there.

Two times are fixed, because they decide when you can type again, and a mistake in a config must not take that away:

- After 8 seconds without an answer, the lock screen says that the check takes long.
- After 2 minutes it stops the check, and you can try again. You can leave it earlier with Escape.

Everybody may start `minnow-auth` and `minnow-lock`, but only root may read the files (mode 0711). This keeps other programs of yours from looking into them and copying the password. If you make a package, keep these permissions. In a folder of your own, such as `~/.local`, the files belong to you, so there this protection is missing. PAM does not look there for its rules either, so the rules for a login on a console count, from `/etc/pam.d/login`.

`minnow-lock` does not lock the screen if `minnow-auth` is missing, or if fewer than 64 files may be open (`ulimit -n`), because nothing could unlock it again.

## If something goes wrong

If the lock screen crashes, the screen stays locked and a plain lock screen appears after a moment. If you ever see only a single color and no lock screen, switch to a console with Ctrl+Alt+F3, log in, and run this, with the name of your own Wayland display:

```sh
WAYLAND_DISPLAY=wayland-1 minnow-lock --background
```

If it says that the compositor did not lock the screen, the old lock screen is still there and hangs. End it with `pkill -KILL -x minnow-lock`, which unlocks nothing, and try again. Then go back to your session and type your password.
