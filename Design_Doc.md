# Minnow design doc

Minnow is a desktop shell you script in Lua: bars, taskbars, menus, launchers, notifications. It is written in C++23, built for Seaside first, and uses as little memory and power as possible. **Status:** Seaside steps 1 to 6 and 8 are done and merged into its local `main`, not pushed. Steps 7 and 9 are being built. Minnow's base is in its local `main`, and its parts are being built on their own branches. Updated 25 December 2026.

**Order of work:** Seaside changes (Part 1), then Minnow (Part 4), then both tested together. **In a hurry?** Read [the short version](#part-6-the-short-version) at the end.

---

# Part 1: Seaside changes, done first

These exist so Minnow can work well, but all except step 4 help any shell on Seaside. File names below are in the Seaside repo, checked at commit `455abec` (v2.2.1).

**What works today:** bars, launchers, notifications and wallpapers through layer shell; window thumbnails; switching workspaces and changing settings through Seaside's IPC.

## 1.1 The steps, in order

**All nine steps are done and released in Seaside 2.3.0 (29 December 2026).** What is left is trying them on real hardware, together with Minnow.

| Step | Change | Size | Minnow needs it for |
|---|---|---|---|
| 1 (done) | Focus any window by ID, and remember which windows want attention | Small | Taskbar |
| 2 (done) | Standard window list (`zwlr_foreign_toplevel_management_v1`) | Medium | Taskbar on every compositor |
| 2b (done) | Recognise sandboxed apps (`wp_security_context_v1`) | Small | Keeps shell powers away from Flatpak apps |
| 3 (done) | Standard workspaces (`ext_workspace_v1`) | Medium | Workspace buttons on every compositor |
| 4 (done) | Fill the gaps in Seaside's own IPC and document it | Medium | Live titles, and linking windows to workspaces and thumbnails |
| 5 (done) | Idle notifications (`ext_idle_notify_v1`) | Small | Dimming, auto-lock |
| 6 (done) | A setting that lets overlays show above fullscreen windows, off by default | Small | Volume and notification popups |
| 7 (done) | Blur behind bars and panels (`ext_background_effect_v1`) | Medium | Blur without loading the GPU in Minnow |
| 8 (done) | Remove the 100 ms timer | Medium | A desktop that truly sleeps |
| 9 (done) | Session lock (`ext_session_lock_v1`) | Large | Lock screen |

Step 1 comes first because steps 2 to 4 all use it. Lock comes last because it must also block everything the earlier steps add. Each addition gets its own branch, with tests and documentation, and is merged when it passes.

wlroots 0.20.2 already has helpers for steps 2, 3, 5 and 9. It has none for step 7, so Seaside writes that protocol itself.

## 1.2 What each step involves

### Step 1: focus by ID, remember attention
**Status:** done and merged. All headless tests and the VM checks in 1.4 pass.

- **Command:** `seasidectl window focus 42`, or the IPC method `action.window_focus` with a `window_id`.
- **What it does:** shows the window's workspace or the scratchpad if hidden, moves to its monitor, raises it and gives it the keyboard. It also takes the keyboard back from a panel, unless the panel asked for exclusive use, so clicking a taskbar button for the window you were already in works.
- **Special cases:** a pinned window stays on the workspace you are looking at. A window behind a fullscreen one comes to the front, like Alt+Tab.
- **Attention:** each window row now has an `attention` flag. It turns on when an app asks for attention, and off when the window gets the keyboard or closes. `window.changed` reports both.
- **For steps 2 and 3:** call `Desktop::focus_window` (`src/desktop.cpp`) directly. Do not write a second set of focus rules.

### Step 2: standard window list
**Status:** done and merged.

- **Where it is:** `WindowList` in `src/window_list.cpp`. `sync()` runs after every projection and sends only what changed. Titles and app IDs arrive separately through `Desktop::on_metadata`, which step 4 can use too.
- **What taskbars see:** title, app ID, parent, monitor, and whether a window is active, maximized or fullscreen. A window on a hidden workspace belongs to the monitor that owns the workspace.
- **What they can do:** focus, close, and turn maximize or fullscreen on and off. Repeating a request changes nothing. Seaside has no minimize, so that request is ignored.
- **Active follows the keyboard:** while a panel holds the keyboard, no window is active. Minnow's taskbar must not treat that as "no window open".
- **Security:** only programs running as the same user can use it. Sandboxed apps and apps started with `launch --workspace` cannot, see step 2b.
- **Monitor removal order:** `Desktop` must drop a monitor before `OutputCapture` does, because capture also deletes the monitor's public entry. The other way round, taskbars are never told that a window left it. Only the VM test caught this, so keep testing unplugging there, for workspaces too.
- **For steps 3 and 9:** taskbar requests are refused while the session starts or stops, through the `accepts_requests` check given to `WindowList`. Workspaces should use the same check, and so should the lock screen.

### Step 2b: recognise sandboxed apps
**Status:** done and merged. Added because Flatpak apps could use every protocol, including screen recording, background clipboard access and the virtual keyboard.

- **How:** Seaside offers `wp_security_context_v1`. Flatpak uses it by itself to mark its apps' connections. The access check is `session_global_visible` in `src/output_capture.cpp`.
- **Allow-list, not block-list:** sandboxed apps get only the protocols in `ordinary_app_globals()` and `sandboxed_app_globals()`. Everything added in later steps is hidden from them without extra work.
- **Don't add shell protocols to those lists.** Workspaces, idle, lock screen, blur and capture are for Minnow and other trusted programs.
- **Minnow must run outside a sandbox.** Inside a Flatpak it would get no bars, window list or capture on any compositor that does this.
- **Not covered:** apps with X11 access, and sandboxes that pass on the normal Wayland socket, such as a plain `bwrap` command.
- **Who is who:** step 4 reports the sandbox's app ID for each window. Unlike the ID an app sets itself, it can be trusted, so Minnow can mark sandboxed windows.

### Step 3: standard workspaces
**Status:** done and merged.

- **Where it is:** `WorkspaceList` in `src/workspace_list.cpp`. `sync()` runs after every projection and sends only what changed. It also runs when a window asks for attention, because nothing on screen moves then and no projection follows.
- **What bars see:** one group per monitor, each with that monitor's own workspaces 1 to 10. An unplugged monitor's group and workspaces go away, and with no monitor there are none. (Until Seaside's per-monitor workspaces, two monitors split one set of ten, 1 to 5 and 6 to 10.)
- **States:** *active* means shown on its monitor, so with two monitors two workspaces are active. *Urgent* means a window on it wants attention.
- **What they can do:** switch to a workspace, exactly like `seasidectl workspace N --monitor OUTPUT_ID`. Create, remove, move and deactivate are not offered and do nothing.
- **Order for sorting:** the position (1 to 10) is sent as a number too, because sorted by name 10 comes before 2.
- **Security:** the same rules and the same `accepts_requests` check as step 2. The lock screen (step 9) must refuse these requests too.

**For Minnow's workspace buttons,** seen with Waybar in the VMs:
- The first `done` after connecting can list groups that have no monitor yet. The monitors follow with their own `done`, so do not treat the first one as complete.
- A workspace can be active and urgent at once. The theme needs a colour for that.
- A monitor that is unplugged leaves its windows on the same numbers of the primary monitor. When it comes back, they go back to it and it shows what it showed before.

**What the standard cannot say,** so Minnow gets it from Seaside's IPC:
- which workspaces have windows, and which window is on which workspace
- which of the two active workspaces has the keyboard
- anything about the scratchpad. While it is open, no workspace of the monitor that shows it is active, and Minnow must not treat that as an error.

### Step 4: Seaside IPC
**Status:** done and merged. The reference is `docs/ipc.md` in Seaside.

No standard says which workspace a window is on, so Minnow gets that from Seaside's IPC.
- **Window rows gained** `output_id` (the monitor, which together with `workspace_id` names the workspace, since every monitor has its own 1 to 10), `identifier` (links a window to its live thumbnail) and `sandbox` (the Flatpak app it belongs to, or null).
- **`window.mapped` carries the whole row,** so a new window needs no extra query.
- **`window.metadata_changed`** reports a new title, app ID or icon. `UpdateLimiter` in `src/update_limiter.cpp` sends the first change at once, then at most one per 100 ms for each window, and always the last. The window lists for taskbars and thumbnails use it too. In the VM, 8 million titles in 4 seconds became 40 events, and Waybar stayed connected.
- **`events.subscribe`** takes an optional list of event names. Seaside does not even build an event nobody asked for.
- **`query.version`** returns the version and the methods and events it supports.
- **A query never leaves a listener behind.** Before answering, Seaside reports every change the answer contains. Without that, a value that changed back was never corrected.
- **`docs/ipc.md`** covers all 48 methods and 15 events. A test fails if a method, event or parameter is missing, or an example is invalid. It does not check the fields of results.

**For Minnow:**
- Subscribe first, then query, then apply events with a higher `seq`. The reference has a working example.
- Subscribe only to what the config uses, so nothing else wakes Minnow.
- Ask `query.version` at startup, and switch features off if a method or event is missing.
- When a window leaves the scratchpad, drop its old `workspace_name`. Numbered workspaces don't send one.
- A null `sandbox` does not prove an app is not sandboxed. Apps over X11 are not recognised.

**Don't:**
- query again after every event. The events carry enough.
- trust a window's own `app_id` for anything about security. Use `sandbox`.
- add a method or event to Seaside without its entry in `docs/ipc.md`.

### Step 5: idle notifications
**Status:** done and merged.

- **Where it is:** `IdlePower` in `src/idle_power.cpp`, which already handled display sleep. It feeds wlroots' ready-made helper, so both follow the same rules.
- **What counts as activity:** the user's own keys, clicks, scrolling and pointer movement, and coming back from another virtual terminal. Input from automation does not count.
- **What holds it back:** a visible fullscreen app, or a visible app that asks to stay awake. Version 2 of the protocol also has a kind that looks at input alone and ignores both.
- **On another virtual terminal** nothing holds it back, so auto-lock still works when you leave a game or video open and switch away.
- **After the displays slept,** an app that starts asking to stay awake is ignored until the next input.
- **Security:** hidden from sandboxed apps, workspace-launched apps and other users, because it shows when someone is away.
- **Cost:** about 0.1% of one core with an 8000 Hz mouse and three programs waiting.

**For Minnow:**
- Use one notification per timeout in the config, and none if the config has no idle actions.
- Displays already sleep by themselves (`[idle]` in Seaside's config). Minnow must not switch them off a second time on Seaside.
- Dimming and auto-lock use the normal kind. The input-only kind would act during a film.
- Auto-lock itself needs step 9.

### Step 6: overlays above fullscreen
**Status:** done and merged.

- **The setting:** `render.overlays_over_fullscreen`, **off by default**. It applies at once, from the config file or with `seasidectl settings set render.overlays_over_fullscreen true`.
- **What it shows:** only the `overlay` layer. Bars on the `top` layer hide either way. A layer that takes the keyboard, such as a launcher, shows with either setting, as before.
- **The app keeps control:** a popup never takes the keyboard by itself. A game that holds the mouse pointer keeps it, so mouse look goes on under a popup.
- **Why off:** tearing and direct scanout pause on that monitor while an overlay is open, and return when it closes. Games come first unless the user says otherwise.
- **For Minnow:** volume and notification popups go on the `overlay` layer. A popup must unmap when it is not showing, because an empty, transparent overlay pauses tearing and scanout too. Sway and niri always show overlays, so Minnow's docs must explain this setting.
- **Not tested yet:** real tearing and adaptive sync, which need real hardware. In the VM, a fullscreen video went back to direct scanout after the popup closed.

### Step 7: blur behind bars and panels
**Status:** done and merged. Tested in the VM with OpenGL ES drawn by the CPU, and offscreen on the real graphics card.

- **Why it matters:** Seaside already has the GPU running. If it does the blur, a blurred Minnow bar can still be drawn on the CPU.
- **How to turn it on:** blur has to be on in Seaside's settings, with OpenGL ES rendering. Seaside announces the protocol only then.
- **Who decides:** a bar or menu gets blur only where it asks for it. A window gets it everywhere unless it names a region; an empty region means none.
- **What it costs:** a frame takes about 0.03 ms without blur, 0.24 ms with one blurred bar and 0.77 ms with 40 rounded buttons, measured offscreen on a Radeon. Nothing when nobody uses it.
- **Also fixed:** blur no longer spills past a window's edge, and narrow blurred strips are redrawn completely.
- **Known, being fixed on its own branch:** a line of old pixels can stay behind when a surface that is partly off the screen redraws. This was there before, also without blur.
- **Not explained:** one monitor in the VM once stood still for about 20 seconds during these tests. It did not happen again in ten more runs, and may not be related to blur.

### Step 8: remove the 100 ms timer
**Status:** done and merged.

- **Result:** on an idle desktop in the VM, Seaside went from 343 wakeups in 35 seconds to none. The timer is gone, and so is a check of the power profile every 3 seconds.
- **How:** each job the timer did now has its own event or a timer that fires once (`src/deadline.hpp`). Failures, new monitors and seat changes ask for one `Session::update()`.
- **Services that fail:** the pause between attempts grows from 1 second to 1 minute, and to 5 minutes for the clipboard history. After a long outage it can take that long until Seaside notices that a service is back.
- **Rule from now on:** nothing in Seaside may count on being called regularly. New work needs its own event.
- **Left as it is:** the helper from step 5 makes one system call per input event (0.14% of a core at 8000 Hz).
- **Not traced:** one wakeup in 10 seconds without any monitor.

### Step 9: session lock
**Status:** done and merged. An independent review tried to get past the lock and could not. Tested in the VM with a real `swaylock`: passwords, killing the lock screen, unplugging monitors, other consoles and suspend.

- **Limits we accept:** a program that runs as you can still stop Seaside itself, or read window titles. If Seaside is killed while locked, you land on the console it was started from, so start it with `exec seaside`.
- **Not tested:** real monitors and graphics cards, and suspend on a real computer.
- **Also found and fixed:** a crash when a drag ended together with a popup, and Seaside running out of open files because of a single app.

What it had to do:
A mistake here exposes someone's desktop, so it gets the most testing.
- **One check, blocked by default.** While locked, refuse every shortcut, IPC action, `automation.*` call, launch, activation, and request from steps 2 and 3. Anything added later is refused unless it is put on a short allow list. Allow switching consoles and turning the display on or off.
- **Input** goes only to the lock screen. This includes virtual keyboards, input methods, clipboard popups, and overlays from step 6.
- **Screen capture** shows the lock screen or pauses. It never shows the desktop.
- **Say "locked" only after** every monitor has actually shown a locked frame. The protocol requires this, and it makes "lock, then suspend" safe.
- **If the lock screen crashes,** stay locked, show a plain colour, and let a new lock screen take over.
- **New monitors** start blank.
- **Leaving Seaside:** it is started from a logged-in console, so a crash or exit while locked would land on an open shell. Block exit while locked, and test starting it with `exec seaside` so that leaving it also logs out.
- **Done when:** tests cover every item above, plus killing the lock screen, unplugging monitors and suspending. Then update `docs/support.md`, which says secure locking is out of scope.

### Left until Minnow needs them
Shortcut capture for a settings panel, keyboard layout events, and the monitor layout, display power and gamma protocols.

## 1.3 Seaside: what not to do
- **Don't add Minnow-only protocols.** Use a standard one if it exists, and Seaside's IPC if not.
- **Don't write a second path for focus or window changes.** Shortcuts, IPC and protocols all go through the same code.
- **Don't give the new protocols to sandboxed or workspace-launched apps.** Step 2b hides them by default.
- **Don't announce features that don't work,** such as minimize or creating workspaces.
- **Don't put shell features in Seaside.** Bars, menus and the lock screen's look belong to Minnow.
- **Don't start the lock step early,** and don't ship part of it.

## 1.4 How it gets tested

| Where | What it covers |
|---|---|
| Seaside's headless tests, during each step | Every step's logic, using small Wayland test clients like those already in `tests/integration` |
| VirtualBox VM, see below | The real session: login, input, several monitors, locking, crashes, and Minnow running on top. Run `session-smoke` for every step. No headless test starts the whole session, so a crash at startup only shows here |
| Seaside's offscreen tests on the real graphics card | The real driver: blur, scaling and explicit sync, with OpenGL ES and Vulkan. No window or VM needed |
| Real hardware with a real screen | Tearing, variable refresh rate, frame timing, suspend, and memory use with the real GPU driver. A VM cannot show these properly |

**The VMs** are ready. [`tools/vm`](tools/vm/README.md) creates and controls them, and can rebuild both from the Arch ISO in under three minutes.
- **Each has** 4 virtual CPUs, 4 GB of memory and two monitors that can be unplugged while running.
- **Use VM 1 by default.** The second is for when it is required: two different tests at once, comparing two builds, or a test that may break the VM.
- **Games come first:** both VMs share 4 of the 16 cores at the lowest priority. They refuse to start while a Steam game is open, unless told it is a light test. A VM set to use the graphics card never starts during a game.
- **Three ways of drawing** (`vm render N MODE`): `cpu` without OpenGL, `gl` with OpenGL ES drawn by the CPU, and `gpu` with OpenGL ES on the real graphics card. `gl` is enough for blur. `gpu` also covers apps that draw with the GPU, and direct scanout.
- **Undo:** `vm reset` returns to a clean Arch, for when a lock test goes wrong.

**Tested in the VMs so far:** the full `session-smoke` with input and display sleep, step 1 through the IPC on two monitors, step 4 with a program that follows every event and a real Flatpak app, step 5 with `swayidle`, a real video and another virtual terminal, and steps 2 and 3 with Waybar, real clicks, and monitors unplugged and plugged back in. All passed. Not covered: scrolling on the bar to switch workspaces. An app launched onto a hidden workspace with `seasidectl launch` cannot set the attention flag. That is Seaside's existing rule, not a fault.

**Packages** (Arch), installed on the development machine:

```sh
sudo pacman -Syu --needed base-devel clang meson ninja nlohmann-json rust vulkan-headers wlr-protocols
```

Seaside builds with these, including the X11 bridge. The VMs also need VirtualBox and its driver, `virtualbox-host-dkms` and `linux-headers`.

---

# Part 2: Minnow's tech stack

## 2.1 Main principle: the CPU draws, the GPU is loaded only when needed

This belongs near the top of Minnow's public docs. Suggested wording:

> Minnow draws bars, menus and popups on the CPU. It loads the graphics driver only when something on screen needs it, and `minnow check` tells you which line of your config caused that.

**Why:** a graphics driver costs more memory than the rest of a simple bar. Measured on this machine:

| | Private memory | Threads |
|---|---|---|
| Test process before loading the GPU driver | 0.7 MiB | not measured |
| After one shader and ten draws | 17 MiB | 8 |
| After shutting the GPU down again | 8 MiB | 1 |
| After also closing its libraries | 6 MiB | not measured |

The scripts behind these numbers are in [`research/measurements/`](research/measurements/).

**The CPU is fast enough.** Time to redraw with Cairo and Pango on this machine. Our own painter is faster still (2.3):

| What is drawn | Time per redraw | Buffer |
|---|---|---|
| Bar, 1920x30, everything | 0.1 ms | 0.2 MiB |
| Bar, only the clock | 0.01 to 0.02 ms | 0.2 MiB |
| Popup, 400x600 at 2x scale | 0.3 ms | 3.7 MiB |
| Full 4K screen | 1.4 to 1.6 ms | 32 MiB |

At 60 frames a second there are 16.7 ms per frame. These are simple shapes and text with fonts already loaded, and they leave out Seaside's cost of copying the buffer. Shadows, large images and slower computers will cost more.

**What loads the GPU:** custom shaders, blur inside a Minnow window, live window previews, and long-running animation over a large area.

**What does not:** rounded boxes, gradients, text, icons, short fades and slides, and blur behind a bar (Seaside does it, step 7).

**Unloading:** the first load takes 25 to 30 ms, and 5 to 6 MiB never comes back. So load late, unload after a quiet period, and never load it for a tooltip. If that leftover matters in practice, GPU drawing can move to a helper process that exits.

**The cost of this choice:** two drawing backends that must look the same. Both sit behind one small interface, and the same test images check both.

## 2.2 The stack

| Part | Choice | Why | What would change it |
|---|---|---|---|
| Language | C++23 | Decided. Shares code and habits with Seaside | Nothing |
| Scripting | Lua 5.5, built in | See 2.4 | A test showing AI agents do clearly better with Luau |
| Drawing | Our own painter, into shared memory | See 2.3 | Edges or gradients that look worse than Cairo's |
| GPU drawing | OpenGL ES, in a separate module | Lighter than Vulkan in the one comparison we found *(reported)* | Nothing found so far |
| Text | Our own layer on HarfBuzz and FreeType | See 2.3 | Failing to match Pango in tests. Pango can then take its place |
| Layout | Yoga | Same rules as CSS flexbox, which AI models know well. 274 KiB, MIT | Interfaces with thousands of elements. See 2.3 |
| Windows and input | Wayland directly, plus libxkbcommon | No toolkit to carry | Nothing |
| D-Bus | sd-bus | Seaside's code can be reused | Nothing; elogind and basu offer the same API without systemd |
| Audio | PipeWire, loaded only if used | Native volume and devices | Nothing |
| Event loop | Our own, on epoll | One thread, and it sleeps fully | Nothing |
| JSON | yyjson | Reads Seaside's window list in 2 µs, against 46 µs for nlohmann/json | Nothing |
| Icons and images | librsvg, libpng, libjpeg-turbo and libwebp, in a helper that exits | See 2.3 | Nothing found so far |
| Build and tests | Meson, GoogleTest | Same as Seaside | Nothing |

**Reused from Seaside** (MIT, same author): D-Bus (`src/session_bus.cpp`), PipeWire (`src/session_pipewire.cpp`), running commands (`src/session_commands.cpp`), file watching (`src/live_config.cpp`), and the build, test and formatting setup. The D-Bus code needs separating from Seaside's event loop first.

## 2.3 Use a library, or write our own?

**None of these libraries is slow. The heavy ones waste memory.** We built one small shell-like process three ways: Lua, a keyboard map, two bar buffers, 51 layout elements, ten buttons and six labels.

| Build | Private memory | Libraries loaded | Full redraw |
|---|---|---|---|
| Cairo, Pango and Yoga | 5.1 MiB | 42 | 0.15 ms |
| **Our painter and text, with Yoga (chosen)** | **2.4 to 2.8 MiB** | **19** | **0.09 ms** |
| Our layout as well | 2.1 to 2.5 MiB | 19 | 0.08 ms |

### Write our own

| Replaces | Why | The catch |
|---|---|---|
| **Cairo** | Twice as fast on buttons, 9 times on shadows, which Cairo cannot do by itself. The CPU and GPU can use the same formulas, so both look the same | On CPUs without AVX2, large see-through panels took 0.12 ms against Cairo's 0.05 ms. That needs hand tuning |
| **Pango** | Most of the memory saving. It brings in GLib, GIO and, through Cairo, X11. Updating a label takes 1 µs instead of 4 | **The biggest job here.** The prototype does one font on one line, left to right. See the full list below |

**What our text layer must do.** All of it is in scope, because window titles and notifications can hold any language:
- **Font fallback:** when a font lacks a character, find one that has it. Load that font only when it is first needed
- **Colour emoji,** including joined ones such as flags and families
- **Arabic, Hebrew and other right-to-left text,** also mixed with left-to-right text on one line
- **Chinese, Japanese and Korean**
- **Wrapping** by each language's own rules
- **Shortening with "..."** without cutting a character in half

HarfBuzz shapes the letters but does not decide right-to-left order or where lines may break. We wrote both ourselves from Unicode's rules, and they pass Unicode's own test files.

**The text layer is finished** and does everything in this list. What it costs in memory of its own:

| Shown so far | Memory |
|---|---|
| A bar with 12 Latin labels | 336 KiB |
| Plus one emoji | 348 KiB |
| Plus Chinese and Arabic | 600 KiB |
| After a quiet while | 128 to 220 KiB |

A clock with new text takes 1.1 µs. Thai lines do not break inside of words yet, because that needs a dictionary.

### Keep the library

| Library | Why |
|---|---|
| **HarfBuzz, FreeType** | About 0.3 MiB together. Shaping text and reading font files take years to get right, and broken fonts are a security risk |
| **Fontconfig** | Finds fonts, including fallback fonts. Use it, then unload it: about 4 ms, and the memory comes back |
| **Yoga** | Our prototype was 15 to 20 times faster, but Yoga lays out a whole bar in 0.05 ms, and replacing it saves only about 0.3 MiB. Ours matched Yoga on only 73 to 79% of random layouts |
| **librsvg** | Correct, but 4 MiB heavier than a bare program. See below |
| **Wayland, libxkbcommon, sd-bus** | Each costs 0.4 MiB or less |
| **PipeWire** | 0.6 MiB and one thread, so load it only when a script uses audio |

**Icons run in a helper that exits.** `minnow-image` draws icons and pictures, hands back the pixels, and quits, so its memory is freed. Starting it, drawing 40 icons and exiting takes 15 ms with librsvg. It has a time limit, so a broken file cannot freeze the shell, and results are cached on disk.

We tested the small alternatives on 4,517 real icons, using librsvg as the reference:
- **LunaSVG** drew 36 differently, most of them in KDE's Breeze theme.
- **PlutoSVG** got most small Papirus icons and most Breeze icons wrong.
- **Both froze forever** on one real icon, Breeze's `folder-cloud.svg`. The cause is in PlutoVG, the drawing library they share: a nearly zero-length arc becomes an endless loop. A one-line fix worked here. We have not reported it.

**Keeping our own code honest:** Cairo and Pango stay as test-only dependencies. Tests draw the same thing both ways and compare. Text goes behind an interface, so Pango can take over if ours falls short.

**Rule for later choices:** write it ourselves when the job is small and the input is ours. Use a library when the standard is large or the input comes from strangers, as with fonts, images and JSON.

The prototypes are throwaway code. They and the scripts are in [`research/measurements/dependencies/`](research/measurements/dependencies/).

## 2.4 Why plain Lua 5.5

You asked for plain Lua unless another option is clearly better. **Nothing we found is clearly better.**

| | Lua 5.5 | LuaJIT | Luau |
|---|---|---|---|
| Stops a runaway script | Yes, in under 1 ms once told to (measured) | **No**, still running after 2 seconds (measured) | Yes, built in (from its docs) |
| Catches a misspelled variable | Yes, with `global` declarations (measured) | No | Yes (from its docs) |
| Memory for a 2,000-element interface | 1.6 MiB (measured) | 1.7 MiB (measured) | Not measured |
| Plain Lua | Yes | Lua 5.1 with extras | No, a dialect |

- **Luau's real advantage** is built-in type checking. Generated type hints for the Lua language server cover most of that.
- **Ship our own copy of Lua**, so every user has the version the docs describe.
- **Stopping scripts:** set a one-shot timer when Lua starts running, and interrupt only if it fires. In our test, leaving the check on all the time made a tight loop 80 to 125% slower. The interrupt cannot stop a long call inside C++, so those calls need their own limits.

## 2.5 C++ and memory

C++ can use less memory than Rust, but the language decides little of it. The graphics driver, fonts, window buffers and caches use most of the memory, and those are the same C libraries either way. Mantle's own numbers show this: loading the GPU late took its empty setup from 37 to 13 MB *(reported)*.

**So the way to beat Mantle is 2.1, sharing one cache between windows, and loading services only when used.** C++ helps by fitting Seaside and giving full control of memory.

## 2.6 Programs

| Program | Job |
|---|---|
| `minnow` | The shell: windows, scripts, services |
| `minnow-lock` | The lock screen. Separate, so a config reload or a crash in the shell cannot unlock anything |
| `minnow-auth` | Checks passwords. Tiny, and the only part that touches PAM |
| `minnow-image` | Draws icons and pictures, then exits. See 2.3 |
| `minnowctl` | Sends commands to a running shell, with real exit codes |

### The painter and text layer live inside Minnow
They are internal libraries in this repo (`src/paint` and `src/text`), not separate projects.

- **Why:** only Minnow uses them, and their functions will change constantly at first. Separate projects would add versions, releases and breakage between repos for no gain.
- **The rule that keeps them clean:** neither may use Lua, Wayland or any other part of Minnow. They take text, shapes and a block of memory, and fill in pixels. Each has its own tests.
- **Shared by** `minnow` and `minnow-lock`, so neither repeats the code.
- **Splitting later stays easy.** Do it only when a second project, such as Seaside, wants them.

## 2.7 Which compositors

| Level | Compositors | What works |
|---|---|---|
| Built for | Seaside | Everything |
| Supported | Hyprland, niri, Sway, labwc | Bars, taskbar and workspaces through the standard protocols. Extras such as "which workspace is this window on" through each one's IPC, added over time |
| Not planned | KDE, GNOME | Neither offers the standard window list or workspace protocols |

**Rule:** the standard protocols are the default everywhere. A compositor's own IPC is an upgrade that replaces them, and the two are never mixed for the same data. Scripts ask what is supported; they never check the compositor's name.

---

# Part 3: Minnow, do and don't

| Do | Don't |
|---|---|
| Let the user's Lua decide every look, layout, timing and format. Defaults only fill in what a config does not say, and `ui.defaults` changes them | Fix a color, size, position, delay or text format in the code |
| Draw on the CPU first | Create a graphics context at startup |
| Make popups the size of their content | Cover the screen with a see-through window. It wastes memory and can stop tearing in games |
| Free a window's buffers when it hides | Keep hidden windows ready "just in case" |
| Write small parts ourselves when a library is mostly unused weight | Write our own font reader, text shaper, image decoder or JSON parser |
| Decode icons and images in `minnow-image` | Decode files from other apps inside the shell |
| Share one font, icon and glyph cache | Give each window its own thread or cache |
| Keep the painter and text layer free of Lua and Wayland | Split them into separate projects before a second one needs them |
| Sleep until something happens | Poll, or run timers nobody can see |
| Start a service when a script uses it, stop it after | Load PipeWire, Bluetooth and the rest at startup |
| Turn a dead object into a clear Lua error | Give Lua raw C++ pointers. This is a leading cause of Quickshell's crashes |
| Check a new config fully, then swap | Reload while locked, or exit because of a typo |
| Match windows on reload by ID and monitor | Match by position in the file |
| Let services give plain values, such as numbers and times | Let them give finished text that a config cannot format its own way |
| Limit the size of everything other apps send | Trust notification images, tray menus or titles |
| Reject unknown options and suggest the right one | Ignore a misspelling |
| Describe each function once and generate the rest | Write docs by hand beside the code |
| Keep passwords in `minnow-auth` | Let a password become a Lua string |
| Learn from Quickshell's behaviour | Copy its code. It is LGPL, Minnow is MIT |
| Measure memory and wakeups on every change, and explain any increase | Leave performance until the end, or treat a limit as room to fill |
| Leave weather, lyrics, calendars and AI chat to plugins | Build them in |

---

# Part 4: Minnow's build order

Starts after Part 1. **A feature is finished only when** it has a description, a working example, a test, and passes the memory and wakeup limits, on Seaside and one other compositor.

| Step | Build | Done when |
|---|---|---|
| 1 (done) | **Base:** project setup, checks on every push, memory and wakeup measuring, headless test setup | An empty program is measured automatically |
| 2 | **One bar, no Lua:** layer shell window, our painter, one-line text in every language with fallback, emoji and "...", redraw only what changed, the interface the GPU backend will use later | Memory close to the prototype's (2.3), no wakeups when idle, and tests match Cairo and Pango |
| 3 | **Lua and docs together:** function descriptions that generate bindings, editor hints and docs; `minnow check`, `minnow shot`, `minnow doc`; stopping runaway scripts; boxes, rows, text, buttons, icons through `minnow-image` | A clock bar in Lua, and an AI agent can write one from the docs alone |
| 4 | **Reload:** check, then swap | A broken config never closes the shell |
| 5 | **Windows and workspaces:** standard protocols first, then Seaside's IPC | A taskbar works on Seaside, Sway and niri |
| 6 | **Everyday services:** commands, files, settings, battery, brightness, volume, tray, network, media, system stats, suspend | A full status bar with nothing polling |
| 7 | **Popups:** panels, menus, wrapped text, keyboard, text entry with input methods, long lists, app search | A launcher and a quick settings panel |
| 8 | **Notifications and volume popups** | **First public release (0.1)** |
| 9 | **GPU module:** loaded on demand, unloaded when quiet; shaders, live previews | A config without GPU features never loads it |
| 10 | **Lock screen and idle** | Every lock test passes in the VM |
| 11 | **More compositors and services:** Hyprland, niri and Sway IPC, Bluetooth pairing, admin password prompts, clipboard history, still window previews | **1.0** |

**Where it stands** (29 December 2026)
- **In `main`:** steps 1 to 8, which is everything planned for 0.1, and parts 8 to 13 below. **Released as 1.0.0 on 30 December 2026,** for Arch, Fedora 45 and Ubuntu 26.04, installed with `curl -L zelmari.github.io/minnow/i | bash`. Not yet tried: real computers, Hyprland and a 24-hour run. The shell runs a whole bar with workspaces, a taskbar, tray, clock, sound, network, media, clipboard history, a launcher and notifications, reloads on every save, and is tested on Seaside in a VM with every larger change.
- **From here on one to three parts at a time,** roughly in the order below, chosen so that none waits for another. A part is finished when it is tested, reviewed by someone other than its author, and merged by a pull request. Building many parts at once was fast, but the last steps (review, fixes, merging) piled up.
- **Checks, since 29 December:** as in Seaside, GitHub checks nothing by itself. Each branch is checked with its own tests, the sanitizers and a run on Seaside in the VM before its review ends. GitHub's jobs still run when started by hand, for example before a release. Finished branches are collected in `integration/rest` and reach `main` in one pull request.
- **Memory of their own:** the empty program needs about 0.2 MiB, a small Lua config without a window about 0.45 MiB, and two bars on Seaside with a taskbar and tray 1.8 MiB. Nothing wakes up while nothing changes.
- [`docs/architecture.md`](docs/architecture.md) says what each part of the code does and what it may use. Read it before changing Minnow.

**What is left, in this order**

| | Part | State |
|---|---|---|
| | **Until 0.1** | |
| 1 | **Seaside fixes:** menus of a bar stay open; unplugging a monitor never ends Seaside; no old pixels beside cut-off windows | **Done** |
| 2 | **Everything configurable:** `ui.defaults`, and options for all that was fixed | **Done** |
| 3 | **Notifications:** what the review found, such as popups that are never seen when many come at once | **Done** |
| 4 | **Popups for volume and brightness** | **Done**, not yet tried with real media keys |
| 5 | **Nothing from outside may freeze or end the shell:** pictures on a dead network drive, a font that is overwritten, very many emoji | **Done.** Known limits: a home folder on a dead drive delays the start by up to 10 seconds, and logging out loses a write that still waits for a drive |
| 6 | **The shell:** come back after a lost connection, shadows of bars and panels, start tokens, programs that stay open without Minnow, typing in popups, tests on Seaside | **Done.** Known limit: on Sway, after a click in a popup with a text field, no window has the keyboard until one is chosen |
| 7 | **Docs trial:** AI agents write configs from the docs alone, and the docs are fixed until that works | **Done:** two rounds, twelve tasks. Ten configs passed `minnow check` at the first attempt, and all twelve ran |
| | **Until 1.0** | |
| 8 | **Text with bold, colored and clickable parts** | **Done.** Known limits: the keyboard cannot reach links yet, and parts have no style of their own under the pointer |
| 9 | **Less memory for modules that aren't used** | **Done** |
| 10 | **Lock screen,** then locking and idle from Lua | **Done** and reviewed, tested on Seaside, Sway and labwc, with real PAM in the VM. Not tested: real suspend, fingerprint readers |
| 11 | **GPU module** used from Lua: shaders, blur inside a window, live previews | **Done** and reviewed, tested on Sway, labwc and niri. Three faults found there fixed (a picture shown twice, old pictures after a resize, 2 MiB per load). Not tested: a real graphics card, endless shader loops |
| 12 | **Still pictures of windows** for switchers | **Done**: works on Seaside (also with OpenGL), Sway and labwc |
| 13 | **Administrator password prompts,** then Bluetooth pairing | **Done** and reviewed. Prompts tested with polkit's real helper in the VM: no failed login from a closed prompt. Pairing tested with real BlueZ in the VM: nothing pairs without a yes |
| 14 | **Hyprland and niri,** real computers, a long run of 24 hours | niri **done** and reviewed; Hyprland tried once. Not started: real computers, 24 hours |

**What the reviews taught us**
- **Test D-Bus code with dbus-broker as well as dbus-daemon.** Arch uses the broker. Bluetooth worked in every test and would never have updated on a real computer.
- **Reading a value must not start a system service.** Showing the power profile would have stopped TLP. The one exception is UPower, on computers with a battery.
- **A config can go wrong in more ways than errors:** a component that contains itself, or a loop inside of one of Lua's own functions. These need limits as well.
- **A closed password prompt can count as a wrong password.** With the usual setup of Arch, three of them lock the account for 10 minutes. Start the check only when there is an answer.
- **Lock first, then load the look.** A lock screen that reads its config first shows the desktop until that is done.
- **Never throw away a Wayland object while the compositor may still send something new for it.** That ended the connection, and Minnow with it.
- **Even asking for the size of a file can wait forever,** on a network drive that is gone. Only helpers may touch files that others name.
- **Never call into a config or an owner in the middle of a change.** It may close the very window that is being changed. Tell it from the event loop.

- **The disk of a test computer matters.** Containers use overlayfs, which counts as far away, because it can lie on a network drive. Tests about near files need a real disk or tmpfs.
- **Never move an object that the event loop watches.** Moving it closed its handle while epoll went on with a copy, and Minnow used freed memory.
- **Compositors differ in who has the keyboard after a popup.** Try every change there on Sway, niri, labwc and Seaside.
- **Software drawing hides races that a graphics card would not.** Without a card nothing waits until a picture is fully drawn, so tests need a stand-in for the card's wait.
- **A setting a process gives itself is passed on to every program it starts.** Turning off huge pages for Minnow must not turn them off for games started from it.
- **A test that fails once on a slow computer deserves a look.** Two of three such failures on GitHub were real faults: texts saved in the wrong order, and a sound connection that was replaced right after it was made.
- **Ask the system once, not twice.** Two questions about the same path can get two different answers.
- **Stop the timer for another attempt when an attempt succeeds,** whatever started it.
- **Nobody may be locked out either.** A lock screen needs a plain look that uses nothing from the home folder, and always enough open files to check a password.

**Asked for in the docs trial, but new features:** rows that wrap, sorting names with accents, shadows and outlines for text, keeping the screen awake (idle inhibitor, comes with part 10).

**Why this order**
- Memory limits come before features, because they are very hard to win back later.
- Docs start with the first Lua function, because they are generated from the same source.
- Reload comes before services, so every service is built to survive it.
- The GPU comes after everything that works without it, which proves the CPU path is good enough.
- The lock screen waits until the shell is stable.

**Memory goal: as low as we can get it.** There is no fixed number to stay under.
- Every change is measured. One that raises memory must say why, or it does not go in.
- When memory drops, the lower number becomes the new baseline.
- The starting point is the prototype in 2.3: 2.4 to 2.8 MiB private, without a real config or services.
- An extra bar should cost little more than its own pixels.

**Also:** no wakeups when nothing changes, no GPU driver unless used, and no growth over 24 hours.

---

# Part 5: background, the Quickshell breakdown

This is the research the plan is built on. The full per-module reports are in [`research/quickshell/`](research/quickshell/).

**Sources:** Quickshell commit `9b0f339` (just after v0.3.2), read in full by 13 agents. Six more covered Qt, real configs, user complaints, documentation, alternatives and Seaside. Paths such as `src/core/scan.cpp` are in the Quickshell repo unless marked `seaside:`. Claims marked *(reported)* come from other projects' authors and were not reproduced. Section numbers such as 3.7 refer to this part.

## 1. What Quickshell is

Quickshell is about 59,000 lines of C++ and QML on top of Qt 6. Users write QML; Quickshell adds desktop windows and system services. Qt does almost everything visible: Quickshell's own drawing code is seven small QML widgets, one shader and one screen-capture node.

| Area | Lines | What it covers |
|---|---|---|
| `src/core` | 13,095 | Config loading, reload, lists, app entries, icons, menus, clock, logging |
| `src/wayland` | 12,396 | Layer shell, lock screen, capture, window list, Hyprland extras |
| `src/services` | 12,194 | PipeWire, notifications, media, tray, PAM, polkit, greetd, UPower |
| `src/io` | 4,510 | Processes, files, sockets, IPC |
| `src/network` | 4,404 | NetworkManager |
| `src/window` | 2,338 | Panel, floating and popup windows |
| `src/x11` | 2,109 | X11 panels, i3/Sway IPC |
| `src/dbus` | 1,808 | D-Bus helpers and tray menus |
| `src/launch`, `crash`, `ipc` | 2,526 | Command line, crash handling, `qs ipc` |
| `src/bluetooth` | 1,205 | BlueZ |
| `src/widgets`, `ui`, `windowmanager`, `debug` | 2,099 | Small widgets, reload popup, workspaces, lint |

**Licence:** Quickshell is LGPL-3 and Minnow is MIT. We can learn from its behaviour, but must not copy its code. `logging_qtprivate.cpp` is itself copied from Qt.

## 2. The numbers to beat

Measured on this machine: Quickshell 0.3.2 from Arch, Qt 6.12.1, headless Sway at 1920x1080, AMD graphics, isolated from the live session. "Private" is memory no other process shares, the fairest single figure.

| Setup | Total (RSS) | Private | Threads |
|---|---|---|---|
| Empty config, no window | 150 MB | 51 MB | 10 |
| One bar with a clock | 217 MB | 98 MB | 20 |
| Four bars | 263 MB | 144 MB | 41 |
| Four bars, one small icon on each | 258 MB | 161 MB | 41 |
| Bar + floating window, shown | 233 MB | 133 MB | 27 |
| Bar + floating window, hidden | 234 MB | 133 MB | 27 |
| One bar after toggling a tooltip 40 times | 228 MB | 127 MB | 20 |
| One bar, Qt software rendering | 89 MB | 46 MB | 6 |
| Four bars, Qt software rendering | 91 MB | 65 MB | 6 |
| `swaybar` (C, cairo, pango) for comparison | 17 MB | 3 MB | 2 |

| Activity | Thread wakeups per second | CPU |
|---|---|---|
| Quickshell, static bar | 0 | 0 |
| Quickshell, clock with seconds | 17 | under 0.1% |
| `swaybar`, clock with seconds | 2 | under 0.1% |
| Quickshell, one small endless animation | 939 | 1.5% |

What this says:

1. **Idle CPU is not Quickshell's problem. Memory and threads are.** A static bar already sleeps properly, so Minnow has to match that, not improve on it.
2. **The GPU path costs as much as everything else.** Turning it off halves private memory and removes 14 threads.
3. **Every extra window costs about 15 MB and 7 threads,** because Qt gives each window its own render thread, GPU context, and glyph and image caches.
4. **Hiding a window frees nothing,** and tooltips leave memory behind.

Limits: one machine, trivial configs. The Arch package was built for Qt 6.12.0 and warned about running on 6.12.1. Real shells use far more: other projects report 170 to 370 MB for full Quickshell setups *(reported)*.

Minnow's limits, based on these numbers, are at the end of Part 4.

## 3. How each part works, and the verdict

### 3.1 Config loading and reload (`src/core`)

A reload builds a complete second QML engine, matches old windows to new ones, swaps, then destroys the old engine. Native windows, screen objects, service connections and explicitly saved properties survive. Everything else is rebuilt, and child processes are killed and restarted.

- Of the 4,671 lines in this area, 1,738 exist only to work around QML or Qt. A Lua VM needs none of them.
- Matching has several rules. Top-level items match by position and ignore their ID; items inside windows match only by ID. Adding a panel at the top hands every later panel its neighbour's window.
- Saved state is restored after the config has already run, so it can overwrite edited defaults.
- The first broken load exits the program instead of waiting for a fix.
- The whole config is recompiled at every start, because Quickshell's import style disables Qt's cache (`src/launch/launch.cpp:233`).

**Verdict: change.** Run the new config in a fresh Lua state, collect what it wants as a plan, and only then apply it. An error leaves the old shell untouched. Match by explicit ID plus monitor name, and nothing else.

### 3.2 Windows and drawing (`src/window`, `src/widgets`, Qt)

- Changing only a margin, input area or reserved space redraws a whole frame.
- Starting any animation requests a frame from every window.
- Popups do not follow the item they are attached to, and input areas go stale when a parent moves.
- Panels can fail to return after suspend or a monitor being unplugged (issue #1214, *reported*).

**Verdict: keep the window types, change the engine.** One shared renderer and cache for all windows, per-window damage tracking, buffers freed on hide, and layer changes sent without drawing.

What config authors get free from Qt that Minnow must supply: rounded boxes with borders and gradients, text with font fallback, images and themed icons, row/column/stack layout, long scrolling lists, pointer and keyboard input, text entry with input methods, focus, animated property changes, clipping, shadows and fractional scaling. **This is the largest piece of work in the project.** For scale, the render and UI libraries of Noctalia v5, a similar C++ rewrite, are about 41,000 lines.

### 3.3 Wayland protocols (`src/wayland`)

| Feature | How it works | Verdict |
|---|---|---|
| Layer shell (bars, overlays) | `zwlr_layer_shell_v1` | Keep |
| Window list | Event driven, almost free | Keep the protocol, send updates in batches |
| Workspaces | `ext-workspace-v1`, already batched well | Keep; removing a workspace never works in Quickshell |
| Idle notify and inhibit | Standard protocols | Keep |
| Window previews | Two full-size buffers each, no frame limit; windows only on Hyprland | Stills first; live previews later, with a frame cap |
| Session lock | See 3.7 | Change: separate process |
| Background blur, shortcut inhibit | Standard protocols | Later |
| Tricks to get past Qt | Private Qt headers in 44 files | Strip |

Because of those private headers, Quickshell must be rebuilt for every Qt release. A program that owns its Wayland connection avoids nearly all of that.

### 3.4 Compositor support (`src/wayland/hyprland`, `src/x11`)

A workspace bar plus taskbar needs **no compositor-specific code** on Hyprland, Sway 1.12, niri and labwc, because all four support the standard protocols. No standard covers which workspace a window is on, which workspace has focus, or moving windows between workspaces.

**Verdict: change.** Standard protocols first, compositor IPC only for the gaps, behind one interface. Strip X11. In 12 real setups nobody used X11 panels.

### 3.5 System services (`src/services`, `src/network`, `src/bluetooth`, `src/dbus`)

| Service | Main finding | Verdict |
|---|---|---|
| PipeWire | A volume slider needs five objects and no timers. Any error resets the whole connection. The level meter wakes 47 to 750 times a second (calculated) | Keep native PipeWire; rework errors; meter later |
| Notifications | Image size is never checked against the data. Timeouts are documented in seconds but are milliseconds. Expiry is left to the config | Change: core handles expiry, validates and shrinks images |
| Media (MPRIS) | Position is calculated, but the documented pattern redraws every frame | Change: tick only when the visible value changes |
| System tray | Partial menu updates wipe checkboxes and submenus. No fallback for Steam, Wine or Ayatana clicks | Change: one `click` call that hides every quirk |
| Network | A Wi-Fi icon loads every nearby access point and never frees them. No simple "Wi-Fi or Ethernet?" | Change: small always-on status, full scan only while a picker is open |
| Bluetooth | No pairing agent, so passkey pairing fails (issue #417) | Change: add an agent |
| Battery, power profiles | Fine, but never notices the service restarting | Change: load on first use |
| Polkit prompts | A second request replaces the first instead of queuing | Later, as an optional module |
| Login greeter | Socket errors leave it waiting forever | Later |

Shared problems: libraries for every service are loaded whether or not a config uses them (about 93 in total), and network and Bluetooth never notice a service that starts late.

### 3.6 Commands, files and IPC (`src/io`, `src/ipc`)

Running programs is the most used feature in real configs: 1,470 uses across 12 projects.

- Output that a config does not read piles up in memory with no limit.
- Reload kills only the direct child, so pipelines are orphaned.
- A failed save still reports success (#1634, *reported*, matches the code).
- Creating any file directly in the home folder makes Quickshell re-read every installed app entry.
- `qs ipc call` returns success even when the function does not exist, so a script or AI agent never learns that it failed. The client is as heavy as the shell itself: 19 ms and up to 55 MB.
- The debug log is always on, unlimited, and stored in RAM. Users report 2 to 3 GB within a day or two (#1161, #757).

**Verdict: change all of it.** Separate "run and wait", "keep running" and "launch app" calls; size limits; whole process groups killed; one shared file watcher; a tiny control client with real exit codes.

### 3.7 Lock screen and passwords

These matter most, because failures here are security problems.

- **Reloading the config can unlock the screen.** Reproduced on 0.3.2: if the lock was triggered by a script or keybind, saving the config unlocks the session.
- **Or it can lock you out.** Also reproduced: if the config locks at startup, a reload breaks a protocol rule, Quickshell is disconnected, and the session stays locked with no login prompt.
- **A failed `fork()` can kill the whole session.** The process ID becomes -1, and cancelling runs `kill(-1, SIGKILL)` (`src/services/pam/subprocess.cpp:74`, `conversation.cpp:57`). Rare, confirmed by reading the code, and already reported as #1275.
- Passwords are never cleared from memory, and the PAM helper is a copy of the whole shell.

**Verdict: change.** The lock screen is its own small process that never hot reloads. PAM runs in a small helper program. Passwords never become Lua strings.

### 3.8 Documentation

Quickshell's docs are scraped from C++ headers, so nothing forces a default or a unit to exist. 71 of 626 properties and 126 of 213 enum values say "No details provided", and only 35 of 149 pages contain any code. Some examples use names that no longer exist.

**Verdict: change.** See 5.7.

### 3.9 What users complain about

The tracker had 1,390 issues on 24 December 2026, 884 of them open. 967 are crash reports, so the other 423 were sorted by hand.

- **Object lifetime is a leading cause of crashes, not just Qt.** 42% of 511 readable crash traces die while creating interface objects or updating values. In several that the maintainer diagnosed, a C++ object had been freed while the script still used it (#863, #879). **Lua can have the same bug unless we design against it.**
- **Common crash triggers:** reloading or updating, monitors changing, suspend, and the lock screen.
- **The worst memory reports are growth, not the starting size** *(reported)*. Restarting PipeWire took one user to 51 GB in 22 minutes (#1052; the ignored error is at `src/services/pipewire/core.cpp:131`).
- **Allocator settings matter.** Tuning jemalloc alone took one large shell from 314 to 204 MB *(reported)*.
- **Most wanted, not shipped:** redrawing only what changed (PR #1448), niri support (#47), faster startup through caching (PR #1049). Minnow's design covers all three.
- **Dropping Qt is not enough.** Noctalia v5 still had an endless redraw bug and a 7.4 GB leak after its rewrite *(reported)*.
- **Quickshell's future is unclear.** One person wrote 790 of its 879 commits, and 75 of 89 open pull requests have no maintainer comment. We found no statement that it is paused.

## 4. What can be stripped

**Because Qt and QML are gone:** the QML scanner, preprocessor, URL interceptor, incubator, `BoundComponent`, `Singleton`, `Scope`, `Retainable`, list-model bridges, image handle URLs, Qt Widgets menus, private Qt hooks, the D-Bus proxy generator, and the QML language-server sync.

**Because nobody uses them** (none of 12 real setups): X11 panels, wrapper managers, `EasingCurve`, Hyprland surface opacity and visible mask, minimise targets, media rate limits and MIME lists.

**Because something simpler works:**

- All `Wrapper*` widgets: use padding on a box.
- `ClippingRectangle`: use a `clip` option.
- Hyprland focus grab: use standard popup grabs.
- Hyprland window export: use the standard capture protocol.
- Global shortcuts protocol: bind a compositor key to a Minnow command. Nearly every real config already works this way.
- PipeWire object trackers: track automatically.
- Raw NetworkManager settings, and the network backend split.
- The 40-value audio channel list.
- Blocking and preload flags on files.

**From the program itself:** the crash window, in-place restart after a crash, daemon mode, the binary log format and its thread, the shell doubling as its own control client, jemalloc by default (it hides QML memory fragmentation), and depth and stencil buffers.

## 5. What should be changed

### 5.1 Memory and drawing
- One renderer and one glyph and image cache for all windows.
- Load the GPU driver only when a window needs it. Mantle's empty setup fell from 37 to 13 MB that way *(reported)*.
- Redraw only what changed; free buffers on hide; decode images at the size they are shown.
- Real popups sized to their content. About half of the panels in real configs cover the whole monitor, mostly so popups can animate beside the bar.
- Test allocator settings early. They made a large difference for other shells.

### 5.2 Wakeups
- One clock for the whole shell, ticking per minute unless seconds are shown, and correct after suspend.
- Timers pause when nothing shows their result.
- Services start with their first user and stop with their last.
- Watch `/sys`, `/proc` and device events, so configs never need to poll.

### 5.3 Reload
- Load, check, then swap. Never reload while locked. Wait for saves to settle.
- One matching rule: ID plus monitor.
- Saved state is available before the config runs.

### 5.4 Services
- One small D-Bus layer that handles services restarting, starting late or sending bad data.
- Never block the interface on D-Bus.
- Limit the size of anything another app can send.

### 5.5 Processes and IPC
- Clear, separate calls with timeouts and output limits.
- A small `minnowctl`-style client with real exit codes and JSON output.
- Loud, precise errors.

### 5.6 Security
- Lock screen and password handling in separate processes.
- A script that hangs must be stoppable. This is part of why we chose Lua 5.5 (Part 2).
- Script handles check that the native object still exists. Using a dead one is a clear Lua error, never a crash.

### 5.7 Documentation built for AI agents
- **One description of each function** that generates the C++ binding, editor hints, docs and tests. Every entry must state its default, unit, errors and an example.
- **Unknown options are errors with suggestions.** In a test, both Lua checkers tried missed `colour` for `color`; Minnow has to catch it.
- **Commands an agent can use:** `minnow check --json`, `minnow shot` (render to an image without a screen), `minnow tree --json`, `minnow doc <name>`, and `minnow init`, which writes a starter config and an `AGENTS.md` index.
- **Every example runs in CI.** One published study found that models follow examples over text when the two disagree.
- **Warn about waste:** a command run on a timer, or polling for something Minnow already reports.
- One unit per kind of value, one word per idea, and a full reference small enough to read in one go.

### 5.8 Tests from the start
- Budgets checked in CI: idle memory, wakeups, open files, and memory growth over 24 hours.
- Early tests for the things that break shells: monitors vanishing, suspend, locking, reload, and services restarting.

### 5.9 What is missing from Quickshell
Real configs had to build these themselves, so Minnow should include them: brightness (12 of 12 wrote their own), suspend/reboot/lock actions and the sleep signal, clipboard history, system stats, app search with launch counts, a settings file, a popup manager, and basic controls (11 of 12 wrote their own buttons, sliders or switches).

## 6. Paths for future development

Part 4 has the order up to 1.0. **After 1.0:**
- Live audio meters and moving audio streams between outputs.
- Vector paths and spring animations.
- iwd as a second network backend, and a kernel-only network status.
- A login greeter, hotspot and VPN secrets.
- Screen reader support. Put `role` and `label` in the API from day one, because adding them later is painful.
- A format for sharing community widgets, plus an online playground and docs search.

**Leave to plugins:** weather, lyrics, calendar sync, package updates, AI chat.

## 7. What already exists

| Project | Stack | Overlap with Minnow | Memory *(reported)* |
|---|---|---|---|
| [Mantle](https://codeberg.org/anasgets111/mantle) | Rust, Lua 5.4, OpenGL ES, MIT | **Almost the same brief:** Lua shell toolkit, live reload, type hints, `mantle check`, docs for AI agents. One main author, pre-1.0 | About 47 MB, against 169 MB for a Quickshell setup with more features running |
| Pleamar | Rust, Luau, BSD-3 | Shell toolkit with docs for AI agents | 81 MB, against 336 MB for the same bar in Quickshell |
| [Noctalia v5](https://github.com/noctalia-dev/noctalia) | C++23, OpenGL ES, Pango, Luau plugins, MIT | Closest tech stack, but a finished shell, not a toolkit | About one-sixth of 300 MB per monitor |
| [hyprtoolkit-lua](https://github.com/hyprwm/hyprtoolkit-lua) | C++23, Lua 5.5, BSD-3 | Lua UI toolkit with bars and lock screens, no system services | None found |

**Why Minnow and not Mantle** (decided): Minnow is built for Seaside. It also aims to use less memory, by drawing on the CPU first; we found nobody who ships both CPU and GPU drawing. The third aim is configs that AI agents get right first time, proven with a repeatable test.

## 8. Bugs worth reporting to Quickshell

We have reported nothing. The strongest candidates are the two lock-screen reload failures in 3.7. Both were reproduced on 0.3.2 in headless Sway, and no issue title on the tracker matches them. The `kill(-1)` bug is already open as #1275. The replaced polkit prompt is also clear from the source; check the tracker before reporting it.

---

# Part 6: the short version

## Seaside first
1. **Focus any window by ID,** and remember which windows want attention (**done**)
2. **Standard window list,** so a taskbar works (**done**)
   - Flatpak and other sandboxed apps are recognised and can't record the screen, control windows or type into other apps (**done**)
3. **Standard workspaces,** so workspace buttons work in any bar (**done**)
   - Bars can list and switch workspaces 1 to 10 and see which want attention. Which workspaces have windows still comes from Seaside's IPC
4. **IPC gaps** (**done**)
   - Live title and icon changes, at most 10 a second per window, so a busy app can't flood a bar
   - Each window's monitor, thumbnail ID and Flatpak app
   - Programs choose which events wake them, and can ask what this Seaside supports
   - A full written reference with examples, for people and AI agents. A test fails if it falls behind the code
5. **Idle notifications,** for dimming and auto-lock (**done**)
   - Programs learn when you are away and when you return. Fullscreen apps and playing videos hold it back, just like display sleep
   - Sandboxed apps can't see when you are away
6. **A setting for popups above fullscreen apps,** off by default (**done**)
   - Turn it on with `seasidectl settings set render.overlays_over_fullscreen true`
   - A game keeps the keyboard and mouse. Tearing pauses only while a popup is open
7. **Blur behind bars,** done by Seaside so Minnow does not need the GPU for it (**done**)
   - Needs blur turned on in Seaside's settings. A blurred bar adds about 0.2 ms to a frame on the graphics card, and nothing when unused
8. **Remove the timer that wakes Seaside 10 times a second** (**done**)
   - An idle desktop now causes no wakeups in Seaside at all
   - A service that keeps failing is tried less and less often, up to once a minute
9. **Session lock,** the largest and riskiest step (**done**)
   - Nothing of the desktop can be seen or reached while locked, also if the lock screen crashes or a monitor is plugged in
   - Start Seaside with `exec seaside`, so that a crash never leaves an open console behind
   - Works with any lock screen made for the standard protocol, such as `swaylock`

**All nine are done.** Still to do: trying them on real monitors, and with Minnow on top

**Don't:** invent Minnow-only protocols, put shell features in Seaside, announce features that don't work, or ship half a lock.

## Minnow's stack
- **C++23 and plain Lua 5.5.** Nothing proved clearly better. LuaJIT failed to stop a runaway script; Lua 5.5 stopped it in under 1 ms
- **Drawing:** our own painter on the CPU. OpenGL ES in a separate module, loaded only when needed
- **Text:** our own layer on HarfBuzz and FreeType, covering every language, emoji, font fallback, wrapping and "..."
- **Memory goal:** as low as we can get it. Every change is measured, and any increase needs a reason
- **Layout:** Yoga, which follows the CSS rules AI models already know
- **Icons and images:** librsvg and the usual decoders, in a helper that exits
- **System:** Wayland directly, sd-bus, yyjson, PipeWire only if used, our own event loop
- **Build:** Meson and GoogleTest, reusing Seaside's code where it fits
- **Five programs:** shell, lock screen, password checker, image helper, control command

## Library or our own?
- **None of the libraries is slow.** Cairo and Pango are heavy: a small test shell used 5.1 MiB with them and 2.4 to 2.8 MiB with our own code
- **Write our own:** the painter (replaces Cairo) and the text layer (replaces Pango). Text is the big job
- **Both live inside Minnow** as internal libraries, not separate projects. They can be split out if a second project wants them
- **Keep:** Yoga, HarfBuzz, FreeType, Fontconfig, librsvg, sd-bus, libxkbcommon, PipeWire
- **Swap:** nlohmann/json for yyjson, which is about 20 times faster
- **Safety net:** tests compare our output with Cairo and Pango, and Pango can step in if our text falls short

## CPU first, GPU only when needed
- Redrawing a whole bar on the CPU takes 0.1 ms. A full 4K screen takes about 1.5 ms
- Loading the GPU driver costs about 16 MiB, and 5 to 6 MiB of that never comes back
- `minnow check` will say which line of a config loads the GPU
- This is also how Minnow can beat Mantle on memory. C++ alone would not do it

## Compositors
- **Built for:** Seaside
- **Supported:** Hyprland, niri, Sway, labwc
- **Not planned:** KDE and GNOME, which lack the standard protocols

## Minnow: what is done
- The base with its memory limits, bars drawn on the CPU, Lua with its docs, reload
- Windows and workspaces, and all everyday services: sound, brightness, battery, tray, network, media, clipboard, apps, system stats
- Menus, panels, a launcher, text entry, notifications, popups for volume and brightness
- A slow or dead drive holds up nothing
- Programs you start stay open when Minnow restarts or crashes
- Bold, colored and clickable parts in every text
- A lock screen, `minnow-lock`, with its look from your `lock.lua`. Start it yourself for now, and don't rely on it for suspend yet: that is not tested on a real computer
- Docs that AI agents can work from: ten of twelve test configs were right at the first attempt, and all twelve ran

## Minnow: what is left, one to three parts at a time
**Until 0.1: all seven are done.** Released together with 1.0
1. **Seaside fixes:** menus of a bar stay open, unplugging a monitor never ends Seaside (**done**)
2. **Everything configurable,** also the defaults (**done**)
3. **Notifications:** fix what the review found (**done**)
4. **Popups for volume and brightness** (**done**)
5. **Nothing from outside may freeze or end the shell,** such as a picture on a dead network drive (**done**)
6. **The shell:** comes back by itself, shadows, typing in popups, more tests on Seaside (**done**)
7. **Docs trial:** AI agents write configs from the docs alone (**done**)

**Until 1.0: released as 1.0.0 on 30 December 2026**

8. Text with bold, colored and clickable parts (**done**)
9. Less memory for modules that aren't used (**done**)
10. Lock screen, then locking and idle from Lua (**done**)
11. GPU effects from Lua: shaders, blur, live previews of windows (**done**)
    - Without effects, a bar costs nothing extra. The first effect loads the driver: about 40 MiB while used, about 6 MiB after it is unloaded
12. Still pictures of windows (**done**)
    - 30 windows in a switcher cost 2.7 MiB
13. Administrator password prompts, then Bluetooth pairing (**done**)
    - A closed prompt no longer counts as a wrong password
    - Nothing pairs without your yes
14. Hyprland and niri (**niri done**), real computers, a run of 24 hours

## Everything comes from your Lua
- **Nothing about looks is built in.** Alignment, colors, sizes, fonts, spacing, positions, animations, timings and text formats are all options
- **Defaults only fill the gaps** when your config says nothing. `ui.defaults` changes them for all elements at once
- This includes tooltips, scroll bars and the window that shows mistakes in a config

## Minnow: don't
- Fix a look or a format in the code
- Load the GPU, or any service, at startup
- Start a system service just because a config reads its value
- Let a mistake in a config crash or freeze the shell
- Cover the screen with a see-through window to show a popup
- Poll, or run timers nobody can see
- Give Lua raw C++ pointers, or let it see a password
- Reload while locked, or quit because of a typo
- Ignore a misspelled option
- Copy Quickshell's code

## What Quickshell taught us
- It idles well but is heavy: one clock bar uses 98 MB of private memory and 20 threads. `swaybar` uses 3 MB and 2
- About half of that is the GPU path. Each extra window adds about 15 MB and 7 threads
- **Drop:** everything that exists only for Qt, X11, the wrapper widgets, unlimited logging
- **Fix:** crashes from dead objects, reloads that can unlock the screen, services that never recover, silent errors
- **Include, because everyone rebuilds them:** brightness, suspend and lock actions, clipboard history, system stats, app search, a settings file, basic buttons and sliders

## Still open
1. **One monitor in the VM stood still for 20 seconds once.** The cause is unknown, and it has not come back
2. **Never tried on real hardware yet:** tearing and variable refresh rate with popups, brightness keys, Bluetooth headsets, Wi-Fi changes
3. **Typing on Sway:** after a click in a popup with a text field, no window has the keyboard until you choose one. Menus without a text field are fine, but Escape does not close them there by default
4. **May your click in Minnow bring a program's window to the front in Seaside?** To be decided, perhaps as a setting
5. **Text:** Thai needs a dictionary to break lines inside of words
