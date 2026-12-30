# How Minnow draws

**The processor draws, not the graphics card.** Bars, menus, text, icons, shadows, round corners and animations need no graphics driver. A driver costs more memory than a whole bar, so Minnow loads it only while one of these is on the screen:

| What | How to get it | Example config |
| --- | --- | --- |
| A shader | [`ui.shader`](reference/ui.md) | [A shader behind the clock](example-configs.md#a-shader-behind-the-clock) |
| Blur inside a window | `blur` of any element, also in `ui.defaults` | [Frosted glass](example-configs.md#frosted-glass) |
| What another window shows | `window.live_picture` as the `source` of `ui.image` | [Previews of all windows](example-configs.md#previews-of-all-windows) |

Still pictures of windows need no driver either: `window.picture` is drawn by the processor, see [below](#still-pictures-of-windows).

Blur *behind* a window, such as a bar that is not quite opaque, needs none of this: `blur = true` of the window asks the compositor for it.

Only the window with such an element is drawn by the graphics card. When the last one is gone, the processor draws that window again, and half a minute later the driver is unloaded.

## What it costs

Measured on a Radeon 8060S, before this part was merged. Another card or driver has other numbers.

| | Memory of Minnow's own | Threads |
| --- | --- | --- |
| Never needed | 0.3 MiB in the test program | 1 |
| Loaded for the first time | 32 MiB | 12 to 13 |
| Loaded again later | 19 to 20 MiB | 12 to 13 |
| Unloaded | 4 MiB, 7 to 9 MiB after many times | 1 |

- Loading takes 74 to 92 ms the first time and 25 to 46 ms later. Everything waits for that.
- A config that never needs the driver costs 8 to 16 KiB more memory than before Minnow knew about the graphics card, and no time at the start. The program file is 108 KiB larger.
- A shader that does not move causes no frames and wakes nothing up, and the same is true for blur and for a window that stays the same.
- A shader that uses `time` is drawn again and again. `frame_rate = 15` saves most of that. It rests while nobody can see it: hidden, scrolled away, or with an `opacity` of 0.
- After five seconds without a change, Minnow lets go of the driver and the picture stays on the screen. If something changes each minute, the driver would be loaded each minute, so it stays longer each time, up to an hour.

With the software renderer of Mesa, which the tests use instead of a card, the driver takes about 40 MiB and a thread for each processor core while it is loaded. After it is unloaded, about 6 MiB stay, and no more after it was loaded again many times. A shader that uses `time` took 3.4 seconds of processor time a minute there, and 0.85 seconds with `frame_rate = 15`.

## Which line needs it

`minnow check` lists every place that needs the driver, also in windows that are closed:

```
Minnow loads the graphics driver while one of these is shown:
    init.lua:12: a shader
    menu.lua:40: blur inside a window
```

`minnowctl status` says what is true now:

```
Graphics driver: loaded for a shader (init.lua:12)
```

## Without a graphics card

A driver that draws with the processor, as in most virtual machines, counts as none. The config goes on without it. An element that needs the card takes the options in its `fallback`, and Minnow writes one message into its log:

```lua
ui.box {
  blur = 12, background = "#ffffff30",
  fallback = { background = "#303446" }, -- without blur, text needs a background that is opaque
}
```

`fallback` counts if there is no driver, if it fails, if the compositor cannot show other windows, if such a window is larger than 8192 pixels on a side, if a shader has a mistake, and if the config forbids the card. It also counts in pictures of `minnow shot` and on the [lock screen](lock-screen.md), which never load a driver.

After a reset of the graphics card, Minnow draws everything again. After three resets it goes on without the card until you change the config.

## Forbid it, or change how it is used

```lua
ui.defaults { gpu = { enabled = false } }
```

| Entry of `gpu` | What it does |
| --- | --- |
| `enabled` | `false`: the driver is never loaded, and `fallback` counts |
| `unload_after` | Seconds from the last use until the driver is unloaded |
| `unload_after_at_most` | The same when it is needed again soon each time |
| `rest_after` | Seconds without a change until a window lets go of the driver |
| `resets` | After so many resets of the card, Minnow does not use it any more |
| `texture_memory` | The most graphics memory for letters and pictures, in MiB |
| `shader_size` | The most words and signs in a shader, once its macros and functions are where they are used. Everything waits while the driver compiles one |

What they are if you say nothing is in [the list of defaults](styling.md#what-minnow-does-if-you-say-nothing). Limits for memory and shaders count from the next time the driver is loaded.

## Still pictures of windows

`window.picture` shows what a window looked like when the element appeared. It suits window switchers and taskbars, where a picture that is a few seconds old is good enough:

```lua
local ui = require("minnow.ui")
local windows = require("minnow.windows")

ui.panel {
  id = "windows",
  content = function()
    return ui.row {
      ui.each {
        items = function() return windows.all end,
        key = "id",
        function(window)
          return ui.image {
            source = function() return window.picture or "" end,
            width = 224, height = 126,
            refresh_every = 5, -- a new one every 5 seconds while it is on the screen
            fallback = { source = "icon:firefox" }, -- if the window gives no picture
          }
        end,
      },
    }
  end,
}
```

- **Nothing runs while nothing is shown.** Minnow asks the compositor for a picture, in ARGB, ABGR, XRGB or XBGR with 8 bits a channel, when an element appears, and again after `refresh_every` seconds, but only if the last one was drawn. Behind the lock screen, on a monitor that is off or in a list that is scrolled away, no new picture is taken. `window:take_picture()` asks for one at once.
- **A picture is as small as the element.** The compositor gives the whole window, which Minnow makes small at once and then lets go. Elements that show the same window in the same size share one picture.
- **The whole window counts until it is small.** A window on a 4K monitor is about 32 MiB while its picture is taken. Minnow takes several at the same time only while all of them and the small pictures together fit into `memory`. One is always allowed, so a single large window costs `memory` plus that window, for a moment.
- **`fallback` counts** if the compositor cannot take pictures, refuses a window, does not answer within `patience` seconds, if the window is turned, wider or higher than 8192 pixels like for live pictures, or larger than 64 MiB, or if the pictures would need more than `memory`. If an earlier picture of the window exists, it stays instead. The log says why, once until the window gives a picture again, for example `No picture of window 7f3a. It did not answer within 'patience' of window_pictures`. A window that closed is no problem and is not logged.
- **Never on the lock screen** and never in `minnow shot`: there, only `fallback` is shown.

| Entry of `window_pictures` in `ui.defaults` | What it does |
| --- | --- |
| `memory` | The most for all pictures together, in MiB, including the windows that are being taken |
| `at_once` | How many windows are asked at the same time |
| `patience` | Seconds until a window that does not answer has no picture |

Measured with Sway 1.12 without a screen, in a release build:

| | Memory of Minnow's own |
| --- | --- |
| 30 windows of 1920 by 1053 pixels, each shown in 224 by 126 | 2.7 MiB more than the same panel without pictures |
| After the panel closed | 84 KiB more than before it opened |
| Whole windows mapped at the same time, 30 of 1920 by 1053 | 27 MiB at most, three at once |
| The same with four windows of 3840 by 2133 | 32 MiB at most, one at a time. With `memory = 1000`, 96 MiB |

While the panel is closed, Minnow does nothing for its pictures: two wakeups in ten seconds, as without them.

## Good to know

- **Blur sees what is drawn before it in the same window.** Inside an element with `opacity` below 1, it only sees what that element has drawn.
- **A shader that never ends stops the whole graphics card** until the driver resets it, and every program feels that. Do not write loops without a fixed end.
