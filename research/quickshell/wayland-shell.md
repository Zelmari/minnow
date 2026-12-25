# Quickshell teardown: Wayland shell surfaces, session lock, idle, inhibitors, blur

Source: Quickshell 9b0f339. All `src/...` paths are relative to the Quickshell root.

**Read in full:** every file directly in `src/wayland`, plus `wlr_layershell`, `session_lock`, `background_effect`,
`idle_inhibit`, `idle_notify`, `shortcuts_inhibit` and their manual tests.
**Read for context:** `src/window/proxywindow.cpp`, `src/window/panelinterface.hpp`, `src/core/{reload,rootwrapper,generation,popupanchor,persistentprops}.cpp`,
`src/crash/handler.cpp`, `src/launch/main.cpp`.

**Outside references used to check behaviour** (clones in `/tmp/claude-1000/s/053150058909/scratchpad/ref-wayland-shell/`):
wlroots 0.20.3, Qt 6.10.0 wayland plugin (`qtbase`), and single files from `qtdeclarative` 6.10.0, sway, niri, smithay and Hyprland
(the last four from their main/master branch on 2026-12-24). Protocol XML from wayland-protocols 1.50.

Nothing was built or run. Every bug below comes from reading code, not from reproducing it.

---

## 0. Summary

| Component | Protocol, max version bound | Verdict | Why |
|---|---|---|---|
| Layer shell surfaces | `zwlr_layer_shell_v1` v4 (vendored XML is v5) | KEEP | The core of every bar, dock, launcher and OSD |
| Popup positioning | `xdg_positioner` / `xdg_popup.reposition` (`xdg_wm_base` v6) | CHANGE | Needed, but own the popup role instead of steering Qt's |
| Session lock | `ext_session_lock_manager_v1` v1 | CHANGE | Needed, but as a separate process with a strict state machine and no hot reload |
| Idle notify | `ext_idle_notifier_v1` v2 | KEEP | Small, event driven, no polling |
| Idle inhibit | `zwp_idle_inhibit_manager_v1` v1 | KEEP | Small |
| Shortcuts inhibit | `zwp_keyboard_shortcuts_inhibit_manager_v1` v1 | LATER | Niche for a shell |
| Background blur | `ext_background_effect_manager_v1` v1 | LATER | Cheap for the client; the user's compositor does not have it |
| Activation token | `xdg_activation_v1` v1 | KEEP | Launchers and tray need it to focus what they open |
| Output tracker | `wl_output` | CHANGE | Replace with one output registry keyed on `wl_output` |
| Platform (QMenu) menu hook | Qt private properties | STRIP | Only exists because of QMenu |
| `wl_proxy_get_listener` hook | libwayland symbol interposition | STRIP | Only exists for a Qt bug |
| Second `xdg_wm_base` bind | `xdg_wm_base` v6 | STRIP | Only exists because Qt does not export its headers |

**The user's compositor matters here.** Seaside today creates layer shell v5, xdg shell v7, idle inhibit and xdg activation
(`seaside/src/layer_scene.cpp:492`, `scene_bridge.cpp:3251-3256`, `idle_power.cpp:46`). It does **not** create
ext-session-lock, ext-idle-notify, keyboard-shortcuts-inhibit or ext-background-effect (no hits anywhere in `src/`), and its docs say secure session
locking is out of scope (`seaside/docs/support.md:39-40`). wlroots 0.20 ships server helpers for the first three, none for background effect.
A Minnow lock screen or idle monitor will do nothing on Seaside until Seaside adds them.

---

## 1. What each component is

### 1.1 Layer shell (`src/wayland/wlr_layershell/`)
User-facing types: `PanelWindow` (generic) and `WlrLayershell` (attached object, or used directly).

| Property | Default | Notes |
|---|---|---|
| `anchors {left,right,top,bottom}` | all false | `panelinterface.hpp:12-53` |
| `margins` | 0 | Only anchored edges matter to the protocol |
| `exclusiveZone` | 0 | Setting it silently switches `exclusionMode` to Normal (`wlr_layershell.hpp:148-153`) |
| `exclusionMode` Normal/Ignore/Auto | Auto | Ignore sends -1 |
| `layer` | Top | `wlr_layershell.hpp:192` |
| `namespace` | "quickshell" | Fixed at surface creation |
| `keyboardFocus` None/Exclusive/OnDemand | None | OnDemand needs protocol v4 |
| `aboveWindows`, `focusable` | true, false | Lossy aliases of `layer` and `keyboardFocus` |
| `screen` | null = compositor picks | `wlr_layershell.cpp:129-132` |

