# Compositor integration: Hyprland, i3/Sway, X11, and a backend interface for Minnow

Scope read in full: `src/wayland/hyprland/**` (3,491 lines of .cpp/.hpp, plus 4 XML files, CMake and 3 manual
QML tests) and `src/x11/**` (X11 panel 736 lines, i3 1,373 lines). There are no automated tests in either tree.
Also read because the answer depends on them: `src/wayland/windowmanager/*.cpp`, `src/windowmanager/*.hpp`,
`src/wayland/toplevel/wlr_toplevel.cpp`, `src/core/streamreader.*`, `src/core/model.hpp`, and Seaside's
`src/ipc.cpp`, `src/ipc_protocol.cpp`, `src/session_control.cpp`.

External sources checked 2026-12-24: git HEAD of sway, Hyprland, niri, labwc and hyprland-protocols (cloned to
`/tmp/claude-1000/s/053150058909/scratchpad/compositors-src/`), release tags via raw.githubusercontent.com, the
wayland-protocols GitLab API, and the wayland.app support tables.

Nothing was built or run. "Bug" below means found by reading code, unless an upstream issue is linked.
Unless another repository is named, `path:line` is relative to the Quickshell root.

---

## 1. What it does

### 1.1 Hyprland IPC (`src/wayland/hyprland/ipc`)

External interface: two Unix sockets in `$XDG_RUNTIME_DIR/hypr/$HYPRLAND_INSTANCE_SIGNATURE/`, falling back to
`/tmp/hypr/` (`connection.cpp:53-77`).
- `.socket2.sock`: one-way event stream, one `name>>data\n` line per event.
- `.socket.sock`: one request per connection, then the server closes it. `j/` prefix asks for JSON.
- `hyprland-toplevel-mapping-v1` (Wayland): turns a wlr-foreign-toplevel handle into a Hyprland window address.

| QML type | API |
|---|---|
| `Hyprland` singleton | `usingLua`, `requestSocketPath`, `eventSocketPath`, `focusedMonitor`, `focusedWorkspace`, `activeToplevel`, `monitors`, `workspaces`, `toplevels`; `dispatch()`, `monitorFor(screen)`, `refreshMonitors/Workspaces/Toplevels()`; signal `rawEvent(event)` |
| `HyprlandMonitor` | `id name description x y width height scale lastIpcObject activeWorkspace focused` |
| `HyprlandWorkspace` | `address id name active focused urgent hasFullscreen lastIpcObject monitor toplevels`; `activate()` |
| `HyprlandToplevel` | `address handle wayland title activated urgent lastIpcObject workspace monitor`; also an attached object on `Toplevel` |
| `HyprlandEvent` | `name data`; `parse(n)`. Reused object, invalid after the handler returns |

### 1.2 Hyprland Wayland extensions

| Type | Protocol | API |
|---|---|---|
| `GlobalShortcut` | `hyprland-global-shortcuts-v1` | `appid name description triggerDescription pressed`; signals `pressed() released()` |
| `HyprlandFocusGrab` | `hyprland-focus-grab-v1` | `active`, `windows`; signal `cleared()` |
| `HyprlandWindow` (attached) | `hyprland-surface-v1` v2 | `opacity`, `visibleMask` |

### 1.3 i3/Sway IPC (`src/x11/i3/ipc`)

External interface: `$I3SOCK`, then `$SWAYSOCK`. Binary framing: `i3-ipc` + u32 length + u32 type + JSON. It lives
under `src/x11` but builds without X11 (`src/CMakeLists.txt:32`).

| QML type | API |
|---|---|
| `I3` singleton | `socketPath focusedWorkspace focusedMonitor monitors workspaces`; `dispatch() refreshMonitors() refreshWorkspaces() findWorkspaceByName() findMonitorByName() monitorFor()`; signals `rawEvent connected` |
| `I3Workspace` | `id name number num(deprecated) urgent active focused monitor lastIpcObject`; `activate()` |
| `I3Monitor` | `id name power activeWorkspace focusedWorkspace(deprecated) x y width height scale focused lastIpcObject` |
| `I3IpcListener` | `subscriptions`; signal `ipcEvent(event)`. Opens its own socket |

There is no window list at all. `GetTree` is declared (`connection.hpp:22`) but never sent.

### 1.4 X11 panel (`src/x11/panel_window.*`)

Registers its own `PanelWindow` when the Qt platform is `xcb` (`init.cpp:15-28`). It reimplements layer-shell by
hand: position from anchors, `_NET_WM_STRUT` and `_NET_WM_STRUT_PARTIAL` for exclusive zones, `_NET_WM_DESKTOP =
0xffffffff` for sticky, dock window type through a private Qt property, and its own panel stacking.

