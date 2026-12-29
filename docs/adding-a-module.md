# Adding a module

A module is what a config gets from `require("minnow.battery")`. You write two files:

1. **`api/NAME.toml`** describes every field, function and event.
2. **One C++ file** implements the class that is generated from the description.

Everything else is generated: the connection with Lua, checks of every name and value with "did you mean" suggestions, editor hints, the reference docs, and sample values for `minnow check`. You never touch Lua's C API.

This page builds `minnow.lamp`, a lamp on the desk. It is a real module that the tests use, so what you read here works.

## 1. Describe it

`api/lamp.toml`:

<!-- file: tests/unit/script/api/lamp.toml -->
```toml
name = "minnow.lamp"
summary = "A lamp on the desk."
description = """
There is one lamp. Its brightness can be read and changed.
"""
example = '''
local ui = require("minnow.ui")
local lamp = require("minnow.lamp")

ui.bar {
  id = "lamp",
  content = function()
    return ui.button {
      visible = function() return lamp.available end,
      function() return lamp.percent .. "% " .. lamp.color end,
      on_click = function() lamp.percent = 50 end,
    }
  end,
}
'''

[[field]]
name = "available"
type = "boolean"
summary = "Whether there is a lamp."
sample = true

[[field]]
name = "percent"
type = "number?"
unit = "percent"
absent = "There is no lamp."
writable = true
low = 0
high = 100
summary = "How bright it is. Set it to change the brightness."
sample = 80
synonyms = ["brightness", "level"]

[[field]]
name = "color"
type = "lamp_color"
summary = "The color of its light."
sample = "warm"
missing = "cold"

[[function]]
name = "blink"
summary = "Turns the lamp off and on again."
errors = "The lamp is broken."
parameters = [
  { name = "times", type = "integer", default = 1, low = 1, high = 10, summary = "How often." },
]
example = '''
local lamp = require("minnow.lamp")
lamp.blink(3)
'''

[[event]]
name = "on_switch"
summary = "Someone used the switch."
parameters = [{ name = "on", type = "boolean", summary = "Whether the lamp is on now." }]
example = '''
local lamp = require("minnow.lamp")
lamp.on_switch(function(on) print(on and "on" or "off") end)
'''

[[enum]]
name = "lamp_color"
summary = "The color of a lamp's light."
value = [
  { name = "warm", summary = "Yellow." },
  { name = "cold", summary = "Blue." },
]
```