Requests used: `get_layer_surface`, `set_size`, `set_anchor`, `set_margin`, `set_exclusive_zone`, `set_keyboard_interactivity`,
`set_layer`, `get_popup`, `ack_configure`, `destroy`. Never used: `set_exclusive_edge` (v5).
Events: `configure`, `closed`.

### 1.2 Popup positioning (`popupanchor.*`, `xdgshell.*`)
`PopupAnchor` (in core) holds rect, edges, gravity, adjustment and margins. `WaylandPopupPositioner` turns them into an `xdg_positioner`.
- Before the popup exists: writes four Qt private window properties that Qt's xdg-shell plugin reads (`popupanchor.cpp:102-116`).
- Once it exists: builds its own positioner and calls `xdg_popup_reposition` (`popupanchor.cpp:41-92`).
- On `xdg_wm_base` older than v3: hides and re-shows the window (`popupanchor.cpp:34-39`).

### 1.3 Session lock (`session_lock.*`, `session_lock/`)
- `WlSessionLock`: `locked` (rw), `secure` (ro), `surface` (component, default property). One surface instance is created per screen.
- `WlSessionLockSurface`: `contentItem`, `visible`, `width`, `height`, `screen`, `color` (default white), `data`.
- Requests: `lock`, `get_lock_surface`, `ack_configure`, `unlock_and_destroy`, `destroy`. Events: `locked`, `finished`, `configure`.

`locked` reads "we hold a lock object", which is true as soon as the request is sent (`session_lock.cpp:194`).
`secure` reads "the compositor sent `locked`" (`lock.cpp:39-42`). Only `secure` means the desktop is hidden.

### 1.4 Idle notify (`idle_notify/`)
`IdleMonitor`: `enabled` (true), `timeout` in **seconds** (0), `respectInhibitors` (true), `isIdle` (ro).
Requests: `get_idle_notification`, `get_input_idle_notification` (v2), `destroy`. Events: `idled`, `resumed`.

### 1.5 Idle inhibit (`idle_inhibit/`)
`IdleInhibitor`: `enabled` (false), `window` (required). Requests: `create_inhibitor(surface)`, `destroy`. No events.

### 1.6 Shortcuts inhibit (`shortcuts_inhibit/`)
`ShortcutInhibitor`: `enabled` (false), `window`, `active` (ro), signal `cancelled`.
Requests: `inhibit_shortcuts(surface, seat)`, `destroy`. Events: `active`, `inactive`.

### 1.7 Background effect (`background_effect/`)
`BackgroundEffect.blurRegion` attached to a window. Requests: `get_background_effect`, `set_blur_region`, `destroy`. Event: `capabilities`.
The capability is tracked (`manager.cpp:26-31`) but nothing reads it and QML cannot see it, so a config cannot tell whether blur is available.

### 1.8 Activation (`activation.*`)
C++ only. Requests: `get_activation_token`, then `set_serial`, `set_surface`, `commit`, `destroy`. Event: `done(token)`.
Callers: the tray (`src/services/status_notifier/item.cpp:232`), and Qt itself through `LayerSurface::requestXdgActivationToken`.

### 1.9 Glue
- `init.cpp`: picks the Wayland backend, installs the hooks, registers `PanelWindow`.
- `output_tracking.*`: maps `wl_output` to `QScreen` for the toplevel and workspace modules.
- `platformmenu.*`: fixes QMenu submenu placement.
- `wl_proxy_safe_deref.cpp`: replaces a libwayland function process-wide.
- `util.*`: `scheduleCommit(window)`, which is just `schedulePolish()`.

---

## 2. Order of operations per protocol

### 2.1 Layer surface

**Create**
1. `LayerSurfaceBridge::init` stores the wanted state on the QWindow, creates the platform window (which makes the `wl_surface`), re-applies the
   screen because Qt sometimes resets it, and installs the layer-shell integration (`surface.cpp:93-132`).