---

## 2. How it works

### 2.1 Hyprland: startup and state sync

1. Constructor sends `j/status` to learn whether Hyprland is in Lua config mode (`connection.cpp:89-96`).
2. In that reply it connects the event socket and fires `j/monitors`, `j/workspaces`, `j/clients`
   (`connection.cpp:101-104`). So startup is 4 request connections plus the event socket.
3. After that, state is patched by events. No timers and no polling.

**Every request made to the compositor:**

| Trigger | Request | Where | Why |
|---|---|---|---|
| Singleton first used | `j/status` | `connection.cpp:89` | dispatcher syntax differs in Lua mode |
| After status | all three | `connection.cpp:102-104` | initial snapshot |
| `configreloaded` | all three | `connection.cpp:288-291` | anything may have changed |
| `monitoraddedv2` | `j/monitors` | `connection.cpp:317` | event has no geometry; focus may have moved |
| `createworkspacev2` (unknown name) | `j/workspaces` | `connection.cpp:362` | event has no monitor |
| `destroyworkspacev2` if any monitor has no active workspace | `j/monitors` | `connection.cpp:392-400` | unplug creates and destroys a temporary workspace and leaves a null |
| every `fullscreen` | `j/workspaces` | `connection.cpp:488` | event does not say which window or workspace |
| script calls `refresh*()` | one | `qml.cpp:48-50` | "Many actions that will invalidate state don't send events" (`qml.hpp:59`) |
| `dispatch()`, `activate()` | one | `connection.cpp:216` | action |

So switching to an empty workspace costs one new socket connection and a full workspace list, every time.

**Events used:** `configreloaded monitoraddedv2 monitorremoved createworkspacev2 destroyworkspacev2 focusedmon
workspacev2 moveworkspacev2 renameworkspace changeworkspaceid fullscreen openwindow closewindow movewindowv2
windowtitlev2 activewindowv2 urgent` (`connection.cpp:287-618`).
**Not used, only visible through `rawEvent`:** `activespecial(v2)`, `submap`, `activelayout`, `pin`, `minimized`,
floating changes, group events, `openlayer`/`closelayer`, `screencast(v2)`, `bell`, `custom`, `kill`.
Special (scratchpad) workspaces therefore have no "is it showing" state in the API.

**Pre-emptive objects.** Hyprland refers to things before announcing them, so lookups can create stubs:
- monitors before `monitoradded` (`connection.cpp:298-300`)
- windows titled before `openwindow` (`:586-588`), urgent before `openwindow` (`:614`)
- monitors asked for by a script before the first snapshot (`monitorFor`, `:815-823`)

**Deletion order.** Monitors are deleted on the next loop turn because later events still name them
(`:339-343`). Workspaces are deleted at once (`:389`).

**Lists are matched linearly** on every event, by name or address.

**IDs changed in Hyprland 0.57.** Workspaces now have a string "address"; numeric `id` is only a fallback and is
-1 for unnumbered ones (`workspace.hpp:22-29`, `workspace.cpp:23-28`).

### 2.2 Window identity in Hyprland

There are two window lists that do not share a key: wlr-foreign-toplevel handles and Hyprland addresses. The
mapping protocol bridges them, one request per window (`toplevel_mapping.cpp:54-63`). The result is two
`HyprlandToplevel` objects per window: the real one, and one attached to the Wayland `Toplevel` whose only job
is `.handle` pointing at the real one (`hyprland_toplevel.cpp:40-58`, `connection.cpp:153-180`).

### 2.3 Global shortcuts

Compositor config chooses the key; the client only registers a name. A process-wide manager refcounts
`(appid, name)` because registering a duplicate is a fatal protocol error (`manager.cpp:15-43`, XML line 51).
It outlives config reloads, which is what makes hot reload safe.

### 2.4 Focus grab

A whitelist of surfaces keeps input; a click elsewhere clears it. Hard parts:
- Windows may not have a `wl_surface` yet, so additions wait for `surfaceCreated` or first show
  (`grab.cpp:21-53`).
- Changes are batched, then `commit` (`grab.cpp:71-96`).
- `active` is two values: requested (`targetActive`) and real (`grab->isActive()`). Setting it to true does not
  read back as true until a visible window joins (`qml.cpp:21-34`).

### 2.5 Surface extensions

- Only one `hyprland_surface_v1` may exist per `wl_surface`, so on reload the new object steals the old one
  through a dynamic property on the Qt window (`surface/qml.cpp:206-219`).