Read [the style of the API](architecture.md#style-of-the-api) before you pick names. Then add the name to `api_modules` in `src/api/meson.build`.

### Tables in a description

| Table | What it describes | Must have | Can have |
|---|---|---|---|
| top level | The module | `name`, `summary`, `example` | `description`, `always_real`, `provided_by_shell` |
| `[[field]]` | A value to read | `name`, `type`, `summary` | `unit`, `absent`, `writable`, `default`, `low`, `high`, `sample`, `missing`, `early`, `synonyms` |
| `[[function]]` | Something to call | `name`, `summary`, `example` | `description`, `parameters` or `options`, `returns`, `returns_summary`, `errors`, `sample`, `sample_code`, `missing`, `changes`, `raises`, `synonyms` |
| `[[event]]` | Something to listen to. The name starts with `on_` | `name`, `summary`, `example` | `parameters`, `synonyms` |
| `[[enum]]` | Words that a value can be | `name`, `summary`, `value` | |
| `[[object]]` | A thing the module has many of, such as a window | `name`, `summary` | `field`, `function`, `event`, `samples`. Its functions need no example of their own |
| `[[record]]` | A plain table with fixed names, such as the result of a program | `name`, `summary`, `field` | |

- **Every name must appear in an example** of the same file. The generator refuses the description otherwise.
- `absent` says when there is no value. It is needed if the type ends with `?`, and only then.
- `errors` says what can go wrong. Then your C++ function returns a `Result`, and a failure becomes a Lua error at the right line.
- `parameters` are for one to three obvious values. For anything else use `options`, which are written as `run { command = "ls", on_exit = ... }`. An entry has `name`, `type`, `summary`, and can have `unit`, `default`, `required`, `low`, `high` and `synonyms`. Options may be left out unless they say `required = true`. Parameters may be left out if they have a `default` or their type ends with `?`.
- `low` and `high` are checked for you. NaN and infinity never get through.
- `synonyms` are words people may try first, such as `"brightness"`. They do not work, but the error suggests the right one.
- A field with `writable = true` and a `default` is a setting: a wish of the config, not the state of something. When a reload brings a config that does not set it, Minnow calls your `set_...` with the default. The generated class has it as a constant, such as `limit_default`, to start with. A volume or a switch that the user operates has no default.
- `sample` is what `minnow check` and `minnow shot` show instead of the real value. Pick something typical that fits the other samples: the sample window is on the sample monitor `DP-1`. `false` means `nil` for a field that is not a boolean. For objects it is their number from 0, such as `[0, 2]` for a list of them. For a list of records it is a list of tables with the fields that differ.
- `missing` is what a field has when `available` is false. Fields that can be `nil`, lists and settings need none. A function can have it as well. `minnow check` uses it to see whether a config also works without the thing.
- `sample_code` is for a function whose answer depends on its arguments, such as a search. It is a Lua function that gets the sample of the module's field `all`, or `nil`, and then the arguments.
- `early = true` is for a field that has its value while the config loads, such as what the compositor supports. Otherwise `minnow check` warns if a config reads it outside of a function.
- `changes = true` is for a function whose result changes by itself, such as `time.format`. `minnow check` warns if a config calls it where the result would not stay up to date.
- `raises` names an event of the module that a function of an object causes, such as the click on a tray icon. `minnow shot` calls its listeners, so that a click shows something.

### Types

| In the description | In Lua | In C++ |
|---|---|---|
| `boolean`, `number`, `integer`, `string` | the same | `bool`, `double`, `std::int64_t`, `std::string` (`std::string_view` as a parameter) |
| `lamp_color`, an enum | a string such as `"warm"` | `api::LampColor::warm` |
| `window`, an object | a value with fields and functions | `api::Window *`, may be null |
| `exit`, a record | a table | `api::Exit` |
| `data` | any plain value or table | `Data` from `base/data.hpp` |
| `password` | what `on_submit` of an entry with `password = true` gets, or a string | `api::Password`. The config never sees the bytes, and they are gone once your function returns. A function of an object only gets it if the entry has this object as `password_for` |
| `monitor_name`, only for parameters | a monitor or its name | `std::string_view` |
| `string[]` | a list | `std::vector<std::string>` |
| `number?` | the value or `nil` | `std::optional<double>` |
| `function(on: boolean)` | a function | `std::function<void(bool)>`. You may keep and call it at any time. It does nothing after its config is gone |

## 2. Implement it

The description becomes a class in `api/lamp.hpp`:

```cpp
class Lamp : public Service {
  public:
    static std::unique_ptr<Lamp> create(Loop &loop);
    enum Field : Source::Field { available_field = 0, percent_field = 1, color_field = 2 };

    virtual bool available() = 0;
    virtual std::optional<double> percent() = 0;
    virtual Result<void> set_percent(double value) = 0;
    virtual LampColor color() = 0;
    virtual Result<void> blink(std::int64_t times) = 0;
    Signal<bool> on_switch;
};
```

Write a class that implements it, and `create()`. If you forget a function or misspell one, it does not compile. `src/service/lamp.cpp`:

<!-- file: tests/unit/script/lamp.cpp -->
```cpp
#include "api/lamp.hpp"

#include <algorithm>

namespace minnow {
namespace {

class DeskLamp final : public api::Lamp {
  public:
    explicit DeskLamp(Loop &loop) : timer_(loop, [this] { answer(); }) {}

    bool available() override { return percent_.has_value(); }
    std::optional<double> percent() override { return percent_; }
    Result<void> set_percent(double value) override {
        if (!percent_) {
            return failure("There is no lamp");
        }
        if (*percent_ != value) {
            percent_ = value;
            changed(percent_field);
        }
        return {};
    }
    api::LampColor color() override { return api::LampColor::warm; }
    Result<void> blink(std::int64_t times) override {
        if (!percent_) {
            return failure("There is no lamp");
        }
        for (std::int64_t i = 0; i < times; ++i) {
            on_switch.emit(false);
            on_switch.emit(true);
        }
        return {};
    }

  protected:
    // A real module would ask over D-Bus or read a file here.
    void start() override { timer_.start({}); }
    void stop() noexcept override {
        timer_.stop();
        percent_.reset();
    }

  private:
    void answer() {
        percent_ = 80;
        changed(available_field);
        changed(percent_field);
    }

    Loop::Timer timer_;
    std::optional<double> percent_;
};

} // namespace

std::unique_ptr<api::Lamp> api::Lamp::create(Loop &loop) {
    return std::make_unique<DeskLamp>(loop);
}

} // namespace minnow
```

Add the file to `src/service/meson.build`, and `api` to the dependencies there. That is all.

### Rules

- **`create()` only creates.** It opens nothing and asks nobody. `start()` runs when something on screen first reads a field, right before the value is read, so a value you can get at once is there at once. `stop()` runs a few seconds after the last reader has gone. Release everything there and forget old values, because they will be wrong at the next start.
- **Call `changed(percent_field)` after a value has changed**, and only then. Several calls in a row cost one update. You never call `read()`: the generated code does it.
- **Never block.** Ask, return what you have, and call `changed()` when the answer comes. Until then return `nullopt` or `false`.
- **No timers for polling** if any event exists. If you must sample, check `used(field)` first and stop when nobody reads it.
- **A missing battery, daemon or device is normal.** Return `available = false`. It is not an error, and it can appear later.
- **Limit everything from outside**, see `src/base/limits.hpp`.

### Objects

Windows, workspaces, tray icons and so on are `[[object]]`s. The generated class is an `Object`:

- Your module owns them, for example in a `std::vector<std::unique_ptr<DeskWindow>>`, and hands out plain pointers: `std::vector<api::Window *> all()`.
- When you destroy one, everything in Lua that still holds it notices. Using it gives a clear error, and its field `exists`, which every object has, is `false`. Nothing can crash.
- Give each object a stable `id` field, so that `ui.each` can follow it when the list changes.
- `samples = 3` sets how many of them `minnow check` shows. A field can then have `samples = [1, 2, 3]`, one value for each. `tests/unit/script/api/shelf.toml` and `shelf_test.cpp` next to it are a complete example.

### A module that needs more than a loop

Windows need the Wayland connection, for example. Set `provided_by_shell = true` in the description. Then there is no `create()`, and `Shell::start()` in `src/shell/shell.cpp` says how to make it:

```cpp
modules_->provide(script::Windows_type, [this] { return desktop::make_windows(desktop()); });
```

This runs when a config uses the module for the first time, which can be as late as in a click. Create what the module needs there as well, not when Minnow starts, so that nobody pays for modules they do not use. If something has to happen earlier, give `provide()` a third function: it runs whenever a config requires the module. The module then stays for the next config, and as a `Service` it only works while something reads it.

If the work is already done by a class in `src/service` or `src/desktop`, write a small adapter that implements the generated class and passes calls on. The other class can be a `Source` or `Service` of its own: reading its fields inside your functions is noticed too, so the adapter has no `changed()` calls at all.

## 3. Try it

```sh
meson compile -C build
meson test -C build --suite unit
```

Then update the docs that are kept in the repository, and commit them with your module:

```sh
tools/generate-api --docs
```

A test fails if they are out of date.

To test your class, use it directly. `Reactor::run_effects()` and `Reactor::stop_unused_services()` do what the loop does later. See `tests/unit/script/binding_test.cpp` for tests that go through Lua.