2. `setVisible(true)` makes Qt call `createShellSurface`, which constructs `LayerSurface`: `get_layer_surface(surface, output or null, layer, namespace)`,
   `set_size`, `set_anchor`, `set_margin`, `set_exclusive_zone`, `set_keyboard_interactivity` (`surface.cpp:138-180`).
3. Qt sends the required bufferless `wl_surface.commit` at the end of `initWindow` (Qt 6.10 `qwaylandwindow.cpp:211-212`).
4. The compositor sends `configure`.

**First configure:** `ack_configure`, resize, mark exposed. Qt then starts rendering and commits the first buffer (`surface.cpp:190-203`).

**Later configures:** ack immediately, apply the size later through `applyConfigureWhenPossible` (`surface.cpp:204-206`). Legal, because layer shell only
needs the ack before the commit and treats size as a hint.

**State change:** any bound property marks the window for "polish". On the next polish, `commit()` diffs wanted against last-sent state and sends only the
changed requests (`wlr_layershell.cpp:117-124`, `surface.cpp:217-253`). Requests are double-buffered, so they apply only when Qt later presents a frame.

**Size rule:** an axis anchored on both sides is sent as 0; otherwise at least 1 (`surface.cpp:70-75`). Sending 0 on an axis not anchored on both sides is a fatal
protocol error, so this clamp matters.

**Auto exclusive zone** (`wlr_layershell.cpp:18-35`): size plus the margin on the *opposite* edge. The compositor already adds the anchored-edge margin
(Seaside does: `layer_scene.cpp`, `reserve_edge`), so the client must add only the other one.
Works for exactly 1 or 3 anchors; corners and full-screen give 0 (`panelinterface.hpp:25-38`).

**Output removed:** the compositor sends `closed`. Quickshell closes the window, which sets `visible = false` and emits `closed`
(`surface.cpp:209`, `proxywindow.cpp:266-274`). It does not come back when the monitor does. Users are expected to wrap panels in
`Variants { model: Quickshell.screens }`.

**Hide and show:** the window is always destroyed and rebuilt. Reuse is disabled because Qt can attach a buffer before the new configure, which is a protocol error
(`wlr_layershell.cpp:108-115`).

**Reload:** the old window is handed to the new object if the namespace is unchanged, so the `wl_surface` survives and the bar does not flicker or re-tile windows
(`wlr_layershell.cpp:40-55`, `surface.hpp:29-31`). A change between opaque and transparent format still forces a new window (`proxywindow.cpp:145-156`).

**Teardown:** destroy the `zwlr_layer_surface_v1`, then the `wl_surface`.

### 2.2 Popup on a layer surface
Qt creates the `xdg_popup` with a null parent, then calls `attachPopup`, which sends `zwlr_layer_surface_v1.get_popup` before the popup's first commit
(`surface.cpp:255-274`). The `xdg_popup` pointer is fetched through `std::any`, which breaks on FreeBSD because of RTTI differences, hence the special case at 256-266.

Reposition always uses token 0 and sets `set_reactive`. The authors note that no compositor handles reactive well enough to test (`popupanchor.cpp:86-88`), so
they also reposition by hand whenever the parent moves (`popupanchor.cpp:98-100`).

### 2.3 Session lock
See section 3.

### 2.4 Idle notify
1. Wait until after reload, so the old and new monitors never coexist (`monitor.cpp:14-27`).
2. Pick a seat: last used, else default (`proto.cpp:42-48`).
3. `respectInhibitors` true: `get_idle_notification`. False: `get_input_idle_notification`, or a warning and fall back on v1 (`proto.cpp:32-40`).
4. `idled` sets `isIdle`, `resumed` clears it. Any parameter change destroys and recreates the object (`monitor.cpp:29-50`).

The countdown restarts at creation, so a reload resets idle timers.

### 2.5 Idle inhibit and shortcuts inhibit
Both follow the window's `wl_surface`: create the inhibitor when the surface appears, destroy it when it goes, rebuild on re-show
(`inhibitor.cpp:71-123`, `shortcuts_inhibit/inhibitor.cpp:85-151`). `enabled = false` is implemented as "window = null".