- Destroying the extension before the surface shows one full-opacity frame, so it is kept alive until the
  surface goes (`surface/qml.cpp:237-247`).
- An empty visible region means "unset", so a really empty mask is sent as a 1x1 rect at (-1,-1)
  (`surface/qml.cpp:130-132`).
- The region is in buffer pixels, not logical ones, so it is scaled by DPR (`surface/qml.cpp:125-128`).

### 2.6 i3/Sway

One socket carries events, queries and command replies. It subscribes to `workspace` and `output` only
(`controller.cpp:42`).

| Trigger | Request | Where |
|---|---|---|
| connected | subscribe, `GET_WORKSPACES`, then `GET_OUTPUTS` | `connection.cpp:87`, `controller.cpp:55-60` |
| any `output` event | `GET_OUTPUTS` | `controller.cpp:212-216`; the event only ever says "unspecified" |
| `workspace::reload` | `GET_WORKSPACES` | `controller.cpp:314-316` |
| script | either | `qml.cpp:27-28` |

Order matters: workspaces before outputs, or no focus is found at launch (`controller.cpp:56-57`).
Switching to a workspace that does not exist yet emits `init`, and focus information is incomplete there
(`controller.cpp:241-242`).

### 2.7 X11

- AwesomeWM misplaces the window unless geometry is set twice, so every update sets the geometry, then on the
  next loop turn sets 0,0,0,0 and the real value again (`panel_window.cpp:310-316`).
- Struts are measured from the edge of the whole X screen, so inner-monitor edges need offsets. Many window
  managers get this wrong, hence the `QS_NO_XINERAMA_STRUTS` switch (`panel_window.cpp:327-357`).
- `virtualGeometryChanged` fires repeatedly with the same value (`panel_window.cpp:228-235`).
- Panels must subtract each other's zones by hand, in creation order (`panel_window.cpp:246-266`).

---

## 3. Cost

- **No idle cost of its own.** No timers or polling here. All cost is per event and per object.
- **Hyprland events cannot be filtered.** Every connected client gets everything. A title change on the focused
  window sends four lines: `windowtitle`, `windowtitlev2`, `activewindow`, `activewindowv2` (Hyprland
  `src/desktop/view/window/Window.cpp:915-936`). A terminal spinner or a browser tab wakes the shell each time,
  even if the script shows only workspaces. `rawEvent` is emitted for each one (`connection.cpp:149`).
- **Sway workspace events are heavy.** Each `focus` event carries the full recursive container tree of both the
  old and the new workspace (Sway `sway/ipc-server.c:295-320`). Quickshell parses it all, reads six fields, and
  keeps the whole thing in `lastIpcObject` (`i3/ipc/workspace.cpp:33-46`).
- **`lastIpcObject` keeps a parsed JSON tree per monitor, workspace and window** (`workspace.hpp:46`,
  `monitor.hpp:33`, `hyprland_toplevel.hpp:45`). A Hyprland monitor record includes every available mode
  (Hyprland `src/ipc/s1/Commands.cpp:225-300`).
- **Re-queries make the compositor work too.** It builds the JSON on its own event loop.
- **Object count.** Each window is a QObject with 6 bindable properties, plus a second full copy if a script uses
  the attached form. Each workspace embeds a list model.
- **Dependencies.** The three surface/focus modules need Qt private headers (`qwaylandwindow_p.h`,
  `qhighdpiscaling_p.h`), so they are tied to an exact Qt version. X11 adds libxcb.
- **Lazy by design, worth keeping.** Nothing connects until a script touches the singleton
  (`connection.cpp:277`, `controller.cpp:84`).

---

## 4. Verdicts

| Component | Verdict | Reason |
|---|---|---|
| Workspaces from Hyprland/i3 sockets | CHANGE | Use `ext-workspace-v1`. Hyprland, Sway 1.12, niri, labwc, COSMIC, Mango and Jay have it now, on the Wayland fd Minnow already polls |
| Window list from Hyprland socket | CHANGE | Default to wlr-foreign-toplevel; use IPC only when a script needs window-to-workspace mapping |
| Monitor geometry from IPC | STRIP | `wl_output` and `xdg-output` already say this |
| `hyprland-toplevel-mapping-v1` | STRIP | Hyprland, Sway and niri IPC all expose the `ext-foreign-toplevel-list` identifier directly |
| `lastIpcObject` | STRIP | Unbounded memory, stale by design. Offer an explicit `query()` instead |
| `refresh*()` in the script API | STRIP | It pushes sync bugs onto users. The backend owns correctness |
| `dispatch()` / raw events | KEEP | Compositor-specific by nature. Keep as a clearly named escape hatch |
| Global shortcuts | CHANGE | One hotkey API with several providers (section 7.5) |
| Focus grab | CHANGE | Use `xdg_popup.grab` for menus everywhere; the Hyprland protocol is optional and later |
| `HyprlandWindow.opacity` | STRIP | `alpha-modifier-v1` covers fades. It does not fade blur, which is the only loss |
| `HyprlandWindow.visibleMask` | LATER | A real GPU saving for big transparent surfaces, but on Hyprland and flakewm only |
| i3 (X11) support | STRIP | X11 only |
| Sway IPC | LATER | Only for window-to-workspace mapping, modes and commands. Not needed for a workspace bar |
| X11 panels | STRIP | 736 lines of per-window-manager workarounds, plus a second windowing path everywhere |

