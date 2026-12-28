# Values that change

A shell shows things that change: the time, the volume, an open menu. In Minnow you never update an element yourself. You say where a value comes from, and Minnow does the rest.

## The one rule

**Give a function instead of a value, and it stays up to date.**

```lua
ui.text { function() return time.format("%H:%M") end }
```

Minnow runs the function once and remembers what it read. When one of these values changes, it runs the function again and updates this one option. Nothing else on screen is touched, and nothing runs while nothing changes.

Without the function, the value is read in the wrong place:

<!-- wrong -->
```lua
local now = time.format("%H:%M")  -- read once, while the config loads: this never changes

ui.bar {
  content = function()
    return ui.row {
      ui.text { now },
      ui.text { time.format("%H:%M") },  -- read by "content": everything in the bar is made again each minute
    }
  end,
}
```

`minnow check` warns about both.

This works for every option except handlers, `id` and tables such as `hover`:

```lua
ui.text {
  function() return time.format("%H:%M") end,
  color = function() return time.hour >= 22 and "#ff8080" or "#ffffff" end,
  visible = function() return time.hour >= 6 end,
}
```

## Where values come from

**Minnow's modules**, such as `minnow.time`. Their fields change by themselves.

**Your own state.** Put what can change into a table from `minnow.state`:

```lua
local minnow = require("minnow")
local ui = require("minnow.ui")

local state = minnow.state { count = 0 }

ui.bar {
  content = function()
    return ui.button {
      function() return "Clicked " .. state.count .. " times" end,
      on_click = function() state.count = state.count + 1 end,
    }
  end,
}
```

A normal local variable cannot tell anybody that it has changed. This button counts, but always shows 0, and `minnow check` cannot know that you meant something else:

```lua
local count = 0

ui.bar {
  content = function()
    return ui.button {
      function() return "Clicked " .. count .. " times" end,
      on_click = function() count = count + 1 end,
    }
  end,
}
```

## Read inside of the function

A value that you read outside is read once:

<!-- wrong -->
```lua
local hour = time.hour -- the hour in which the config was loaded

ui.bar {
  content = function()
    return ui.text { function() return hour < 12 and "Good morning" or "Hello" end }
  end,
}
```

Move the read into the function: `function() return time.hour < 12 and "Good morning" or "Hello" end`.

If you read a value while `content` runs, but outside of an option's function, Minnow makes the whole content again each time it changes. That works, but costs more, and `minnow check` warns about it.

## Tables and lists

Tables inside of a state are followed too, also those you add later. Change them as usual:

```lua
local tasks = minnow.state { list = { { name = "Water the plants", done = false } } }

table.insert(tasks.list, { name = "Buy bread", done = false })
tasks.list[1].done = true
table.remove(tasks.list, 1)
```

To show a list, use `ui.each`. It makes one element for each entry, and only creates or removes what is different:

```lua
local tasks = minnow.state { list = { { name = "Water the plants" }, { name = "Buy bread" } } }

ui.panel {
  open = true,
  content = function()
    return ui.column {
      ui.each {
        items = function() return tasks.list end,
        function(task) return ui.text { function() return task.name end } end,
      },
    }
  end,
}
```

If the function for `items` makes new tables each time, say how to tell them apart with `key`. Otherwise all elements are made again:

```lua
local tasks = minnow.state { list = { { id = 1, name = "Tea", done = true }, { id = 2, name = "Milk" } } }

local function open_tasks()
  local result = {}
  for _, task in ipairs(tasks.list) do
    if not task.done then
      result[#result + 1] = { id = task.id, text = "Buy " .. task.name }
    end
  end
  return result
end

ui.panel {
  open = true,
  content = function()
    return ui.column {
      ui.each { items = open_tasks, key = "id", function(entry) return ui.text { entry.text } end },
    }
  end,
}
```

For hundreds of entries, use `ui.list`. It creates only the rows that can be seen.

## Show something only sometimes

- `visible = function() ... end` hides an element and keeps it. While it is hidden, functions in it do not run.
- `ui.when` creates it when the condition becomes true and removes it afterwards. Use it if the element is large, or if it only makes sense while something exists.

```lua
local player = minnow.state { song = nil }

ui.bar {
  content = function()
    return ui.row {
      ui.when {
        condition = function() return player.song ~= nil end,
        function() return ui.text { function() return player.song.title end } end,
      },
    }
  end,
}
```

## Work something out once

If several places need the same result, or it takes long to work out, use `minnow.computed`. It runs again only when something it read has changed:

```lua
local cart = minnow.state { { price = 3 }, { price = 4 } }

local total = minnow.computed(function()
  local sum = 0
  for _, item in ipairs(cart) do sum = sum + item.price end
  return sum
end)

ui.bar {
  content = function() return ui.text { function() return "Total: " .. total() end } end,
}
```

## Do something when a value changes

Functions for options may only read. To react to a change, use `minnow.watch`:

```lua
minnow.watch(function() return time.hour end, function(hour, before)
  print("It was " .. before .. " and is now " .. hour)
end)
```

## Things that may be missing

A laptop has a battery, and a desktop computer has none. Fields that can be `nil` say so in the [reference](reference/README.md). `minnow check` runs your config a second time as if all of them were missing, and warns where it would fail:

```lua
ui.text {
  visible = function() return battery.available end,
  function() return (battery.percent or 0) .. "%" end,
}
```

It also tries windows that it could not open. If something fails there because a value is `nil` or `false`, you get a warning, because the value may be there whenever the window is open. Such a warning does not keep a config from loading.
