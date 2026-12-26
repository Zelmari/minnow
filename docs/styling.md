# Colors, fonts and animations

All looks are options of the elements. There is no CSS file.

## Colors

`"#rrggbb"`, or `"#rrggbbaa"` where `aa` is how opaque it is, from `00` to `ff`. Names such as `"red"` do not work.

```lua
ui.box { width = 100, height = 40, background = "#89b4fa" }
```

A list of colors is a gradient:

```lua
ui.box { width = 100, height = 40, radius = 8, background = { "#89b4fa", "#cba6f7", angle = 90 } }
```

## Corners, borders and shadows

```lua
ui.column {
  padding = 16, radius = 12, background = "#1e1e2e",
  border_width = 1, border_color = "#ffffff20",
  shadow = { y = 4, blur = 16, color = "#00000080" },
  ui.text { "A card" },
}
```

## Set text options once

`color`, `font`, `size`, `weight` and the other options in [Text](reference/ui.md#text) also count for everything inside. Set them on the window, and change them where you need something else:

```lua
ui.bar {
  height = 32, background = "#1e1e2e", color = "#cdd6f4", font = "Inter, sans-serif", size = 13,
  content = function()
    return ui.row {
      gap = 12, align = "center",
      ui.text { "Everything has the color of the bar" },
      ui.text { "except this", color = "#f38ba8" },
    }
  end,
}
```

## Share styles

A style is a plain table. Give it to `style`, and add or change options next to it:

```lua
local pill = { padding = { x = 10, y = 4 }, radius = 99, background = "#313244" }
local loud = { background = "#f38ba8", color = "#11111b" }

ui.bar {
  content = function()
    return ui.row {
      gap = 8,
      ui.text { style = pill, "normal" },
      ui.text { style = pill, weight = 700, "bold" },
      ui.text { style = { pill, loud }, "both, and the last one wins" },
    }
  end,
}
```

## Hover, pressed, focused and disabled

These options are tables with what is different in that state:

```lua
ui.button {
  "Save", padding = { x = 12, y = 6 }, radius = 6, background = "#313244",
  hover = { background = "#45475a" },
  pressed = { background = "#585b70" },
  focused = { border_width = 1, border_color = "#89b4fa" },
  disabled = { opacity = 0.5 },
  transition = 0.15,
  on_click = function() print("saved") end,
}
```

## Animations

`transition` is how long changes take, in seconds. It works for every change of a size, color or number, whatever caused it:

```lua
local state = minnow.state { wide = false }

ui.panel {
  open = true,
  content = function()
    return ui.button {
      "Click me",
      width = function() return state.wide and 240 or 120 end,
      background = "#313244",
      transition = { width = { duration = 0.3, easing = "ease_out" }, background = 0.1 },
      on_click = function() state.wide = not state.wide end,
    }
  end,
}
```

`enter` is where an element starts when it appears, and `leave` where it goes before it disappears. On a window they count for the whole window:

```lua
local menu = ui.panel {
  position = "top_right", margin = 8, padding = 16, radius = 12, background = "#1e1e2e",
  transition = 0.2,
  enter = { opacity = 0, translate_y = -12 },
  leave = { opacity = 0 },
  content = function() return ui.text { "Hello" } end,
}

minnow.command("menu", function() menu:toggle() end)
```

`opacity`, `translate_x`, `translate_y` and colors are cheap to animate. Sizes move everything around them, which costs more.

## Themes that can be changed

Put the colors into a state, and read them in functions. Then changing one value changes the whole shell:

```lua
local dark = { back = "#1e1e2e", text = "#cdd6f4", accent = "#89b4fa" }
local light = { back = "#eff1f5", text = "#4c4f69", accent = "#1e66f5" }
local theme = minnow.state { colors = dark }

ui.bar {
  height = 32, transition = 0.3,
  background = function() return theme.colors.back end,
  color = function() return theme.colors.text end,
  content = function()
    return ui.button {
      "Change the theme",
      on_click = function() theme.colors = theme.colors.back == dark.back and light or dark end,
    }
  end,
}
```

If your colors never change, a plain table is simpler and does the same without functions.

## The graphics card

Minnow draws bars, menus and popups on the CPU. It loads the graphics driver only when something on screen needs it, and `minnow check` tells you which line of your config caused that.
