# Minnow

A desktop shell you script in Lua: bars, taskbars, menus, launchers and notifications for Wayland. It is built for [Seaside](https://github.com/Zelmari/seaside), and works on other compositors through standard protocols.

Minnow draws bars, menus and popups on the CPU. It loads the graphics driver only when something on screen needs it, and `minnow check` tells you which line of your config caused that.

**Minnow is not ready to use yet.** The plan and its progress are in the [design doc](Design_Doc.md), and [how Minnow is built](docs/architecture.md) explains the code.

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