Two inhibitors on the same surface and seat are a protocol error, so shortcuts inhibit keeps a refcount per surface (`shortcuts_inhibit/proto.cpp:40-71`).
`active` is "compositor says active AND window has focus", because the protocol sends no `inactive` on focus loss (`inhibitor.cpp:22-27`).

### 2.6 Background effect
1. On surface creation: `get_background_effect(surface)`. A second object on one surface is a protocol error, so on reload the new instance steals the old one's
   protocol object (`qml.cpp:201-216`).
2. On polish: convert the region to surface-local coordinates, create a `wl_region`, `set_blur_region`, destroy the region (`qml.cpp:96-119`, `surface.cpp:21-35`).
   Empty means `set_blur_region(null)`.
3. Teardown: the effect object is destroyed just before the `wl_surface` (`qml.cpp:121-131`). When the config object dies first, the effect is kept alive until the
   surface goes, otherwise one frame would show without blur (`qml.cpp:233-244`).

### 2.7 Activation
Needs a recent input event. Order: get token object, `set_serial`, `set_surface`, `commit`, wait for `done`, destroy. If the protocol is missing it reports an
empty token rather than hanging (`activation.cpp:73-87`).

---

## 3. Session lock in depth

### 3.1 Normal sequence
1. `locked = true` calls `realizeLockTarget` (`session_lock.cpp:124-171`). A `realizing` flag stops re-entry from user code run during surface creation.
2. Check the protocol exists and a surface component is set. Otherwise abort, **leaving the session unlocked**.
3. Build the UI for every real output *before* asking for the lock, to shorten the blank period (`:147-149`). Placeholder screens and those without a `wl_output` are skipped (`:67-79`).
4. Send `lock`.
5. For each output: `get_lock_surface(surface, output)`. No bufferless commit is allowed here, unlike layer shell.
6. `configure(serial, w, h)`: ack, resize to exactly that size, render, commit.
7. `locked` arrives: `secure` becomes true.
8. `locked = false`: schedule the surfaces for deletion, send `unlock_and_destroy` (`:173-185`, `lock.cpp:23-33`).

### 3.2 Crash: how the desktop stays hidden
**The compositor provides the protection, not Quickshell.** The protocol says that if the client dies while locked the compositor must not unlock. Quickshell adds two things:

- **Deliberate fail-closed destroy.** If the lock object is destroyed without an unlock, Quickshell sends plain `destroy`, which is illegal while locked
  (`lock.cpp:16-21`; commit cdd5729 is titled "intentionally protocol error if lock is destroyed"). wlroots and smithay then kill the whole client and stay locked. Hyprland does not raise the error, but also stays locked.
- **Restart.** On a fatal signal the crash handler re-executes Quickshell (`crash/handler.cpp:58-159`), unless it had been running for under 10 seconds (`launch/main.cpp:67-71`).

What it does not do:
- **The restarted shell does not know it was locked.** The relaunch data has only the instance info and log settings (`core/instanceinfo.hpp:20-27`). Unless the user's config locks at
  startup, the user faces the compositor's fallback screen with no way to log in.
- **Protocol errors do not trigger a restart.** Qt calls `_exit(-1)` on them (Qt 6.10 `qwaylanddisplay.cpp:545-559`), which raises no signal.
- **The lock shares a process with everything else.** A crash in a tray icon, media widget or image decoder takes the lock screen down.

Taking over a dead lock is compositor policy. sway shows red and accepts a new lock client (`handle_abandon`, `handle_session_lock` in `sway/lock.c`). niri accepts a new client once the old one is
dead (`niri.rs`, `fn lock`). Hyprland's policy was not checked.

### 3.3 Output hotplug
- **Added:** the compositor must keep the new output blank until a lock surface appears. Quickshell reacts to `screenAdded`, `screenRemoved` and `primaryScreenChanged`, then creates the missing
  surfaces (`session_lock.cpp:54-58, 187-192`). No desktop exposure, only a short blank period.
- **Removed:** the surface for that output is deleted.
- **Hole:** if the component fails to produce a surface for the new output, `updateSurfaces` calls `unlock()` (`:95-100`). While locked, that **unlocks the session**. An error in the lock UI
  should never do this.
