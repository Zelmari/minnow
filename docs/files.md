# Splitting a config into files

A config starts as one file, `~/.config/minnow/init.lua`. When it gets long, move parts into files of their own. `require("theme")` loads `theme.lua` from the same folder, and `require("parts.clock")` loads `parts/clock.lua`.

```
~/.config/minnow/
  init.lua
  theme.lua
  parts/
    clock.lua
    power_menu.lua
```

A file returns what others may use. Here it is a table with colors and styles:

```lua
-- theme.lua
return {
  back = "#1e1e2e",
  text = "#cdd6f4",
  button = {
    padding = { x = 10, y = 4 }, radius = 6,
    hover = { background = "#ffffff20" },
  },
}
```

A part of the bar is a function that returns an element, so that every monitor gets its own:

```lua
-- parts/clock.lua
local ui = require("minnow.ui")
local time = require("minnow.time")

return function(format)
  return ui.text { function() return time.format(format or "%H:%M") end }
end
```

Windows can be in files too. This one returns the popup, so that others can open it:

```lua
-- parts/power_menu.lua
local ui = require("minnow.ui")
local minnow = require("minnow")
local theme = require("theme")

return ui.popup {
  id = "power-menu", background = theme.back, color = theme.text, radius = 8, padding = 8,
  content = function()
    return ui.column {
      ui.button { "Reload", style = theme.button, on_click = function() minnow.reload() end },
      ui.button { "Quit", style = theme.button, on_click = function() minnow.quit() end },
    }
  end,
}
```

`init.lua` puts them together:

```lua
-- init.lua
local ui = require("minnow.ui")
local theme = require("theme")
local clock = require("parts.clock")
local power_menu = require("parts.power_menu")

ui.bar {
  height = 32, background = theme.back, color = theme.text,
  content = function()
    return ui.row {
      gap = 8, padding = { x = 8 },
      clock("%A %H:%M"),
      ui.spacer(),
      ui.button { "Power", style = theme.button, on_click = function() power_menu:toggle() end },
    }
  end,
}
```

## Good to know

- Each file runs once, however often it is loaded. All files get the same table back, so a `minnow.state` in one file can be shared by all.
- Every file declares what it uses at its top. There are no global variables: a missing `local` is an error, with its line.
- Files cannot load each other in a circle. Move what both need into a third file.
- Minnow reloads when any of these files changes. Settings of modules that the new version does not have any more, such as the `limit` of `minnow.clipboard`, go back to their default.
- Names with `minnow.` belong to Minnow. Call your files something else.