---

## 5. Traps

### Bugs in Quickshell that Minnow must not copy

1. **A slow client is dropped and never reconnects.** Hyprland removes an event client with 64 queued events
   (0.55 and 0.56 `src/managers/EventManager.cpp`; HEAD `src/ipc/s2/Unix.cpp`, `MAX_QUEUED_EVENTS`). niri does
   the same at 64 (`src/ipc/server.rs:43,116-131`), Seaside at 256 records or 1 MiB (`src/ipc.cpp`), Sway at 4 MB
   (`sway/ipc-server.c`). Quickshell only logs the disconnect (`connection.cpp:124-126`; i3 `connection.cpp:191`),
   so the bar freezes on old state until restart. Any long stall in a script can cause this.
2. **Active window goes stale on an empty workspace.** Hyprland sends `activewindowv2` with empty data when
   nothing is focused (HEAD `src/desktop/state/FocusState.cpp:163,276`; also in 0.55 to 0.57.2). The parse fails
   and the handler returns early (`connection.cpp:596-601`), so `activeToplevel` keeps the old window.
3. **Active window is null at startup** until focus changes. Nothing seeds it. Upstream PR #795, open:
   https://github.com/quickshell-mirror/quickshell/pull/795
4. **Refreshes are dropped, not queued.** If one is in flight, a new one returns immediately
   (`connection.cpp:661,750,846`). A change after the server built its reply is lost, and a "create missing"
   refresh is lost behind an "update only" one.
5. **Snapshots race events.** They use different sockets with no sequence number. An old `j/clients` reply can
   re-add a window whose `closewindow` was already handled. `refreshToplevels` never removes anything
   (`connection.cpp:749-791`), so the ghost stays.
6. **Replies are read once.** The first `readyRead` is taken as the whole reply (`connection.cpp:190-194`), but
   Hyprland writes non-blocking and resumes later (HEAD `src/ipc/s1/Unix.cpp`, `CUnixPeer::flush`). A split
   reply is invalid JSON, parsed as an empty list. For monitors that deletes every monitor
   (`connection.cpp:886-898`). Read until EOF instead. Likely only with large replies (inferred).
7. **`HyprlandMonitor.focused` can stay false.** Its binding is installed only by `updateInitial`
   (`monitor.cpp:26-28`), which `refreshMonitors` never calls for monitors it creates (`connection.cpp:872-881`).
   It works only for monitors first seen through an event or `monitorFor()`.
8. **A moved workspace loses `active`.** `moveworkspacev2` sets the workspace's monitor but not either monitor's
   active workspace (`connection.cpp:427-437`). That matches upstream issue #64, still open:
   https://github.com/quickshell-mirror/quickshell/issues/64
9. **`workspacev2` is assumed to mean the focused monitor** (`connection.cpp:416-426`), because the event does not
   name one. A change on another monitor can then be credited to the wrong one (inferred). When Hyprland changes a
   workspace with its internal no-focus flag, it sends no `workspacev2` at all (HEAD `src/output/Monitor.cpp`),
   so event-only tracking of each monitor's active workspace cannot be complete.
10. **Renamed workspaces break on Hyprland 0.57.** `openwindow` and `focusedmon` now send the address, not the
    display name (0.57.2 `Window.cpp:1443`, `FocusState.cpp:283-286`; 0.56 sent the name). Quickshell looks them
    up by name (`connection.cpp:408,500`). For workspace 1 renamed "web", new windows are ignored and the active
    workspace becomes null (inferred from both sources).
11. **i3 rename is lost.** The handler searches for the new name, which is not in its list yet
    (`controller.cpp:302-313`). The next focus event then creates a workspace that is never added to the list
    (`controller.cpp:277-281`). Match by `id`.
12. **i3 dangling pointer.** Focus events set `bFocusedMonitor` directly (`controller.cpp:130,288`), skipping the
    destroy hook in `setFocusedMonitor`. Unplugging that monitor deletes the object (`controller.cpp:203-206`)
    and leaves the pointer.