- **Crash risk:** an output that vanishes between the filter and surface creation hits `qFatal` (`session_lock/surface.cpp:31-35`). The session stays locked but loses its UI.

### 3.4 Reload
Config files are watched by default (`core/qmlglobal.hpp:61`), so saving a file, or a dotfile sync, reloads while locked. The new `WlSessionLock` takes over the old one's lock object
(`session_lock.cpp:34-43`), then applies its own `locked` value:

| Situation | Result |
|---|---|
| `locked` was set from code (as in the docs example) | The new object starts at false, so it calls `unlock()`. **The desktop is exposed.** (`:160-161`) |
| `locked` is true before reload hooks run (literal `true`, or a `PersistentProperties` earlier in the tree) | Creates a second lock surface per output while the old ones exist: `duplicate_output`. Fatal on wlroots and smithay; stays locked with no UI. Hyprland does not check. |
| `locked` is restored later (persistent object later in the tree, or in a singleton; singletons reload last, `generation.cpp:156-160`) | Unlocks, then locks again. **Brief exposure.** |
| Hard reload, or the old object is not matched (matching is by position or `reloadableId`, `reload.cpp:57-71, 92-106`) | New lock refused because one is active, then the old one is destroyed: the fail-closed path. Stays locked; process killed on wlroots and smithay, left running without a lock on Hyprland. |
| The new config has errors | The old one keeps running. Safe. (`rootwrapper.cpp:106-145`) |

**Why the duplicate surface happens.** Window handover needs the old object, but the preload step calls `updateSurfaces(false)` without it (`:149`). That creates fresh windows for every screen, so
the later `updateSurfaces(true, old)` (`:158`) finds nothing left to hand over. The preload came in commit 8ec245a (2024-06-18). wlroots check: `wlr_session_lock_v1.c`, `lock_handle_get_lock_surface`.

### 3.5 Protocol mistakes to avoid
1. **Unlocking too early.** `unlock()` sends `unlock_and_destroy` without checking that `locked` arrived (`lock.cpp:23-33`). The protocol forbids it, and wlroots and smithay treat it as fatal. sway sends
   `locked` at once, so the gap is tiny; niri waits up to 1 second for lock surfaces, so it is real there. Hyprland does not check.
   Plain `destroy` is no escape: wlroots rejects it too until `finished` is sent. The only correct move is to wait for `locked` or `finished`.
2. **`finished` after `locked`.** The protocol requires `unlock_and_destroy` in that case; Quickshell always sends `destroy` (`lock.cpp:25, 44-48`). wlroots 0.20.3 tolerates both.
3. **Exact size.** The buffer must match the last *acked* size or the client is killed. Quickshell had this bug: Qt's deferred resize "runs too late and causes a protocol error on reconfigure"
   (`session_lock/surface.cpp:90-93`, commit b05d98b). Its fix acks and resizes at once on the main thread while the render thread may still be presenting an old-size frame (inferred residual race).
4. **Null buffers.** Never allowed on a lock surface. Qt kept committing them, which needed three different workarounds: a dummy shm buffer (Qt < 6.9), swapping Qt's private surface pointer
   during init (6.9), and a proper virtual method (6.10+) (`session_lock/surface.cpp:96-207`).
5. **Exiting right after unlock.** The protocol says to do a `wl_display.sync` first, or the unlock may never be processed. Quickshell does not. Its event loop normally flushes in time (inferred).

### 3.6 What Minnow should do
- **Run the lock screen as its own process** (same binary, separate mode), with only the lock config and authentication loaded. A bar crash cannot affect it.
- **No hot reload while locked.** Offer an unlocked preview window for designing instead.
- **Explicit states:** `unlocked -> requested -> locked -> unlocking`, plus `finished`. An unlock during `requested` is remembered and sent when `locked` arrives.
- **Script errors never unlock.** On an error in the lock config, draw a built-in password prompt on that output.
- **A small supervisor** restarts the locker if it exits without a confirmed unlock, and the new one locks immediately.
- **Ack, attach and commit together** on one thread, only when a buffer of the acked size is ready.
- **Unlock only through the authentication result**, not a writable `locked = false` property.
- **Await `locked` before suspend.** That event exists for exactly this purpose.

---

## 4. Every hook into Qt's Wayland plugin

None of these are needed if Minnow owns its `wl_display`.

