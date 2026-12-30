# Colors, fonts and animations

**Your Lua decides everything.** Colors, sizes, places, times and formats are never fixed in Minnow. What it does if you say nothing is a default, and [`ui.defaults`](#change-the-defaults) changes each of them.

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

Bars, panels, popups and tooltips can have a shadow too. They get as much room around them as it needs. Clicks go through this room, and other windows do not leave place for it. A shadow at the edge of the monitor cannot be seen, so give the window a `margin` as well.

The room costs memory: on a monitor that is 1920 pixels wide, a bar with `blur = 20` needs 300 KiB more than without a shadow. Set the room yourself with `shadow_room` to save some of it. A shadow that needs more is cut off there. `shadow_room = 12` halves the cost of this bar, and `shadow_room = 0` turns it off together with the shadow. It takes sides like `margin` does:

```lua
ui.bar {
  height = 32, margin = { 8, 8, 0, 8 }, radius = 10, background = "#1e1e2e",
  shadow = { y = 2, blur = 10, color = "#00000080" },
  shadow_room = { x = 8, bottom = 12 },
  content = function() return ui.text { "Hello" } end,
}
```

If the shadow of a window changes, for example while the pointer is over it, its room grows as soon as a larger one appears. Nothing moves, and the reserved space stays the same. To have the room from the beginning, set `shadow_room` to what the largest shadow needs: one and a half times its `blur`, plus `spread`, `x` or `y` and 1.

## Set text options once

`color`, `font`, `size`, `weight` and the other options in [Text](reference/ui.md#text) also count for everything inside. Set them on the window, and change them where you need something else:

```lua
ui.bar {
  height = 32, background = "#1e1e2e", color = "#cdd6f4", font = "Inter, sans-serif", size = 13,
  content = function()
    return ui.row {
      gap = 12,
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

## Change the defaults

`ui.defaults` says what elements and windows are like if they do not say it themselves. It has one table for each kind of element or window, and `all` for every element:

```lua
ui.defaults {
  all = { focus_color = "#f5c2e7", long_press_time = 0.8 },
  text = { size = 14 },
  row = { align = "center", gap = 6 },
  button = { radius = 6, padding = { x = 8, y = 4 }, hover = { background = "#ffffff20" } },
  scroll = { scrollbar_width = 6 },
  bar = { position = "bottom", height = 32, background = "#1e1e2e" },
}
```

Every option can be a function, so a theme can change while Minnow runs. Only the tables `shadow`, `gradient`, `change` and `gpu` need plain values, because they are used when another value is read. For a shadow that changes, give `shadow` of an element or its kind a function that returns the whole shadow. Call `ui.defaults` once at the top of `init.lua`. If you call it again, the new values are added.

**The nearest one counts.** Minnow looks for an option in this order and takes the first it finds:

1. The element itself, then its `style`.
2. For [text options](#set-text-options-once): the elements around it, up to the window.
3. `ui.defaults` for its kind, such as `text`. For text options, also the kinds of the elements around it.
4. `ui.defaults` for `all`.
5. [What Minnow does if you say nothing](#what-minnow-does-if-you-say-nothing).

So a `color` on your bar also counts for a text, whatever `ui.defaults` says. States such as `hover` in `ui.defaults` work as if they were written in each element.

Tooltips and the message about mistakes in the config have a `color` and a `background` that go together. In there, these two do not come from `all` and `text`, so a dark text color for your light bar cannot make them unreadable. Change them in the tables `tooltip` and `mistakes`.

`padding` and `padding_left` follow the same order: a `padding` in the element counts more than a `padding_left` in `ui.defaults`. If both are in the same place, the one for the side counts. An element and its `style` are one place.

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

The `width` and `height` of a window itself change at once, whatever its `transition`. To let a window grow slowly, leave them out and animate the size of an element in its content: the window is always as large as that.

## Tooltips

`tooltip` is a text that appears when the pointer stays on an element. As a function, it can return any element, and it only runs while the tooltip is there:

```lua
ui.row {
  ui.box { width = 40, height = 20, tooltip = "A text" },
  ui.box {
    width = 40, height = 20, tooltip_side = "right", tooltip_delay = 0.2,
    tooltip = function()
      return ui.row { gap = 6, ui.icon { name = "go-home" }, ui.text { "Home" } }
    end,
    tooltip_style = { background = "#f38ba8", color = "#11111b" },
  },
}
```

For all tooltips, use the table `tooltip` of `ui.defaults`:

```lua
ui.defaults {
  tooltip = { delay = 0.2, side = "auto", distance = 8, background = "#313244", radius = 10 },
}
```

## The keyboard focus

A ring shows which element has the keyboard. Change it with `focus_color`, `focus_width` and `focus_offset`, or say yourself how the element looks with `focused`. Then there is no ring:

```lua
ui.defaults {
  all = { focus_color = "#a6e3a1", focus_width = 3, focus_offset = 2 },
  button = { focused = { background = "#45475a" } },
}
```

## Mistakes in the config

When a config has a mistake, Minnow shows a message and goes on with the last one that worked. That one decides how the message looks, with the table `mistakes` of `ui.defaults`:

```lua
ui.defaults {
  mistakes = { position = "bottom_right", timeout = 20, background = "#1e1e2e", border_color = "#f38ba8" },
}
```

`visible = false` shows nothing. Then look for mistakes in the log or with `minnowctl status`. For your own words, `content` returns any element:

```lua
ui.defaults {
  mistakes = {
    content = function(message)
      if message.kind == "slow" then return ui.text { "Still checking ..." } end
      return ui.column {
        gap = 4,
        ui.text { "Oops, " .. #message.mistakes .. " to fix", weight = 700 },
        ui.each {
          items = function() return message.mistakes end,
          function(mistake) return ui.text { mistake.text, wrap = true } end,
        },
      }
    end,
  },
}
```

[All its options](reference/ui.md#mistakes-in-uidefaults) are in the reference.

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

On Seaside, the colors can come from the wallpaper: see [Colors from the wallpaper](example-configs.md#colors-from-the-wallpaper).

## What Minnow does if you say nothing

All defaults of Minnow are in these tables. To change one for everything, write it into the table of `ui.defaults` with the name in the heading. To change it in one place, give the option to that element or window. Options that say what one element shows or does, such as `text`, `value`, `checked` and `enabled`, have no place in `ui.defaults`. What they start with is in [the reference](reference/ui.md).

<!-- defaults -->
#### Every element: `all`

| Option | If you say nothing |
| --- | --- |
| `width` | `"auto"` |
| `height` | `"auto"` |
| `min_width` | no limit |
| `min_height` | no limit |
| `max_width` | no limit |
| `max_height` | no limit |
| `aspect_ratio` | any |
| `margin` | `0` |
| `margin_top` | `margin` |
| `margin_right` | `margin` |
| `margin_bottom` | `margin` |
| `margin_left` | `margin` |
| `padding` | `0` |
| `padding_top` | `padding` |
| `padding_right` | `padding` |
| `padding_bottom` | `padding` |
| `padding_left` | `padding` |
| `grow` | `0` |
| `shrink` | `1` |
| `basis` | `"auto"` |
| `align_self` | `align` of what is around it. An icon, a ring or a switch does not stretch, so it is at the start then |
| `position` | `"relative"` |
| `top` | where the layout puts it |
| `right` | where the layout puts it |
| `bottom` | where the layout puts it |
| `left` | where the layout puts it |
| `translate_x` | `0` |
| `translate_y` | `0` |
| `gap` | `0` |
| `row_gap` | `gap` |
| `column_gap` | `gap` |
| `align` | `"stretch"` |
| `justify` | `"start"` |
| `overflow` | `"visible"` |
| `background` | nothing is drawn |
| `radius` | `0` |
| `border_width` | `0` |
| `border_color` | the color of the text |
| `shadow` | nothing is drawn |
| `opacity` | `1` |
| `transition` | `0` |
| `enter_transition` | `0.2` |
| `leave_transition` | `0.2` |
| `focus_color` | `"#60a0ff"` |
| `focus_width` | `2` |
| `focus_offset` | `-2` |
| `color` | `"#ffffff"` |
| `font` | `"sans-serif"` |
| `size` | `13` |
| `weight` | `400` |
| `italic` | `false` |
| `underline` | `false` |
| `strikethrough` | `false` |
| `letter_spacing` | `0` |
| `line_height` | `0` |
| `tab_width` | `8` |
| `link_style` | links look like the text around them |
| `text_align` | `"start"` |
| `wrap` | `false` |
| `max_lines` | `0` |
| `shorten` | `"end"` |
| `shorten_text` | `"…"` |
| `fit` | `"contain"` |
| `refresh_every` | `0` |
| `blur` | `0` |
| `frame_rate` | `0` |
| `period` | `3600` |
| `min` | `0` |
| `max` | `100` |
| `step` | `1` |
| `key_step` | `"1%"` |
| `vertical` | `false` |
| `thickness` | `4` |
| `track_color` | `"#ffffff30"` |
| `fill_color` | the color of the text |
| `knob_color` | `"#ffffff"` |
| `knob_size` | `14` |
| `knob_radius` | `"auto"` |
| `start_angle` | `0` |
| `sweep_angle` | `360` |
| `round_ends` | `true` |
| `placeholder_color` | the color of the text, half as opaque |
| `selection_color` | `"#5080d0a0"` |
| `caret_color` | the color of the text |
| `caret_width` | `1` |
| `password_character` | `"•"` |
| `read_only` | `false` |
| `max_length` | `4096` |
| `horizontal` | `false` |
| `scrollbar` | `true` |
| `scrollbar_color` | `"#ffffff60"` |
| `scrollbar_width` | `4` |
| `scrollbar_min_length` | `24` |
| `scrollbar_margin` | `2` |
| `scrollbar_radius` | `"auto"` |
| `scrollbar_grab` | `4` |
| `scroll_speed` | `1` |
| `scroll_transition` | `{ duration = 0.12, easing = "ease_out" }` |
| `flick_distance` | `0.25` |
| `flick_transition` | `{ duration = 0.6, easing = "ease_out" }` |
| `flick_min_speed` | `50` |
| `flick_pause` | `0.08` |
| `flick_smoothing` | `0.04` |
| `page_step` | `"90%"` |
| `row_height` | `32` |
| `row_height_varies` | `false` |
| `focusable` | `false` |
| `cursor` | a hand on what can be clicked, a text cursor in an entry |
| `tooltip_side` | `"bottom"` |
| `tooltip_distance` | `4` |
| `tooltip_delay` | `0.5` |
| `long_press_time` | `0.5` |
| `double_click_time` | `0.4` |
| `drag_distance` | `4` |
| `touch_drag_distance` | `8` |
| `role` | `"none"` |

#### `ui.row`: `row`

| Option | If you say nothing |
| --- | --- |
| `align` | `"center"` |

#### `ui.button`: `button`

| Option | If you say nothing |
| --- | --- |
| `align` | `"center"` |
| `justify` | `"center"` |
| `focusable` | `true` |
| `role` | `"button"` |

#### `ui.list`: `list`

| Option | If you say nothing |
| --- | --- |
| `role` | `"list"` |

#### `ui.text`: `text`

| Option | If you say nothing |
| --- | --- |
| `role` | `"text"` |

#### `ui.icon`: `icon`

| Option | If you say nothing |
| --- | --- |
| `size` | `16` |
| `shrink` | `0` |
| `role` | `"image"` |

#### `ui.image`: `image`

| Option | If you say nothing |
| --- | --- |
| `shrink` | `0` |
| `role` | `"image"` |

#### `ui.spacer`: `spacer`

| Option | If you say nothing |
| --- | --- |
| `grow` | `1` |

#### `ui.separator`: `separator`

| Option | If you say nothing |
| --- | --- |
| `shrink` | `0` |
| `align_self` | `"stretch"` |
| `thickness` | `1` |
| `role` | `"separator"` |

#### `ui.progress`: `progress`

| Option | If you say nothing |
| --- | --- |
| `radius` | `"auto"` |
| `natural_width` | `100` |
| `natural_height` | `100` |
| `role` | `"progress"` |

#### `ui.ring`: `ring`

| Option | If you say nothing |
| --- | --- |
| `shrink` | `0` |
| `natural_width` | `32` |
| `natural_height` | `32` |
| `role` | `"progress"` |

#### `ui.graph`: `graph`

| Option | If you say nothing |
| --- | --- |
| `thickness` | `1` |
| `natural_width` | `100` |
| `natural_height` | `32` |
| `role` | `"image"` |

#### `ui.shader`: `shader`

| Option | If you say nothing |
| --- | --- |
| `role` | `"image"` |

#### `ui.slider`: `slider`

| Option | If you say nothing |
| --- | --- |
| `radius` | `"auto"` |
| `natural_width` | `100` |
| `natural_height` | `100` |
| `page_step` | `"10%"` |
| `focusable` | `true` |
| `role` | `"slider"` |

#### `ui.switch`: `switch`

| Option | If you say nothing |
| --- | --- |
| `radius` | `"auto"` |
| `shrink` | `0` |
| `fill_color` | `"#4884f0"` |
| `knob_margin` | `2` |
| `natural_width` | `36` |
| `natural_height` | `20` |
| `focusable` | `true` |
| `role` | `"switch"` |

#### `ui.entry`: `entry`

| Option | If you say nothing |
| --- | --- |
| `natural_width` | `150` |
| `focus_width` | `0` |
| `focusable` | `true` |
| `role` | `"text_entry"` |

#### `ui.bar`: `bar`

| Option | If you say nothing |
| --- | --- |
| `position` | `"top"` |
| `monitor` | `"all"` |
| `margin` | `0` |
| `reserve` | `true` |
| `layer` | `"top"` |
| `keyboard` | `"none"` |
| `blur` | `false` |

#### `ui.panel`: `panel`

| Option | If you say nothing |
| --- | --- |
| `position` | `"center"` |
| `monitor` | `"focused"` |
| `margin` | `0` |
| `reserve` | `false` |
| `layer` | `"top"` |
| `keyboard` | `"none"` |
| `click_through` | `false` |
| `close_on_escape` | `true` |
| `close_on_click_outside` | `false` |
| `blur` | `false` |

#### `ui.popup`: `popup`

| Option | If you say nothing |
| --- | --- |
| `side` | `"auto"` |
| `distance` | `4` |
| `keyboard` | `"auto"` |
| `blur` | `false` |

#### `ui.window`: `window`

| Option | If you say nothing |
| --- | --- |
| `title` | `"Minnow"` |
| `resizable` | `true` |
| `blur` | `false` |

#### Tooltips: `tooltip`

| Option | If you say nothing |
| --- | --- |
| `background` | `"#202028f0"` |
| `color` | `"#f0f0f4"` |
| `radius` | `6` |
| `padding` | `{ 4, 8 }` |
| `max_width` | `416` |
| `wrap` | `"word"` |

#### The message about mistakes in a config: `mistakes`

| Option | If you say nothing |
| --- | --- |
| `visible` | `true` |
| `position` | `"top_right"` |
| `monitor` | `"focused"` |
| `margin` | `12` |
| `layer` | `"overlay"` |
| `timeout` | `0` |
| `check_time` | `2` |
| `title_weight` | `700` |
| `blur` | `false` |
| `background` | `"#2a1c20"` |
| `color` | `"#f4e8e8"` |
| `border_width` | `1` |
| `border_color` | `"#c05058"` |
| `radius` | `8` |
| `padding` | `{ 12, 16 }` |
| `gap` | `6` |
| `max_width` | `554` |
| `wrap` | `"word"` |
| `max_lines` | `12` |

#### `ui.lock_screen`: `lock_screen`

| Option | If you say nothing |
| --- | --- |
| `blur` | `false` |

#### The entries of `shadow`: `shadow`

| Option | If you say nothing |
| --- | --- |
| `x` | `0` |
| `y` | `0` |
| `blur` | `0` |
| `spread` | `0` |
| `color` | `"#00000080"` |
| `inside` | `false` |

#### The entries of a gradient: `gradient`

| Option | If you say nothing |
| --- | --- |
| `kind` | `"linear"` |
| `angle` | `180` |

#### The entries of `transition`: `change`

| Option | If you say nothing |
| --- | --- |
| `easing` | `"ease"` |
| `delay` | `0` |

#### How Minnow uses the graphics card: `gpu`

| Option | If you say nothing |
| --- | --- |
| `enabled` | `true` |
| `unload_after` | `30` |
| `unload_after_at_most` | `3600` |
| `rest_after` | `5` |
| `resets` | `3` |
| `texture_memory` | `64` |
| `shader_size` | `20000` |

#### How Minnow takes still pictures of windows: `window_pictures`

| Option | If you say nothing |
| --- | --- |
| `memory` | `32` |
| `at_once` | `4` |
| `patience` | `2` |
<!-- /defaults -->

## The graphics card

Minnow draws bars, menus and popups on the processor. It loads the graphics driver only for shaders, blur inside a window and live pictures of windows. [How Minnow draws](drawing.md) says what that costs, which line of your config needs it, and how to forbid it. Still pictures of windows need no driver, and `window_pictures` in `ui.defaults` limits their memory, see [Still pictures of windows](drawing.md#still-pictures-of-windows).