13. **i3 `activate()` breaks for named workspaces.** It sends `workspace number N` (`i3/ipc/workspace.cpp:63`),
    and N is -1 when the name has no leading digit.
14. **i3 parser can stall.** One unknown type or bad JSON stops the loop with later messages still buffered, so
    they wait for the next read (`i3/ipc/connection.cpp:158-169`).
15. **`I3.monitorFor()` returns null at startup** and nothing re-evaluates it (`controller.cpp:320-324`). The
    Hyprland version creates a stub to avoid this.
16. **Attached toplevels leak.** They are parented to the IPC singleton, not to the window
    (`hyprland_toplevel.cpp:161`), so they outlive it (inferred).
17. **Hidden build dependency.** `connection.cpp` includes the toplevel mapping header unconditionally, but CMake
    adds those sources only with `WAYLAND_TOPLEVEL_MANAGEMENT` (`ipc/CMakeLists.txt:20-35`).
18. **A shortcut that never registered still unregisters.** The `GlobalShortcut` destructor always calls the
    manager's unregister (`global_shortcuts/qml.cpp:13-18`), so a half-set-up object can drop the refcount held by a
    working one with the same name (inferred).
19. **Outside my files, found on the way:** `canRemove` is never copied from ext-workspace, so
    `Windowset.remove()` always refuses (`src/wayland/windowmanager/windowset.cpp:156-169,194`).
    `WindowManager` has no provider on X11, so using it there calls an empty `std::function`
    (`src/windowmanager/windowmanager.cpp`; inferred).

### Protocol and format quirks

- **Commas are not escaped in Hyprland events.** You must know the field count, and only the last field may contain
  commas (`connection.cpp:239-258`). A comma in a workspace name breaks `openwindow`, where the name is field 2.
- **Hyprland cuts event data at 1024 bytes** and turns newlines into spaces (HEAD `src/ipc/s2/S2.cpp`). A long
  title may be cut inside a UTF-8 character, so validate it.
- **Dispatcher syntax depends on Hyprland's config mode** (`workspace.cpp:165-180`). Names must be escaped for Lua.
- **After subscribing on i3, request order is no longer guaranteed.** i3's own docs advise a separate connection:
  https://i3wm.org/docs/ipc.html
- **Do not trust env vars alone.** `I3SOCK`, `SWAYSOCK` and the Hyprland signature can be inherited by a nested or
  later session. Suggestion: compare `SO_PEERCRED` pid of the Wayland socket and the IPC socket.
- **ext-workspace ids are mostly missing.** Hyprland sends none (HEAD `src/protocols/ExtWorkspace.cpp`), Sway
  passes NULL (`sway/tree/workspace.c:194`), niri sends one only for named workspaces
  (`src/protocols/ext_workspace.rs:9-11`). You cannot reliably match these handles to IPC workspaces.
- **ext-workspace order differs.** niri sends 2D coordinates (0, index); Hyprland sends 1D numbers, and only when
  every workspace on that output is numbered; Sway sends none that I found.
- **Privileged globals.** Sway hides ext-workspace, foreign-toplevel and layer-shell from sandboxed clients
  (`sway/server.c`, `is_privileged`), so a missing global can mean "sandboxed".
- **`already_taken` and duplicate `hyprland_surface` are fatal.** They kill the whole shell, not one component.
- **Focus-grab removal of a hidden window** may pass a null surface (`grab.cpp:55-63`; inferred).

---

## 6. What standard protocols cover today

### 6.1 Compositor support