| Where | What it hooks | Direct libwayland equivalent |
|---|---|---|
| `init.cpp:22-34` | Checks Qt picked the "wayland" platform | `wl_display_connect` |
| `wl_proxy_safe_deref.cpp:15-40`, `CMakeLists.txt` (`--export-dynamic-symbol`) | Overrides `wl_proxy_get_listener` process-wide for QTBUG-145022 | Nothing |
| `xdgshell.cpp:7-12` | Binds `xdg_wm_base` a second time | One bind (and answer `ping`) |
| `popupanchor.cpp:19-20, 83, 111-114` | Finds Qt's `xdg_popup`; sets `_q_waylandPopup*` properties | Own positioner and popup |
| `platformmenu.cpp:18-64` | Same properties on QMenu | Nothing |
| `output_tracking.cpp:23-86` | `wl_output` to `QScreen` lookup, waiting for Qt to finish setup | Output table from the registry |
| `activation.cpp:47, 58-87` | Last input window, seat and serial from Qt | Keep the last serial per seat |
| `session_lock.cpp:67-79` | Filters Qt's placeholder screens | Real outputs only |
| `session_lock/session_lock.cpp:81-103` | Forces platform window creation, sets a shell integration | `get_lock_surface` |
| `session_lock/shell_integration.*`, `surface.*` | Subclasses Qt's shell surface; six Qt version checks | About one listener struct |
| `wlr_layershell/shell_integration.*`, `surface.*` | Same for layer shell, plus `std::any` popup lookup | `get_layer_surface`, `get_popup` |
| `wlr_layershell.cpp:108-115` | Window never reused, because of Qt buffer timing | Reuse is allowed: unmap, commit, wait for configure |
| `background_effect/qml.cpp:113, 121-222`, `surface.cpp:29-34` | Surface created/destroyed signals, event filter, region creation | Hooks on Minnow's own surface object |
| `idle_inhibit/inhibitor.cpp:71-103`, `proto.cpp:23-27` | Same surface tracking | Same |
| `idle_notify/proto.cpp:42-51` | Seat lookup | Own seat list |
| `shortcuts_inhibit/inhibitor.cpp:29-36, 85-122`, `proto.cpp:27-53` | Focus tracking, surface tracking, seat | `wl_keyboard.enter/leave` |
| Every manager class | `QWaylandClientExtensionTemplate` | Registry handler with `min(version)` |

Most depend on Qt private headers, which carry no compatibility promise. The history shows the price: separate fixes for Qt 6.7, 6.9 and 6.10.

---

## 5. Cost

