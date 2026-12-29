# How Minnow is built

This page is for people who change Minnow itself. To write a config, start with the [guide](README.md).

Minnow is one process with one thread. It sleeps until a file descriptor has something to say or a timer is due. Everything below follows from three goals: use as little memory as possible, never wake up without a reason, and never let a config or another app crash it.

## Parts

Each folder in `src/` is a library with a narrow job. A part may use only the parts listed next to it. Meson enforces this by linking, and it keeps every part testable by itself.

| Folder | Job | May use |
|---|---|---|
| `base` | Event loop, timers, reactive values, commands, files, logging, limits, UTF-8, memory for passwords | nothing |
| `paint` | Fills a block of memory with shapes, images and glyphs (`Canvas`, `Raster`) | `base` |
| `text` | Fonts, shaping, right-to-left order, wrapping, glyph cache | `base`, `paint` |
| `image` | Asks `minnow-image` for icons and pictures and caches the pixels | `base`, `paint` |
| `ui` | Element tree, layout with Yoga, styles, input, animation | `base`, `paint`, `text`, `image` |
| `wayland` | Connection, monitors, windows, buffers, keyboard and pointer | `base` |
| `desktop` | Open windows and workspaces, from protocols or a compositor's own socket. Also the history of the clipboard | `base`, `wayland`, `api` |
| `service` | Battery, sound, network and so on, each started by its first user | `base`, `image` |
| `api` | C++ interfaces of the modules, generated from `api/`. `service` and `desktop` implement them, see [Adding a module](adding-a-module.md) | `base` |
| `script` | Lua and the bindings generated from `api/` | all of the above |
| `shell` | `minnow` itself: puts the parts together, reloads, answers `minnowctl` | all of the above |
| `gpu` | OpenGL ES drawing in a module that is loaded when needed, see [The GPU](#the-gpu) | `base`, `paint`, `wayland` |
| `lock`, `auth`, `ctl` | The other programs | what they need |

`paint` and `text` never include Lua or Wayland headers. `minnow-lock` uses the same `ui`, `text` and `paint`.

## Rules for every part

- **One thread.** A library that insists on its own thread hands results over through the event loop. PipeWire does not: its loop is a file descriptor in ours. We have no thread of our own: `FileWriter` waits for the disk in a process that ends when the file is saved.
- **Nothing starts by itself.** A service starts when a config first reads it and stops after its last reader is gone. No timers run for something nobody shows.
- **No polling.** Use the event that exists: D-Bus signals, `inotify`, `poll` on `/proc/pressure`, udev or netlink. If there is truly none, such as processor load, sample only while it is visible, and only as often as the config asks.
- **Errors are values.** Functions that can fail return `std::expected<T, Error>`. An `Error` has a message a user can act on. No exceptions leave a part, and none cross a C callback.
- **Nothing blocks.** D-Bus, files on slow disks and helpers are all asynchronous. The only exceptions are reading the config and the font list. A network drive that is gone never answers, so a file that a person can choose goes through `src/base/errand.hpp`. What the kernel remembers about it is read in the shell, and for everything else a process of its own asks the drive. Use `read_file_in_time()` or `Errand::find_out()` if the answer is needed at once: they fail after 0.1 seconds, or after one second for a disk of this computer and while the first config loads. The error tells a disk that is only asleep from a drive that is gone. Use an `Inquiry` for what is on the screen: its answer may come later. `FileWriter` saves in processes that outlive Minnow if they have to, and those of the next Minnow take their turn after them. If the kernel does not remember which file a path leads to, the process finds out first, and later writes wait for that, so a slow computer never changes their order. After half a second, only those to the same drive go on waiting. A small helper process tells them, because the writer itself may wait for the drive, so each text that waits for a drive costs one process. If the helper is killed before that, nobody waits for the search any more: their order may change, but nobody is held up. As a service, Minnow asks systemd for a scope for each of them (`Errand::leave_service()`), so that nobody who stops or starts it again waits for them. At its end it does the same for processes that were killed but still wait for a drive, such as one that was loading a picture. When the user logs out, systemd gives no scope any more: whatever still waits for a drive is stopped after 12 seconds. If their drive never comes back, they and later writes to the same file wait until it is unmounted by force or they are killed.
- **No `dynamic_cast` or `typeid`.** Minnow is built without type information, because every process would pay for it. Where the kind of an object matters, add a virtual function, such as `Window::parent()`.
- **Limits on everything from outside.** Titles, notification text, image sizes, reply sizes and list lengths all have a maximum in `base/limits.hpp`.
- **Free what is hidden.** A hidden window has no buffers. Caches have a size limit and shrink when Minnow has been quiet for a while.

## The event loop

`Loop` in `src/base/loop.hpp`:

```cpp
auto watch = loop.watch(fd, EPOLLIN, [](std::uint32_t events) { ... });  // stops when destroyed
Loop::Timer timer(loop, [] { ... });
timer.start(5s);              // one shot; start again to repeat
timer.start(60s, 2s);         // may be up to 2 s late, so it can share a wakeup
loop.defer([] { ... });       // once, before the loop sleeps again
loop.on_prepare([] { ... });  // every time before it sleeps, for example to flush Wayland
loop.on_sleep([](bool asleep) { ... });  // only for minnow-lock, which must notice when it hangs
```

Timers need no file descriptor. `WallTimer` follows the clock on the wall, including changes and suspend, and is meant for clocks.

## Drawing

`Canvas` in `src/paint/canvas.hpp` is the only way to draw. `Raster` implements it on the CPU, the GPU module implements it with OpenGL ES, and the same test pictures check both. Coordinates are real pixels: whoever calls the canvas has already applied the monitor's scale. Pixels are premultiplied ARGB, 8 bits each, blended in sRGB like browsers do.

The formulas for edges, gradients, shadows and scaled images are in `src/paint/shade.hpp`, for both of them. `Raster` has its inner loops in `kernels.cpp`, which is compiled once for every kind of processor and gives the same pixels on all of them. Almost everything else is compiled for size (`-Os`), because it hardly ever runs, and code that was read once stays in memory.

A window redraws only the area that changed. The UI collects damage in pixels, clips the canvas to it, and tells the compositor the same area.

## Windows

`src/wayland` knows nothing about elements. Whoever draws a window implements `WindowOwner` from `src/wayland/window.hpp`. There are four kinds of windows: `LayerWindow` for bars and panels, `Popup`, `Toplevel` for normal windows, and `LockWindow`.

```cpp
void prepare(Changes &changes) override;  // lay out, and say which pixels changed
void paint(const Frame &frame) override;  // paint frame.repaint into frame.pixels
window.request_frame();                   // calls both once the monitor is ready
```

- **Nothing changed, nothing sent.** Without damage there is no commit and no frame callback.
- **One buffer when idle.** A second one exists only while a window changes, and goes a few seconds later. Old parts of a buffer are copied from the one on the screen, so owners only paint what they reported. With `Buffers` the GPU can take the place of shared memory. It may ask for a larger area.
- **Room for shadows.** `around` in the options is room for a shadow outside of the content. Sizes, margins, reserved space and popups all count from the content, only `size()` and the picture include the room. If just the room changes, the window sends everything together with the next picture, without waiting for the compositor. Positions of the pointer and of fingers count from the content as well, so nothing changes for them. For that, the window notes when the compositor begins to count from the new place. While a button or finger is down, the room above and to the left stays as it is, because some compositors go on counting from the old place. If a layer window has popups, they ask for their new places first (`LayerWindow::move_popups_first()`), and then everything moves in the same frame. At fractional scales the room is rounded up to whole real pixels.
- **Changes in any order.** The owner may hide or destroy windows in every call, except that `prepare()` and `paint()` may only hide. `closed()` always comes from the loop, never from inside `hide()`.
- **Nothing blocks.** `Connection::connect` returns at once, and `on_ready` follows. If the compositor is gone, `on_lost` says why.
- **Last words.** Compositors drop what they have not read when a program is gone. A part that must be heard, such as `MonitorPower`, says so, and then the connection waits for an answer at its end, for a second at most.
- **`KeepAwake` has a window.** Compositors only respect an idle inhibitor whose window can be seen, so it shows a single transparent pixel.
- **Protocols, not names.** `connection.supports(Protocol::layer_shell)` tells what works. Nothing asks which compositor is running, except for what no protocol tells: `desktop` uses the sockets of some compositors, and `Screen::popups_lose_keyboard()` works around a fault of Sway.
- **Keys of a popup** arrive at different windows: labwc and Seaside send them to the popup, Sway and niri to the bar or panel it belongs to, and to another program if that has no keyboard. So `LayerWindow` borrows the keyboard before such a popup appears, and `Seat` passes keys and input methods on to the innermost popup that wants them. Owners never notice the difference.
- **Keyboard on demand** is asked for only after the first frame of a bar or panel, because niri gives the keyboard at once to a new window that wants it on demand. What works on which compositor is in [Compositors](compositors.md).
- **The keyboard costs memory**, about 400 KiB for the layout, so it is only loaded while one of our windows has the focus.

Other parts bind their own protocols with `connection.bind<T>()`.

## The GPU

A graphics driver costs more memory than the rest of a small bar, so Minnow draws on the CPU and only loads a driver for what a config asks for: a shader, blur inside a window, or a live picture of another window.

| In `src/gpu` | Job |
|---|---|
| `gpu` | Loads and unloads the module, and remembers why |
| `window` | `WindowBuffers`, for windows that draw with the GPU |
| `live_window` | `LiveWindow`, what another window shows while it changes |
| `module/` | `minnow-gpu.so`, opened with `dlopen`. Nothing else may link EGL, OpenGL or GBM |

- **There is always a reason.** Whoever needs the GPU holds a `Gpu::Use` with a feature and a place in the config. `Gpu::reasons()` and `explain()` answer why the driver is loaded: "a shader (bar.lua:12)".
- **It comes with the first frame and goes when it is quiet.** A few seconds after the last change, `WindowBuffers` lets go of everything except the picture on the screen, which the compositor keeps. A `LiveWindow` that nobody has looked at for as long keeps only its pixels. The driver follows 30 seconds later. A config can change these times. If it is needed again soon after that, it stays longer the next time, up to an hour.
- **Not everything can be unloaded.** AMD's driver takes 20 to 32 MiB. After unloading, about 4 MiB stay, mostly LLVM. After 16 times the module stays as well, which is 3 MiB more, and only the driver in it is closed. Each time takes a little of a reserve that a process has only once.
- **The CPU can always take over.** Without a driver, after three resets of the GPU, or with a broken shader, the window is drawn without the effect, and `Connection::on_problem` says why, once for all windows. If the compositor cannot use pictures of the GPU, it gets copies.
- **Shaders are limited to what compiles quickly,** because everything waits for it: 20,000 words and signs once macros and functions are where they are used, which a config can change. `macros.hpp` counts them first.
- **A window changes sides by itself.** `ui::Tree::needs_gpu()` says after each update whether something in it needs the GPU. Then `shell::View` gives the window `WindowBuffers` and draws through `WindowEffects`, the shell's `ui::Effects`. When it is over, the window gets shared memory again. `shell::Graphics` holds the `Gpu` for all windows, and does not exist before one needs it.
- **Without the GPU there is `State::fallback`.** It is a state like `hover`, set by the tree and not by the config, for elements that need the GPU and cannot have it. The lock screen and `minnow shot` always say `Tree::set_gpu(false)`.
- **A frame can be given up.** The owner may hide a window while it paints and go on drawing. Nothing that it draws from then on has an effect.
- **Everything from a `Device` goes before its `Use`,** because its code is gone after unloading. The module exports a single name, see `module/exports.map`. Others could keep it from being unloaded.
- **Blur reaches further than its box.** The result depends on `blur_reach()` pixels around it, so either all of that is damaged or nothing in it.

The shaders repeat the formulas of `shade.hpp`, and every test picture is within 2 of 255 levels of `Raster`. Lines and arcs use the same code as `Raster`, which draws a mask for them. Images that get more than 64 times smaller are only sampled here and there.

On a Radeon 8060S with Mesa 26.3.3, two neighbouring pixels of an image stay undrawn in about one of a thousand pictures. The shader is right, and more of them are lost with `AMD_DEBUG=notiling`, so it is probably the driver or the card, but that is not proven. The tests that compare exactly on a card accept four such pixels.

Tests use the software renderer of the driver, which works everywhere and never disturbs what is on the screen. With `MINNOW_TEST_GPU=1` they use the graphics card:

```sh
MINNOW_TEST_GPU=1 meson test -C build gpu gpu-desktop
```

## Still pictures of windows

`window.picture` is `"picture:IDENTIFIER"`, a source of `ui.image` like a file. The CPU does everything, so it never needs the GPU.

| In `src` | Job |
|---|---|
| `wayland/capture` | `Capture`, one picture of one window over ext-image-copy-capture, in shared memory |
| `shell/window_pictures` | `WindowPictures`, one queue for all elements that show a window |

- **It exists only while it is used.** `shell::Pictures` creates `WindowPictures` for the first request, and it binds the window list only while somebody shows a picture. Without the protocols, nothing is created and `State::fallback` counts.
- **Small at once.** Each picture is made as small as its element as soon as it arrives, and the whole window is let go. Elements that show the same window in the same size share one `Small`.
- **Memory has a limit.** `window_pictures.memory` counts the small pictures and the whole windows that are being taken. `Capture` asks `Allow` before it maps a buffer, and waits for `go_on()` if the answer is no. One capture may always run.
- **Nothing runs unseen.** `refresh_every` takes a new picture only once the last one was drawn (`Shown::seen`), so a lock screen, a monitor that is off or a list scrolled away stops it.
- **Lost pictures fall back.** An element whose window gives no picture keeps it in `PicturePart::window` while it shows `fallback`, so a later picture can still end the fallback. The lock screen and `minnow shot` never call `Pictures::set_connection()`.

## Text

`Engine` in `src/text/text.hpp` turns text into a `Layout`, which can draw itself and answer questions about carets and selections. A `Layout` never changes. Make a new one when the text, the style or the room for it changes; for a label that takes about a microsecond.

| File | Job |
|---|---|
| `unicode`, `bidi` | Unicode's rules for characters, words, line breaks and right-to-left order. The tables come from `tools/generate-unicode` |
| `finder` | Asks Fontconfig which font file fits a style or a character |
| `font` | Opens font files and remembers which one shows which characters |
| `shaper` | Splits text where font, script or direction change, and lets HarfBuzz turn it into glyphs |
| `glyphs` | Draws glyphs with FreeType and keeps the pictures, up to 768 KiB. More only while it is on the screen, such as a grid of emoji |
| `engine`, `layout` | Lines, shortening and alignment, then drawing and carets |

Three things may look odd. The first two save memory:

- **Fontconfig runs in a child process.** It leaves about 0.5 MiB behind when it is unloaded, and nothing when the process ends. The child starts when a font has to be found and ends at the next `draw()` or `shrink()`. Only if it is needed again within two seconds, it stays a little longer. If it does not answer within two seconds, for example because a network drive is gone, texts are shown with the fonts that are known. When the answer comes, `Engine::on_outdated()` tells the shell, which lays out everything again.
- **FreeType has its own small allocator.** What it needs while drawing would otherwise leave holes in the heap.
- **Fonts are checked before they are used.** Their files are mapped, not read, so somebody who writes to one could end Minnow with a SIGBUS. `FontBook::check_files()` notices it before the next text and opens the font again. It asks once every few milliseconds, and again after waiting for Fontconfig, so only a font that is cut off at the very moment of drawing is still a danger. A signal handler would not help much there: HarfBuzz and FreeType trust what they checked before, and other bytes in the same place are as bad as missing ones. Texts that were already laid out lose letters then. They are laid out again as well.

`tests/budget/text_memory.cpp` holds the accepted memory of each step, from a Latin bar to Chinese and Arabic.

## The shell

`src/shell` is `minnow` itself. It adds no features of its own, it connects the other parts.

| File | Job |
|---|---|
| `shell` | Owns everything, reloads the config, answers `minnowctl` |
| `config` | One config: its Lua state and its windows. During a reload there are two |
| `windows` | The `WindowHost` of the scripts. Decides which window is on which monitor |
| `scene` | The elements of one window. Exists without a window, so a new config can be tried |
| `view` | A window that shows a scene: passes on input, draws, and lets the user close it |
| `config_view` | Views for bars and panels, popups and normal windows |
| `placement` | The size and place of each kind of window, for `config_view` and `shot` |
| `notice` | The message about a broken config. It looks as the last config that worked wants it. If there is none, or if its content fails, it uses no Lua |
| `control` | The socket for `minnowctl` |
| `ending` | SIGTERM ends Minnow, by force if something hangs |
| `activation` | Tokens that let a program bring its window to the front after a click |
| `shot`, `overlap` | `minnow shot`: draws a config into a file, with the sample values from `api/` or a file of the user, after clicking, typing and keys. `minnow.settings` is kept in memory, and what `print` writes is shown. It warns if elements cover each other by accident |

**Modules** that need more than the event loop, such as the open windows, are handed to the scripts in `Shell::start()`. They are made when a config uses them for the first time. See [adding a module](adding-a-module.md#a-module-that-needs-more-than-a-loop).

**A reload** happens when a file that the config has loaded changes, or with `minnowctl reload`:

1. `minnow check` runs on the new config, in another process. It also finds mistakes in windows that are closed. Its memory is gone when it ends. A config that makes it crash or run for more than five seconds is not loaded.
2. The new config runs next to the old one and fills its windows, but shows nothing.
3. If both went well, the windows of the new config take over those of the old one with the same `id`, kind and monitor. They keep their place on the screen and draw once. Panels that the user has opened stay open.

If anything goes wrong before the third step, the old config stays as it is, and a message says what to fix. Only at the start, a config with a small mistake is shown anyway.

**Reloads do not leak, but the heap settles.** During the first 1000, Minnow grows by about 80 KiB, for example from 852 to 936 KiB, and after 2000 it is still at 936. For a moment the heap holds two configs, and the gaps that the old one leaves behind do not fit the next one exactly.

**A lost connection:** a compositor ends the connection of a program that sends one wrong request. Then `minnow` starts over by itself, but only once in a minute. If the compositor has quit, `minnow` ends as well. Crashes are left to systemd, which gives up after five of them in a minute.

**An activation token** proves to the compositor that a program may take the focus, because the user has just clicked. If a config requires a module that starts or tells programs, Minnow asks for a token with each click and key press, so that it is already there when a handler starts a program or clicks a tray icon. The only exception is the first key press in a panel that has just opened: its token may come too late, and then the window of the program may open behind others.

**`minnowctl`** writes a line of JSON to `$XDG_RUNTIME_DIR/minnow/$WAYLAND_DISPLAY.sock` and reads one back:

```json
{"v":1,"id":1,"method":"call","params":{"name":"toggle-menu","arguments":[]}}
{"v":1,"id":1,"ok":true,"result":{"text":""}}
{"v":1,"id":2,"ok":false,"error":{"code":"unknown-method","message":"There is no method 'x'"}}
```

The methods are `reload`, `quit`, `status`, `tree` and `call`. Only the same user can open the socket. A second Minnow on the same display finds it in use and ends.

To run `minnow` from a build folder, set `MINNOW_IMAGE` to `build/src/image/program/minnow-image`, which loads pictures, and `MINNOW_DATA` to `share/minnow`, which `minnow init` copies from.

## Icons and pictures

The shell never decodes a file. `image::Cache` sends requests to `minnow-image`, which finds icons in the theme, starts one process for each picture and returns the pixels in sealed memory files. It exits 200 ms after the last answer.

- **No drive can hold up the shell.** `Cache` only asks the kernel what it remembers about a file, to notice changes. Everything that may wait for a disk or a network drive, such as opening the file or looking into the icon folder of an app, happens in the process for that picture. If its file does not come within 0.1 seconds, the next picture starts without waiting for it. After ten seconds the picture fails. At most about eight processes wait for the same drive, because not even `SIGKILL` ends them while it is gone. Other pictures from there start when one of the eight has its file. The helper runs on until such processes are gone, so that no later helper adds more. It searches icon themes itself only if all of their folders are on disks of this computer. Otherwise each icon has a process for that, too.
- **The process that decodes** has read the file before. From then on it can compute and read fonts, and nothing else: no other files, no network, no new programs.
- **Large pictures take turns.** Up to three pictures are decoded at once, each with 128 MiB of memory and 0.3 seconds of processor time, which is enough for nearly all. One that needs more starts again when no other such picture is at work, with 640 MiB and 6 seconds, which the largest pictures need on a slow computer. So files that are made to unpack to a gigabyte neither fill the memory nor hold up the others. A picture whose file comes late waits for its turn as well, so this also holds when many arrive in the same moment.
- **librsvg gets no address** for the drawing, so it refuses references to other files.
- **Drawn icons are kept** in `~/.cache/minnow/images`, at most 16 MiB. Then even librsvg is not needed. If the kernel still has such an icon in memory, the helper returns it without starting a process. If the folder is on a network drive, nothing is kept.
- **Raw pixels** from tray icons and notifications need no decoder. `image::from_raw` checks them inside the shell.
- **Pictures from other programs** have names such as `memory:5`, see `src/base/picture.hpp`. A config uses them like any other icon or picture, and never sees the pixels. If one comes as a file, it goes to `minnow-image` in a memory file and is not kept on disk.

Installing or changing icons goes unnoticed until somebody calls `refresh()`, because watching every icon folder would cost more than it is worth.

## Elements

`ui::Node` in `src/ui/node.hpp` is one element, and `ui::Tree` in `src/ui/tree.hpp` holds the elements of one window. They know nothing about Lua or Wayland: a `Host` asks for frames, passes on input and gets the events. `ui::Handle` remembers an element without keeping it alive.

**Properties** are all in one table, `src/ui/props.def`: name, kinds of value, range, which elements have it, and what a change affects. The script part reads the same table for its checks. What counts if a config says nothing is in `src/ui/defaults.toml` and nowhere else. `ui::Defaults` holds what a config changes with `ui.defaults`. Setting a property only marks what has to be done. Nothing is measured, arranged or painted until the window is about to draw a frame, and a hidden tree does nothing at all.

**States** such as `hover` and `pressed` are partial sets of properties. If several apply, the last in this list wins: normal, `hover`, `focused`, `pressed`, `disabled`, `enter`, `leave`. Handlers and properties that change how an element reacts, such as `focusable`, have no states, and only `disabled` can change `visible`. Otherwise an element could switch itself on and off forever.

| File | Job |
|---|---|
| `node`, `props`, `value` | Elements and their properties |
| `tree` | Frames, focus, what has to be drawn again |
| `layout` | Yoga, sizes of texts, whole pixels |
| `paint` | Draws elements on a `Canvas` |
| `input`, `scroll`, `animate` | Pointer, touch and keys, scroll areas and lists, transitions |
| `edit`, `edit_buffer` | Text entries and their history. Passwords are in a `Secret` from `base` |
| `dump` | The tree as JSON for `minnow tree --json` |

Good to know before changing something:

- **Edges are rounded, not sizes.** Neighbours share an edge, so there is never a gap between them, at any scale. Borders and separators are whole pixels and at least one.
- **Elements can go away while they are in use.** Hiding, removing or disabling one ends its presses and drags at once, and the first two also take the focus away. The handlers for that run with the next frame, because they can change anything and must not do so in the middle of another change.
- **What is drawn depends only on whole pixels.** An element that keeps its box does not have to be drawn again. `tests/unit/ui/tree_test.cpp` changes elements at random and compares every partial redraw with a full one.
- **A list only has the rows that can be seen,** and a few more. It guesses the height of the others. That also counts for a list inside of scroll areas, which is as high as all of its rows. `limits::list_rows` is the most that exist at once.
- **A password** exists once, in memory that is never swapped out, is not copied to other processes and is wiped after use. `text()` is empty and events do not contain it. A config gets a number that means it while `on_submit` runs. `password_for` ties it to one object, and `Elements::password()` refuses all others.
- **A text with parts is still one element with one layout.** `Value::parts` holds the letters and a list of `StyledPart`, and a text without styles stays a plain string, which costs nothing more. A click runs what a part does only if a part that does the same is under the pointer when the button goes down and when it goes up: a link can consist of several parts. `script/text_parts` reads the tables from Lua.
- **Elements can be nested 256 deep.**
- **Yoga is not a browser:** with `aspect_ratio` and `min_width`, it computes the height before `min_width` applies.
- **Our second patch for Yoga,** `content-sizes.patch`, brings it nearer to browsers where configs ran into the difference: a row that is as wide as its content has room for elements with a `basis`, its texts wrap as they will in the end, and an element with `shrink = 0` and `basis = 0` keeps its content. For other elements Yoga has no smallest size, as if browsers had `min-width: 0` everywhere.

A button with its own style and a label takes about 900 bytes on screen and 300 in a hidden window. The largest part is Yoga's node with 416 bytes. That is after `smaller-nodes.patch` in `subprojects/packagefiles/yoga`, which gives a node room for only the sizes it has measured. Another 100 bytes could be saved there by leaving out edges and callbacks that Minnow does not use, but the patch would be harder to carry to a new version. `tests/bench/ui_bench.cpp` measures memory and speed.

## Reactive values

A property in a config can be a value or a function:

```lua
ui.text { function() return (battery.percent or 0) .. "%" end }
```

Minnow runs the function once and remembers what it read. When `battery.percent` changes, it runs that function again and updates that one property. It never rebuilds the whole tree.

In C++, everything that can be read this way is a `Source` with numbered fields, from `src/base/reactive.hpp`. Services call `changed(field)` when a field got a new value. Functions that read are `Effect`s. Changes are collected, and each effect runs once per loop turn, before drawing.

- A `Service` is a source that starts when its first reader comes and stops five seconds after the last one has gone.
- A `Computed` is worked out when someone asks for it. Its readers run only if the result is different.
- A `Scope` owns effects, timers and other scopes. When a popup or a list row goes away, its scope ends everything in it. A paused scope reads nothing, which is what happens inside elements that are not visible.

## Services

A service in `src/service/` knows nothing about Lua. `NAME_module.cpp` connects it to the description in `api/NAME.toml`.

- **Load and temperatures** have no event to wait for. `System` measures each value only while someone reads it, and as slowly as its readers allow. It opens only the files it needs, and keeps them open.
- **Sound**: `libpipewire` is loaded when a config first reads the volume, and unloaded afterwards. Programs that play are followed only while something reads the list of them.
- **Apps** are read when a launcher opens and forgotten when it closes. This is faster than it sounds: 300 apps take 4 ms. Each folder is listed by itself, so that one on a dead drive only hides its own apps.
- **Settings** never let a default replace a saved value because their file came late. After `get` had nothing to tell, `set` fails until the file has been read. If something in it was missed, the shell loads the config again. It also does that if the config has not loaded because it could not save something.
- **Passwords for programs** come from polkit, which asks one agent in each session. `Admin` is that agent while something reads `prompt`. Then it also starts polkit, as the second exception to the rule that reading never starts a service, after UPower: the prompts are something Minnow offers to others, and without polkit the first one would fail. `PolkitHelper` passes the password on to polkit's own helper, which asks PAM. `Admin` starts it only for an answer, because PAM counts a conversation without one as a failed login. **Never try this with your own account:** tests use a helper of their own, and the real one is only for a virtual machine.
- **Brightness** writes to `/sys` if it may, and otherwise asks logind.
- **Locking**: `ScreenLock` starts `minnow-lock` with `Process::Options::stays`, so that it goes on without Minnow, and gives it a scope of its own like a launched program. logind is asked only if a config sets `before_sleep` or follows its requests.
- **Idle**: the compositor keeps the time. Watches with the same time share one timer, also those of the old and the new config during a reload, so a reload while nobody is there changes nothing.
- **Monitors** stay off when a program that has turned them off crashes. So the module leaves a file, `$XDG_RUNTIME_DIR/minnow/DISPLAY.asleep`, while they are off, and the next Minnow turns them on.
- **Bluetooth** never starts BlueZ. The search belongs to the list of devices nearby (`Bluetooth::Nearby`), so it ends a few seconds after nothing shows that list, and after `discovery_limit` at the latest. Their signals change many times a second, so changes are collected for 100 ms while the list is shown.
- **Pairing questions**: `BluetoothAgent` is BlueZ's *agent* only while something reads `prompt`, and the default agent only if the config asks. BlueZ makes the first agent its default by itself, and the next one when the default goes away, so questions that no pairing of Minnow has begun are refused unless the config wants them. A question that nobody answers is refused when `answer_limit` is over, so nothing pairs without a yes. While nothing reads `prompt`, `pair()` gets no agent: BlueZ then asks its default agent, or pairs without asking where the device allows it. BlueZ waits 60 seconds for an answer, asks one question at a time, and sends `Cancel` only for the one it waits for. A code to show (`DisplayPasskey`, `DisplayPinCode`) is answered at once, because the device can only go on after that. It ends when the device is paired, the pairing fails, or the user refuses it, which sends `CancelPairing`. Device names are cleaned with `clean_honest_line()`, which also takes out what turns the direction of text.
- **Programs** that a config starts end with the scope they were started in, together with everything they started. An `Object` learns its scope through `belong_to()`. They are also in the systemd service of Minnow, so nothing of them is left after a crash.
- **Launched programs**, with `apps.launch` or `process.launch`, are on their own. `AppScopes` asks the systemd of the user to move each one into a scope of its own, `app-minnow-NAME-PID.scope`, once it runs. Nobody waits for that. Without such a systemd, the program stays where it is.

## Descriptions in `api/`

Every function, element, property, field and event a config can use is described once, in a TOML file in `api/`. `tools/generate-api` turns the descriptions into:

- the table the script engine checks every call against, including "did you mean" suggestions,
- the enums and names the C++ code uses,
- type hints for the Lua language server in `share/minnow/library`,
- the reference in `docs/reference/`, and in one file in `share/minnow/reference.md`, which `minnow doc` reads,
- a test that checks every piece of Lua code in the docs.

`tools/generate-api --docs` writes the reference and the hints. Run it after every change in `api/`, and after a merge that touches it: conflicts in generated files never have to be solved by hand.

A description without an implementation, or an implementation without a description, fails the build or a test. Never write reference docs by hand.

### Style of the API

- **The Lua of the user decides everything** about looks, layout, times and formats. The code never fixes a color, size, position, delay or text format. It is an option with its default in `src/ui/defaults.toml`, and `ui.defaults` can change it. Services give plain values such as numbers and states, and never finished text for people: a text comes from a format or a function in the config.
- One word for one idea, everywhere. A monitor is never also a screen, output or display.
- `snake_case` names. No abbreviations except `id`, `cpu` and `url`.
- Sizes are logical pixels. Durations are seconds, as in Lua's own `os.time`. Levels such as volume, brightness and charge are `percent`, from 0 to 100. `opacity` is 0 to 1 as in CSS. Angles are degrees.
- Colours are `"#rrggbb"` or `"#rrggbbaa"`.
- Layout properties have their CSS flexbox names, with underscores.
- Options are always named, in one table. Unknown names are errors that suggest the right one.
- Events are options that start with `on_`.
- Reading something that does not exist, such as the battery of a desktop computer, gives `nil` or `available = false`, not an error.
- An object that is gone, such as a closed window, answers with a clear Lua error. It never crashes.
- The same error of a handler is reported every five seconds at most, because `on_drag` can run a hundred times in a second. Code that runs by itself, such as `text = function() ... end`, reports the same error once.

### What a config looks like

```lua
local ui = require("minnow.ui")
local time = require("minnow.time")
local battery = require("minnow.battery")
local workspaces = require("minnow.workspaces")

ui.bar {
  id = "main",
  position = "top",
  height = 32,
  background = "#181820e6",
  content = function(monitor)
    return ui.row {
      padding = { 0, 12 }, gap = 8,
      ui.each {
        items = function() return workspaces.on(monitor) end,
        key = "id",
        function(workspace)
          return ui.button {
            workspace.name,
            background = function() return workspace.active and "#5080d0" or "#00000000" end,
            on_click = function() workspace:activate() end,
          }
        end,
      },
      ui.spacer(),
      ui.text { function() return time.format("%a %d %b  %H:%M") end },
      ui.spacer(),
      ui.text {
        visible = function() return battery.available end,
        function() return (battery.percent or 0) .. "%" end,
      },
    }
  end,
}
```

| Module | Has |
|---|---|
| `minnow` | `state`, `computed`, `watch`, `after`, `every`, `command`, `log`, `reload`, `quit` |
| `minnow.ui` | Windows (`bar`, `panel`, `popup`, `window`) and elements |
| `minnow.time`, `windows`, `workspaces` | The desktop |
| `minnow.battery`, `brightness`, `audio`, `network`, `bluetooth`, `media`, `tray`, `system`, `power`, `admin` | The computer |
| `minnow.idle`, `lock`, `monitors` | Nobody there: lock the screen, turn the monitors off |
| `minnow.process`, `files`, `settings`, `apps`, `clipboard`, `notifications` | Building blocks |

`require` starts nothing. A service starts when one of its fields is first read inside something visible.

## Running a config

`script::Engine` runs the files of a config and reports everything that is wrong as a `Problem`, with file, line, column and a suggestion. It never throws, and a mistake in one function stops nothing else.

No config can hang Minnow or take all memory, whether by mistake or on purpose. What goes over a limit is stopped and reported:

| Limit | For |
| --- | --- |
| Half a second of processor time | One call of a function |
| Two seconds of processor time | Everything that is made in one go, such as the content of a window |
| 50000 elements, 100 levels | The same. The message names the element that is inside of itself |
| 100000 elements | All windows together |
| 64 MiB | All values in Lua |
| 16 MiB | Data that a module keeps, such as `minnow.settings` |
| 0.1 seconds | The pause between timers that start each other again and again |
| 200 nested calls through C, or three quarters of the C stack | Functions that call themselves through metamethods, `pcall`, `gsub` and the like. Our patch to Lua watches the stack too, because frames are much larger in builds with sanitizers |

A C++ function that loops as often as a config says must have a limit too, because only Lua code can be interrupted. `tests/support/runaway.hpp` has the configs that once got past the limits.

- `Modules` holds what `require("minnow...")` finds. It outlives the engine, so that a reload keeps services running.
- `Elements` turns the tables of the config into elements. Give it to `ui::Host`: `handle()` and `fill_row()` run the right function of the config.
- `WindowHost` is implemented by the shell. It hears about every window that the config describes, and about changes once per loop turn. `Window::fill()` puts the content into a tree and keeps it up to date until the returned `Content` is destroyed.

`script::check_file()` is `minnow check`. It runs the config with the sample values from `api/`, fills every window, and tries both sides of each condition and every handler. A closed window is filled when a handler opens it, because the handler may first set what the content shows. If none does, it is filled at the end. What handlers set before they open it is missing then, and nobody knows which values that are. An error stops a reload, so one that such a value can cause is only a warning: Lua or an option got `nil` or a boolean, or the config itself called `error` or `assert`. Everything else stays an error, such as unknown names, wrong options and errors of syntax. Nothing outside of Minnow changes. Then it does the same as if there was no battery, no network and so on, and warns about what fails then. All of this takes three seconds of processor time at most. The program runs it with `script::check_apart()`, in a process of its own: if a config still crashes that process or keeps it busy, the answer is an error with the line that was running. Only the check sets `Engine::Options::rehearse`, which tries handlers and both sides. A picture of `minnow shot` runs only what the user asked for. `script::use_samples()` replaces sample values for `minnow shot --samples`. `script::find_doc()` and `script::init_config()` are `minnow doc` and `minnow init`.

### What a config cannot change

Looks, layout, times that can be seen and formats belong to the config: `src/ui/defaults.toml` has the fallbacks, and nothing else in C++ may hold one. What is left are limits that protect the computer or the user, and work that nobody sees:

| Fixed | Why |
| --- | --- |
| The limits above, those in `base/limits.hpp` and the sizes of caches | No program and no config can use up the memory |
| A click counts for 1 second as the reason to open a menu | Later, a menu could take the keyboard while the user types elsewhere |
| 5 attempts, 1 second apart, to show a window that the compositor closed. They count anew after 60 seconds | Minnow and the compositor must not fight |
| 1 to 64 seconds before a reload that the config asks for by itself, while something is wrong with it. The time doubles while new mistakes come up, and handlers, commands and changed files do not wait | The message about mistakes is made by the config too. If it asked for a reload, that would never end |
| 8 moves of the focus by handlers that answer each other | They would never end |
| A shortened text ends in at most 16 characters of `shorten_text` | It is made again for each text that does not fit |
| A text has at most 10000 parts with a style, 20 inside of each other, and 1 MiB of letters | A table can contain itself |
| At most 32 bytes of `password_character` | They are repeated for each letter of a password |
| In the order of the apps, a start counts half as much after 14 days | It only decides which app comes first |
| How long a program may take to answer: 2 to 90 seconds | One that hangs must not hold up the others. `on_done` gets `"timed_out"`, `"no_answer"` or `"unavailable"` |
| Changes of other programs are collected for 10 to 150 milliseconds | One that changes something all the time must not keep the processor busy |
| A list keeps 4 rows out of sight, and letters are made 64 pixels before they are seen | It saves work and does not change the picture |

## The lock screen

Three processes, each with as little as possible to do:

| Process | Job |
| --- | --- |
| `minnow-lock`, the supervisor | Starts the one below, and starts it again if it crashes or hangs. Does nothing else |
| its child, the lock screen | Asks the compositor to lock, draws, takes the keys and keeps the password in a `ui::Secret` |
| `minnow-auth`, one for each attempt | Gets the password through a pipe and asks PAM. Its modules can be anything, so they get a process that is gone a moment later |

- **Hidden first.** The request to lock is sent before the config, the fonts or a picture are read.
- **It stays locked.** Compositors keep the session locked when a lock screen goes away. So the supervisor does not have to be fast, only certain: once a run has asked for the lock and ended without an answer, it always starts another one. After the first crash there is only the plain look of `built_in_look.cpp`, never `lock.lua` again.
- **A look that hangs is replaced.** The lock screen sets a timer (`Run::busy`) when it wakes up and stops it before it sleeps, and only the supervisor waits for that timer. If one turn of the loop takes longer than 5 seconds, the supervisor kills the lock screen. Nothing wakes up for this. A process that waits for a network drive cannot even be killed, so the supervisor keeps a copy of the connection to the compositor and shuts that down. If the plain look hangs as well, the next one leaves out everything from the home folder, such as fonts and compose sequences. That one has no limit, because nothing could take its place.
- **The config only sees `Status`**: how many letters there are, never which. It gets no keys and no clicks. What it draws is made opaque.
- **Nobody is waited for.** Messages that nobody reads are lost (`complain.hpp`).
- **PAM decides how fast somebody can try.** Its delay after a wrong password must not be skipped, so an attempt that has the password goes on after Escape, and only its answer is ignored. An attempt without one ends at once, and no module hears of it, because `pam_faillock` would count it.
- **Others can see the lock.** Once the desktop is hidden, the supervisor listens on a socket, `$XDG_RUNTIME_DIR/minnow/DISPLAY.lock`, and never accepts anybody. Whoever can connect, or finds its queue full, knows that the screen is locked, and the kernel hangs up when it is over, also after a crash. A file could not do that: it stays, or it looks unlocked too early. The supervisor closes the socket as soon as the desktop can be seen again, or when the compositor is gone, and no lock screen keeps a copy, because one that hangs could outlive the lock.
- **`--unlock-fd`** is for whoever started it. The end of that program unlocks nothing.
- **Closed to other programs.** Both programs are installed with mode 0711, so that the kernel lets nobody else of the same user look into them, and switch off core dumps. Libwayland still has the codes of the last keys in its buffer, and PAM modules make copies of their own.

Tests never use the PAM files or accounts of the computer: `tests/support/fake_auth.cpp` takes the place of `minnow-auth`, and `test-minnow-auth` reads PAM files from a folder of the test.

## Tests

- **Unit tests** in `tests/unit`, one file per source file, with GoogleTest.
- **Memory errors**: `meson setup build-sanitize --buildtype=debug -Db_sanitize=address,undefined -Dcpp_rtti=true`, then `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 meson test -C build-sanitize`. Without `cpp_rtti`, casts to the wrong class go unnoticed.
- **Pictures**: `tests/support/picture.hpp` compares what a test draws with an accepted picture in `tests/pictures`. Run the test with `MINNOW_UPDATE_PICTURES=1` to accept a change, and look at the picture before you commit it. `tests/pictures/scenes.hpp` has scenes that every `Canvas` must draw alike. Drawing tests also compare with Cairo and Pango, which only the tests link.
- **Speed**: `tests/bench` has programs to run by hand from a release build.
- **Integration tests** in `tests/integration` run real compositors without a screen: sway and labwc through wlroots' headless backend, and niri inside a headless sway. `tests/support/desktop.hpp` starts them, moves the pointer, changes monitors and takes pictures.
- **A compositor inside the test**, in `tests/support/compositor.hpp`, for everything that needs exact control. It checks clients as strictly as real ones, and also finds wrong damage and writes to buffers that are in use.
- **Budgets**: `tools/measure` runs a program for a while and reports its own memory, threads, open files and wakeups. `loader_kib` is the part that the loader fills at start: it writes the address of every virtual function, and of everything else that a constant table points to. Each process pays for that, even for modules that its config does not use, so tables of names use `ShortText` from `src/base/short_text.hpp`. Pages of files, such as fonts, are listed separately and have no limit, because the kernel can drop them. `tests/budget/budget.json` holds the accepted numbers. A higher number fails the test until the file is changed, together with the reason in the commit message.
- **On Seaside**, in a [virtual machine](../tools/vm/README.md): `tests/vm/run N` installs a release build in machine N, starts it as a service, and uses it like a person would: clicks, keys, two monitors with different scales, a tray icon, blur. It leaves pictures in `build-release/tests/vm/pictures`. Look at them, because a bar can pass every check and still look wrong.