wayland.app lists **Sway 1.11** with no ext-workspace. That table is out of date: Sway 1.12, released 2026-05-25,
added it (https://phoronix.com/news/sway-1.12-released, confirmed in the 1.12 tag's `sway/tree/workspace.c`).

| Compositor | ext-workspace-v1 | ext-foreign-toplevel-list-v1 | wlr-foreign-toplevel-mgmt | layer-shell |
|---|---|---|---|---|
| **Seaside** 2.2.1 | **no** | yes | **no** | yes (v5) |
| Hyprland 0.57.2 | yes, since 0.50 | yes | v3 | v5 |
| Sway 1.12 | yes, new in 1.12 | yes | v3 | v5 (from the 1.12 tag) |
| niri 26.04 | yes, since 25.08 | yes | v3 | v5 |
| labwc 0.20.x | yes, since 0.8.3 | yes | v3 | v4 |
| Mango 0.16.3 | yes | yes | v3 | v4 |
| Jay 1.14 | yes | yes | v3 | v5 |
| COSMIC 1.11 | yes | yes | no (own protocol) | v5 |
| river 0.5 | no | yes | v3 | v4 |
| Wayfire 0.9 | no | no | v3 | v4 |
| KWin 6.7 | no | no | no (own protocols) | v5 |
| Mutter 51 | no | no | no | no |

Sources: https://wayland.app/protocols/ext-workspace-v1 ,
https://wayland.app/protocols/ext-foreign-toplevel-list-v1 ,
https://wayland.app/protocols/wlr-foreign-toplevel-management-unstable-v1 ,
https://wayland.app/protocols/wlr-layer-shell-unstable-v1 . "Since" versions come from checking source at release
tags. Seaside comes from its own source (`src/window_capture.cpp:807`, `src/layer_scene.cpp:492`).

### 6.2 Feature by feature

| Quickshell feature | Standard replacement | Status |
|---|---|---|
| Workspace list, name, active, urgent, output, activate | `ext-workspace-v1` | Works now |
| Hide special workspaces, move workspace to monitor, create, remove | `ext-workspace-v1` hidden state and capabilities | Works now, per compositor capability |
| Window list, title, app id, activated, fullscreen, outputs | `wlr-foreign-toplevel-management` v3 | Works now, except COSMIC, KWin, Mutter, Seaside |
| Activate, close, minimise, maximise a window | same | Works now |
| Window icon rectangle, parent | same | Works now |
| Monitor name, position, size, scale | `wl_output` v4, `xdg-output` | Works now |
| Click-outside dismissal of menus | `xdg_popup.grab` | Works now; closes the popup, cannot keep it open |
| Window fade | `alpha-modifier-v1` | Hyprland, Sway, KWin, labwc, COSMIC, Mango; **not niri**. https://wayland.app/protocols/alpha-modifier-v1 |
| Background blur | `ext-background-effect-v1` | Hyprland, KWin, niri, COSMIC, Mutter; not Sway or labwc. https://wayland.app/protocols/ext-background-effect-v1 |
| Global hotkeys | `xx-hotkey-v1` | Experimental, merged 2026-09-10. Hyprland 0.57, flakewm; niri in its next release |
| **Which workspace a window is on** | none | Draft MR !474; its author states no implementations yet |
| **Which workspace or output is focused** | none | MR !486 open since 2026-01 |
| **Per-window urgency** | none | not in wlr v3; state draft !196 still open |
| Workspace has a fullscreen window | none | derive from windows on the active workspace only |
| Move window to workspace | none | part of !474 |
| Submaps/modes, keyboard layout, overview | none | specific by nature |
| Arbitrary commands, raw events | none | specific by nature |

MR status is from the wayland-protocols GitLab API; latest release is 1.50 (2026-10-29).
https://gitlab.freedesktop.org/wayland/wayland-protocols/-/merge_requests/474 and `/486`, `/196`.

**Bottom line.** A workspace bar plus a taskbar needs no compositor-specific code on Hyprland, Sway 1.12, niri,
labwc, Mango or Jay. What remains specific is four gaps (window-to-workspace, focused workspace/output, urgent
windows, moving windows) and three things that always will be (modes, overview and similar state; raw commands; raw
events). The first two gaps are the ones bars actually hit: highlighting the focused monitor's workspace, and
showing icons or an "occupied" dot per workspace.

---

## 7. Proposed backend interface

### 7.1 Rules the evidence supports

1. **Protocols are the default backend, IPC is an upgrade.** With no IPC module, everything in "works now" works.
2. **One source per kind of data. Never merge two lists of the same thing.** Most of Quickshell's Hyprland
   complexity (mapping protocol, attached twin objects, address races) comes from joining wlr handles to IPC
   windows. ext-workspace handles cannot be matched either (section 5). So when an IPC backend supplies windows,
   it supplies workspaces too, and the protocol versions are not bound.
3. **Ask only for what scripts use.** The core passes the backend a set of wanted topics. A workspace-only bar on
   Hyprland then never opens the event socket and never wakes on title changes.
4. **The backend owns consistency.** No `refresh()` in the public API. A disconnect means reconnect and full
   resync, never a frozen bar.
5. **Changes are published once per batch**, like ext-workspace's `done`, so scripts never see half a change.
6. **Capabilities are data.** Scripts ask what works instead of checking compositor names.

### 7.2 What it must cover

```cpp
// Design sketch only. All calls and callbacks on the main loop. No threads.
enum class Topic : uint32_t { workspaces=1, windows=2, focus=4, keyboard=8, mode=16, raw=32 };
enum class Cap   : uint32_t { ws_activate, ws_create, ws_remove, ws_move_output, win_activate, win_close,
                              win_state, win_move_workspace, win_workspace_known, win_urgent,
                              focus_known, mode, keyboard_layout, raw_command, raw_events };

struct Workspace {
    std::string key;              // opaque, unique this session; never shown, never parsed
    std::string name;             // for display
    std::optional<int> index;     // position on its output, when the compositor has one
    std::vector<OutputKey> outputs;   // a group may span several outputs
    bool active, urgent, hidden;
    std::optional<bool> focused;  // nullopt = the compositor does not say
};
struct Window {
    std::string key, app_id, title;
    std::string toplevel_id;             // ext-foreign-toplevel identifier; needed for thumbnails
    std::optional<std::string> workspace; // nullopt = unknown, "" = on none
    bool active, fullscreen, maximized, minimized, floating;
    std::optional<bool> urgent;
};

struct Sink {                       // implemented by the core
    void replace(Topic, Snapshot);  // full truth; the core diffs it
    void apply(Delta);              // upsert or remove by key
    void done();                    // publish to scripts now
    void capabilities(CapSet);
    void raw(std::string_view name, std::string_view payload);
};
struct Backend {
    virtual std::expected<void, Error> start(Topics wanted, Sink&) = 0;
    virtual void set_topics(Topics) = 0;            // may connect, disconnect or resubscribe
    virtual std::span<const PollFd> fds() = 0;      // joined to the one epoll loop
    virtual void on_ready(int fd) = 0;
    virtual void command(Command, Completion) = 0;  // typed; always completes with ok or a reason
    virtual void raw_command(std::string_view, Completion) = 0;
};
```

Kept out on purpose, as separate small services: output geometry, hotkeys, popup grabs, blur and opacity. They
come from protocols and do not depend on which workspace backend is active.

### 7.3 How each compositor syncs, and what the backend must hide

| Compositor | Sync model | What the backend does |
|---|---|---|
| **niri** | One stream: full state first, then changes (`niri-ipc/src/state.rs`) | Feed straight into the sink. The model to copy |
| **Seaside** | Snapshot plus events, each stamped with `seq` (`src/ipc.cpp`, `reply` and `publish`) | Subscribe, query, drop events with `seq` <= the reply's. Exact, no races |
| **Sway** | Ordered replies, unstamped events, whole trees in events | Two connections. Treat events as "something changed", re-query once per loop turn |
| **Hyprland** | Separate unstamped sockets, partial events, one connection per request | Connect events first, buffer them, query, `replace()`, then replay. On doubt mark dirty and re-query, never drop |
| **protocol only** | Atomic by `done` | Direct mapping |

"Mark dirty" fixes traps 4 and 5: at most one query in flight, and a change during it schedules exactly one more.

### 7.4 What each would plug in

| Need | Protocol default | Seaside | Hyprland | Sway | niri |
|---|---|---|---|---|---|
| Workspaces | ext-workspace | `query.workspaces`, `workspace.changed` | `j/workspaces` + events | `GET_WORKSPACES` + `workspace` | event stream |
| Window's workspace | unknown | `workspace_id` | `j/clients`, `openwindow`, `movewindowv2` | `GET_TREE` | `workspace_id` |
| Focused output/workspace | unknown | `window.focused` | `focusedmon`, `workspacev2` | `focused` fields | `WorkspaceActivated` |
| Link to ext-toplevel id | n/a | `query.window_capture` only, one window at a time | `stableId` in `j/clients` | `foreign_toplevel_identifier` | id is the decimal window id |
| Focus a window | wlr `activate` | **missing** | dispatch | `[con_id=N] focus` | `FocusWindow` action |
| Mode / layout | none | none | `submap`, `activelayout` | `mode`, `input` | keyboard layout events, overview |

COSMIC could plug in through `zcosmic_toplevel_info_v1` v3, which already links windows to ext-workspace handles
(`ext_workspace_enter`), and KWin through `plasma-window-management` and its virtual desktop events. Both are
Wayland protocols, so the interface must not assume a backend is a socket.

**Consider allowing backends in Lua too**, with the same contract: `minnow.wm.register_backend{...}` over a
line/frame socket helper with native JSON. "Others can plug in" then does not mean patching C++. Keep the protocol
backend and Seaside native.

### 7.5 Hotkeys and menu dismissal

Hotkeys, one API with a provider chosen at runtime:

| Provider | Who picks the key | Where |
|---|---|---|
| Compositor bind runs `minnow msg <action>` | user, in compositor config | everywhere, including Seaside via `exec` binds |
| `xx-hotkey-v1` | the script | Hyprland 0.57+, niri next release; experimental, may change |
| `hyprland-global-shortcuts-v1` | user, in Hyprland config | Hyprland, flakewm |
| GlobalShortcuts portal (D-Bus) | user, in a dialog | later; needs a portal backend that supports it (see section 9) |

Make the first one the documented default: it works everywhere, at the price of one short-lived process per press.
The API must separate "action name" (always) from "suggested key" (only some providers).

Menus: use `xdg_popup.grab`. It needs a recent input serial, so the menu must open from the click or key handler.
For "keep focus but do not close", offer the Hyprland protocol later.

### 7.6 What Seaside itself is missing (the user owns both sides)

1. **No way to focus a chosen window.** `action.focus` takes only a direction (`src/ipc_protocol.cpp:81-127`), and
   wlr-foreign-toplevel is absent. A taskbar on Seaside cannot do click-to-focus today.
2. **No `ext-workspace-v1`.** wlroots 0.20 ships a ready helper, `wlr_ext_workspace_v1.h`.
3. **No `wlr-foreign-toplevel-management`.** Also a wlroots helper. Items 2 and 3 would make Waybar, Quickshell and
   Minnow's protocol backend work on Seaside with no Seaside-specific code.
4. **No title or app id change event.** `window.changed` covers workspace and flags only
   (`src/session_control.cpp:458-485`). Titles must come from ext-foreign-toplevel-list.
5. **No toplevel identifier in `query.windows`**, so joining the two takes one request per window.
6. **`window.attention` is an event with no queryable state.** A shell started later misses it.
7. `events.subscribe` has no topic filter.

The `seq` design is already better than Hyprland's or Sway's and should stay.

---

## 8. Lua API notes

**What confuses in the QML API**
- Three APIs for one idea: `Hyprland.workspaces`, `I3.workspaces`, `WindowManager.windowsets`. Configs are written
  for one compositor and break on others.
- `active` (shown on its monitor) and `focused` (shown on the focused monitor) are easy to swap.
- `Toplevel.HyprlandToplevel.handle` is a `HyprlandToplevel` inside a `HyprlandToplevel`; the outer one has an
  empty title and no workspace.
- `GlobalShortcut` has a property and a signal both called `pressed` (`global_shortcuts/qml.hpp:41,82`).
- `lastIpcObject` looks live and is not.
- `HyprlandEvent` is invalid after the handler returns (`connection.hpp:35-37`).
- The compatibility notes for `address` and `id` use `// >` instead of `/// >`, so they miss the generated docs
  (`workspace.hpp:22-28`). The focus-grab docs link to the wrong protocol file (`focus_grab/qml.hpp:54`).
- `usingLuaChanged` is declared but never forwarded (`ipc/qml.cpp:13-38`).
- Docs say to call `refreshX()` "if required", without saying when.

**Clearer shape**

```lua
local wm = minnow.wm

wm.workspaces:on_change(function(list) ... end)   -- full list, already consistent
for _, ws in ipairs(wm.workspaces:get{ output = "DP-1" }) do
  -- ws.key, ws.name, ws.index, ws.visible, ws.focused, ws.urgent, ws.windows
end
ws:activate()

wm.windows:get{ workspace = ws }     -- each has key, app_id, title, workspace, focused
win:focus()  win:close()  win:move_to(ws)

wm.supports("window_workspace")      -- false: ws.windows and win.workspace are nil
wm.compositor                        -- "seaside" | "hyprland" | "sway" | "niri" | "unknown"

wm.raw.command("...")                -- compositor-specific, and it looks that way
wm.raw.on_event(function(name, payload) ... end)

minnow.action("launcher.toggle", { key = "Super+Space" }, function() ... end)
```

- Use `visible` and `focused`, not `active` and `focused`.
- Unknown is `nil`, never a plausible default like `false` or `-1`.
- Plain tables with copied values. No object outlives its data.
- `key` is documented as opaque, so nobody sorts or parses it.
- Every action returns `ok, err`. Quickshell only logs a failed dispatch (`connection.cpp:216-231`).
- Unsupported calls return an error naming the compositor and what it lacks. That is the message an AI agent can
  act on.

---

## 9. Not verified

- No behaviour was tested on a running compositor.
- Support for Mango, Jay, river, Wayfire, KWin, COSMIC and Mutter comes from wayland.app tables only, and that
  table was wrong about Sway. Recheck at implementation time.
- Sway `window` events seem not to name the workspace, which is why the table says `GET_TREE` (inferred).
- GlobalShortcuts portal backend support could not be confirmed from a primary source, except niri's docs, which
  say it arrives in the next release through the GNOME portal.
- No memory or wakeup measurements were taken.