- **Threads.** Qt runs two extra Wayland event threads per process (Qt 6.10 `initEventThread`), plus a render thread per window with the threaded render loop. Each lock surface is a full QQuickWindow.
- **A full frame per state change.** Changing only a margin or exclusive zone schedules a polish, and Qt 6 always renders and presents a frame after one (`qsgthreadedrenderloop.cpp`, `syncAndRender`: "this function
  always completes and presents a frame"). With direct Wayland these are a few requests and a bufferless commit, with no GPU work.
- **A timer behind each frame.** Qt arms a 100 ms check for missing frame callbacks (`qwaylandwindow.cpp`, `handleUpdate`).
- **Duplicate first state.** The constructor sends all state but does not record it, so the first polish resends every non-default value (`surface.hpp:85`, `surface.cpp:217-252`). Harmless but wasteful.
- **Idle and inhibit protocols cost almost nothing.** The compositor owns the timer; the client sleeps until an event.
- **Blur costs the compositor, not the client.** It should stay opt-in.

---

## 6. Traps for Minnow

1. **State changes on a hidden surface.** If the compositor stops sending frame callbacks, Qt marks the window unexposed after 100 ms and polishing stops, so new layer state is not sent. Seaside hides
   ordinary layers under fullscreen windows (`layer_scene.cpp`, `set_visibility`), so a Quickshell bar could not raise itself to Overlay there (from code, not tested). Minnow must commit protocol state
   independently of drawing.
2. **Seaside also hides Overlay surfaces during fullscreen**, unless they ask for exclusive keyboard focus on Top or Overlay. Volume OSDs and notifications will not show over a game.
3. **Output tracker bug.** `disconnect(app, nullptr, this, nullptr)` is meant to drop one signal but drops all, including `screenRemoved` (`output_tracking.cpp:53-60, 70-77`). After that, unplugged screens stay
   in the list as dangling pointers. Key Minnow's list on the registry name.
4. **Shortcut inhibitor use-after-free.** When its window is destroyed it does not clear the stored window pointer (`shortcuts_inhibit/inhibitor.cpp:80-83`), unlike the idle inhibitor
   (`idle_inhibit/inhibitor.cpp:65-69`). Toggling `enabled` later would read freed memory (from code, not reproduced).
5. **Shortcut inhibitor gives up too soon.** On the first `inactive` it disables itself (`inhibitor.cpp:165-173`). The protocol lets the user re-enable it, sending `active` again. Keep the object.
6. **Activation tokens can be shared by accident.** The callback listens to a per-window signal, so two requests in flight both fire on the first reply (`activation.cpp:62-68`). Tie each callback to its token.
7. **Version guards.** `set_layer` needs v2 and OnDemand focus needs v4; Quickshell checks neither (`surface.cpp:240-250`).
8. **Early layer change can be lost.** State is compared with defaults rather than what was sent, so changing a non-default value back to the default before the first polish is skipped. Narrow window.
9. **Null output.** Passing no output lets the compositor choose; Seaside uses the focused monitor and closes the surface at once if there is none.
10. **Popups need `get_popup` before their first commit**, and an input serial if they grab.
11. **Multi-seat.** Idle and shortcut objects use the last-used seat only.

Test coverage: these directories only have manual QML demos (four of them). Layer shell and session lock have none. Minnow should test the lock state machine against a headless compositor.

---

## 7. Lua API notes

**What confuses in QML**
- Three names for one thing: `aboveWindows`/`layer`, `focusable`/`keyboardFocus`. `focusable = true` also downgrades Exclusive to OnDemand.
- `exclusiveZone` changes `exclusionMode`, and in Auto mode reads back 0 instead of the real value.
- `namespace` silently does nothing after creation.
- `locked` sounds safe but means "requested". `secure` is the one that matters.
- `IdleMonitor.enabled` reads false when the compositor lacks support, although it was set to true (`monitor.hpp:46`). Hidden failure.
- `timeout` is in seconds; most other timers are in milliseconds.
- A panel without `Variants` disappears for good when its monitor is unplugged.
- Missing protocols only log a warning. Scripts cannot check.

**Suggested shape** (illustrative)

```lua
minnow.panel {
  name = "bar",                 -- fixed at creation; changing it later is an error
  outputs = "all",              -- "all" | "focused" | {"DP-1"}; follows hotplug
  edge = "top",                 -- edge = full-width bar; use anchors = {...} for the rest
  height = 32,
  margin = { top = 4 },
  reserve = "auto",             -- "auto" | "none" | "ignore" | number
  layer = "top",                -- background | bottom | top | overlay
  keyboard = "none",            -- none | on_demand | exclusive
  render = function(output) ... end,
}

minnow.idle.after("5m", { on_idle = dim, on_resume = undim, ignore_inhibitors = false })

local hold = minnow.idle.inhibit(window)   -- hold:release()

if minnow.supports("session_lock") then
  minnow.lock.start { config = "lock.lua", on_locked = suspend, on_failed = warn }
end
```

- **One name per concept**, strings instead of numeric enums, and an error naming the valid values on a typo.
- **`minnow.supports(name)`** for every optional protocol, listed in the docs with which compositors have it.
- **Per-output panels by default**, so hotplug works without a special pattern.
- **Units in the value** (`"5m"`, `"300ms"`), so nobody has to guess.
- **No `lock.locked = false`.** The lock config calls `auth.submit(password)` and Minnow unlocks on success.

---

## 8. Not verified
- No bug here was reproduced. The reload and early-unlock cases should be tried in a nested sway and niri before being reported upstream.
- Qt behaviour was read at 6.10.0; the user has Qt 6.12.1 installed.
- Hyprland, niri, sway and smithay were read only in their lock code, at main/master.
- A quick web search found no upstream issue matching the reload-while-locked failures; that is weak evidence either way.
- KWin, GNOME and COSMIC were not checked.
