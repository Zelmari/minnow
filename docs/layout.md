# Placing elements

Rows, columns and boxes hold other elements. If you know flexbox from CSS, you know most of this page.

## Rows and columns

`ui.row` puts elements side by side, and `ui.column` below each other. `gap` is the space between them, and `padding` the space around all of them:

```lua
ui.column {
  gap = 8, padding = 16,
  ui.text { "Wi-Fi", weight = 700 },
  ui.row { gap = 8, ui.icon { name = "network-wireless" }, ui.text { "Connected" } },
}
```

`padding` and `margin` take one number for all sides, `{ 4, 12 }` for top and bottom, then left and right, `{ 1, 2, 3, 4 }` clockwise from the top, or names: `{ x = 12 }`, `{ top = 4 }`.

## Push things apart

An element takes the space it needs. `ui.spacer()` takes all that is left:

```lua
ui.row {
  ui.text { "left" },
  ui.spacer(),
  ui.text { "right" },
}
```

To have something in the middle of a bar, also when the sides have different widths, give both sides the same share of the room:

```lua
ui.bar {
  height = 32,
  content = function()
    return ui.row {
      padding = { x = 12 }, gap = 12,
      ui.row { grow = 1, basis = 0, shrink = 0, ui.text { "left" } },
      ui.text { "A title, which may be very long" },
      ui.row { grow = 1, basis = 0, shrink = 0, justify = "end", ui.text { "a longer text on the right" } },
    }
  end,
}
```

- `grow = 1` takes a share of the room that is left.
- `basis = 0` makes the shares equal whatever is inside, so the title is exactly in the middle.
- `shrink = 0` keeps each side at least as large as its content. If one side needs more than its share, the title moves aside, and when there is no room left, it gets shorter and ends with `…`. Without this, the title would take the room of the sides, and lie on top of them or leave nothing of them.

## Align

- `align` is across the direction: up and down in a row, left and right in a column. Without it, a row puts them in the middle, and a column stretches them to its full width.
- `justify` is along the direction: `"start"`, `"center"`, `"end"`, or `"space_between"` for equal gaps.
- `align_self` changes one element only.

For something that fills the full height of a bar, such as a background, write `align = "stretch"` in the row, or `align_self = "stretch"` in the element.

```lua
ui.row {
  height = 40, justify = "space_between",
  ui.text { "Small" },
  ui.text { "Large", size = 24 },
  ui.text { "At the bottom", align_self = "end" },
}
```

## Sizes

- A number is in logical pixels. On a monitor with a scale of 2, `10` is 20 real pixels.
- `"50%"` is a part of what is around the element.
- `min_width`, `max_width`, `min_height` and `max_height` limit it.
- Without a size, an element is as large as its content.
- If there is not enough room, elements get smaller than their content, except those with `shrink = 0`. `shrink` is `1` if you do not set it, and `0` for icons and pictures.

```lua
ui.column {
  width = 300,
  ui.box { height = 40, background = "#303040" },
  ui.box { height = 40, width = "50%", background = "#404060" },
  ui.box { height = 40, max_width = 80, background = "#505080" },
}
```

## Long texts

A text that does not fit ends with `…`. To let it use several lines, set `wrap = true`, and `max_lines` if there is a limit:

```lua
ui.column {
  width = 200,
  ui.text { "A title that is too long for this column" },
  ui.text { "A message that may use up to three lines before it is cut off", wrap = true, max_lines = 3 },
}
```

If a long text makes other elements in a row smaller, let nothing but the text shrink:

```lua
ui.row {
  width = 200, gap = 8,
  ui.text { "The name of a song that is very long" },
  ui.button { "Next", shrink = 0 },
}
```

A row with `shrink = 0` keeps everything in it. In a row that does shrink, icons keep their size and can end up on top of what comes next. `minnow shot` warns when that happens, so also try it with a small monitor: `minnow shot --monitor 1280x720 picture.png`.

## On top of each other

Elements in a `ui.box` lie on top of each other. With `position = "absolute"` you place one of them freely, measured from the edges:

```lua
ui.box {
  ui.icon { name = "mail-unread", size = 24 },
  ui.text {
    "3", size = 9, padding = { x = 4 }, radius = 6, background = "#e05050",
    position = "absolute", top = -2, right = -2,
  },
}
```

## More than fits

`ui.scroll` shows a part of something larger. Give it a height:

```lua
ui.scroll {
  height = 100,
  ui.column {
    gap = 4,
    ui.text { "one" }, ui.text { "two" }, ui.text { "three" }, ui.text { "four" },
    ui.text { "five" }, ui.text { "six" }, ui.text { "seven" }, ui.text { "eight" },
  },
}
```

## Windows

Every window has a `content` function that returns one element, which fills the window.

| Window | For | Size without `width` and `height` |
|---|---|---|
| `ui.bar` | An edge of the monitor. Other windows leave room. | The whole edge, as high as the content |
| `ui.panel` | A fixed place: launchers, notifications, desktop widgets | As large as the content |
| `ui.popup` | Next to an element: menus, calendars | As large as the content |
| `ui.window` | A normal window: settings | As large as the content |

`content` runs once for each monitor the window is on and gets the monitor, so a bar can be different on each:

```lua
ui.bar {
  height = 32,
  content = function(monitor)
    return ui.row { padding = { x = 12 }, ui.text { "This is " .. monitor.name } }
  end,
}
```
