# Seaside fit: what Minnow gets, what it must avoid, what Seaside must add

Scope: Seaside 2.2.1 at commit 455abec, read-only. Nothing was built or run, so every behaviour below
comes from reading the source, not from a live test. Seaside paths are relative to the Seaside root. Paths starting `qs:` are
relative to the Quickshell root (commit 9b0f339). `wlr:` means the unpatched wlroots 0.20.2 source; the
Seaside patch does not touch its layer-shell file.

## Verdicts

| Seaside component | Verdict for Minnow |
|---|---|
| Layer shell (v5) | Ready. Good enough for bars, docks, launchers, notifications and wallpaper. |
| Output capture, window capture | Ready, and more standard than what Quickshell uses. Use one-shot captures. |
| IPC queries, settings, workspaces | Ready for a bar and a workspace switcher. |
| IPC for a task list | Not ready: no focus-by-ID, no title/app_id/icon events. Workarounds exist. |
| Blur behind shell surfaces | Missing. Only windows are blurred. |
| Session lock, idle notify | Missing. No safe lock screen and no idle daemon until Seaside adds them. |
| Toplevel management, ext-workspace | Missing. Quickshell configs that use the generic modules see nothing. |
| Build, test and error conventions | Copy them, with the changes in section 5. |

## 1. Wayland protocols

### 1.1 Exposed

| Global | Version | Source |
|---|---|---|
| wl_compositor | 6 | src/wlroots_bridge.cpp:376 |
| wl_subcompositor, wp_viewporter, wp_single_pixel_buffer_manager_v1, wp_alpha_modifier_v1 | 1 each | src/wlroots_bridge.cpp:377-379 |
| wl_shm | 2 | src/wlroots_bridge.cpp:354 |
| wl_output / wl_seat ("seat0") | 4 / 9 | wlr:types/output/output.c:15; src/tty_input.cpp:1846 |
| wp_presentation | 2 | src/wlroots_bridge.cpp:355 |
| wp_fractional_scale_manager_v1 | 1 | src/wlroots_bridge.cpp:356 |
| zwp_linux_dmabuf_v1 | 5, only with a DRM renderer that has dmabuf formats | src/wlroots_bridge.cpp:360-361 |
| wp_linux_drm_syncobj_manager_v1 | 1, only when renderer and backend support timelines | src/wlroots_bridge.cpp:365-366 |
| xdg_wm_base | 7 | src/scene_bridge.cpp:3251 |
| xdg_activation_v1 | 1 | src/scene_bridge.cpp:3256 |
| zxdg_decoration_manager_v1, xdg_toplevel_icon_manager_v1, wp_tearing_control_manager_v1, wp_content_type_manager_v1 | 1 each | src/scene_bridge.cpp:3258-3262 |
| zwlr_layer_shell_v1 | 5 | src/layer_scene.cpp:492 |
| zxdg_output_manager_v1 | 3 | src/output_capture.cpp:683 |
| ext_output_image_capture_source_manager_v1, ext_image_copy_capture_manager_v1 | 1 each | src/output_capture.cpp:688, 693 |
| ext_foreign_toplevel_list_v1, ext_foreign_toplevel_image_capture_source_manager_v1 | 1 each | src/window_capture.cpp:807-808 |
| zwlr_screencopy_manager_v1 | 3 | src/legacy_capture.cpp:269 |
| zwp_idle_inhibit_manager_v1 | 1 | src/idle_power.cpp:46 |
| zwp_text_input_manager_v3, zwp_input_method_manager_v2, zwp_virtual_keyboard_manager_v1 | 1 each | src/text_input.cpp:523-526 |
| zwp_relative_pointer_manager_v1, zwp_pointer_constraints_v1 | 1 each | src/tty_input.cpp:1856-1857 |
| wp_cursor_shape_manager_v1 | 2 | src/tty_input.cpp:1864 |
| wl_data_device_manager / primary selection | 3 / 1 | src/tty_input.cpp:1869-1870 |
| ext_data_control_manager_v1 / zwlr_data_control_manager_v1 | 1 / 2 | src/tty_input.cpp:1871-1872 |

Where Seaside passes no version, the number is the wlroots default (`*_VERSION` or the
`wl_global_create` call in the matching `wlr:types/` file).

Who can see them: capture, foreign toplevel list, data control, input method and virtual keyboard are
shown only to clients with the same UID (src/output_capture.cpp:634-647). Apps started with
`seasidectl launch --workspace` see a short allowlist with no layer shell (src/output_capture.cpp:592-617),
so Minnow must never be started that way.

### 1.2 Missing, and what that breaks

A search of `src` by protocol name and by create call finds none of these.

| Missing protocol | Quickshell feature that needs it | Effect on Seaside |
|---|---|---|
| ext_session_lock_v1 | WlSessionLock (qs:src/wayland/session_lock/manager.cpp:8) | No lock screen. The docs put locking out of scope (docs/support.md:39-40). |
| zwlr_foreign_toplevel_management_v1 | ToplevelManager, v3 (qs:src/wayland/toplevel/wlr_toplevel.cpp:27) | Empty toplevel list; no activate, close, maximize or fullscreen. |
| ext_workspace_v1 | Generic workspaces (qs:src/wayland/windowmanager/ext_workspace.cpp:19) | No generic workspaces; Seaside IPC only. |
| ext_idle_notifier_v1 | IdleMonitor (qs:src/wayland/idle_notify/monitor.cpp:42) | No idle events, so no auto-lock or dimming. |
| zwp_keyboard_shortcuts_inhibit_manager_v1 | Shortcut inhibitor (qs:src/wayland/shortcuts_inhibit/proto.cpp:18) | A shell cannot receive chords that Seaside binds. |
| ext_background_effect_v1 (and KDE blur) | Background blur (qs:src/wayland/background_effect/manager.cpp:13) | No blur behind panels. |
| hyprland_toplevel_export_v1 | Window thumbnails, the only backend Quickshell has (qs:src/wayland/screencopy/manager.cpp:46-52) | Quickshell cannot show thumbnails here. Minnow can, through ext-image-copy-capture. |
| hyprland focus grab, global shortcuts, surface, toplevel mapping | The Hyprland module (qs:src/wayland/hyprland/) | See 4.2 for substitutes. |
| zwlr_output_management_v1, zwlr_output_power_management_v1, zwlr_gamma_control_v1 | None: a search of the Quickshell source finds no use | External tools such as wlr-randr, wlopm and gammastep do not work (inferred). Seaside has its own monitor config, idle display-off and night light. |

Present and working for a shell: layer shell, idle inhibit, screencopy, image-copy-capture, cursor shape,
fractional scale, alpha modifier, data control and xdg-activation (but see 2.4: activation never gives focus).

The seat offers only pointer and keyboard, never touch (src/tty_input.cpp:852-862), and there is no tablet global.

## 2. The control IPC

### 2.1 Transport and format

- Unix stream socket at `$XDG_RUNTIME_DIR/seaside/$WAYLAND_DISPLAY.sock` (src/ipc_protocol.cpp:424-439).
  Launched programs get the path in `SEASIDE_SOCKET` (src/session_commands.cpp:32). Both sides check the peer UID
  (src/ipc.cpp:210-341, src/seasidectl.cpp:314-319).
- One JSON object per line. A request has exactly four fields:
  `{"v":1,"id":7,"method":"query.windows","params":{}}`. Unknown, missing or duplicate fields are rejected
  (src/ipc_protocol.cpp:264-312).
- Reply: `{"v":1,"id":7,"seq":123,"ok":true,"result":...}` or `"ok":false,"error":{"code","message"}`
  (src/ipc.cpp:87-96). Requests can be pipelined; `id` must be unique while in flight (src/ipc.cpp:518-522).
- Event: `{"v":1,"event":"workspace.changed","seq":124,"data":{...}}` (src/ipc.cpp:713-732).
- Limits: 64 KiB per request, 1 MiB per record (src/ipc_protocol.hpp:14-16), 64 connections, 32 pending requests.
  A client with 256 queued records or 1 MiB queued is **disconnected** (src/ipc.cpp:26-29, 597-604).

### 2.2 Queries, actions, events

The full allowlist is one table at src/ipc_protocol.cpp:81-128.

- Queries: status, bindings, outputs, workspaces, windows, window_icon, window_capture, focus, config,
  diagnostics, night_light, adaptive_sync, tearing, settings.
- Actions: focus (direction only), cycle_focus_mru, workspace_select, window_to_workspace,
  window_move_background, launch_workspace, scratchpad_toggle, window_to_scratchpad, window toggles
  (tiling, pin, always_on_top, maximize, fullscreen), window_close, window_move, window_swap, window_resize,
  night_light_set, settings_update, exit.
- Also `automation.*` (private input to a window), `trace.*` and `events.subscribe`.

`events.subscribe` takes no parameters: every event or nothing, no filter, and no first snapshot
(src/ipc.cpp:529-533). `seq` counts events, and replies carry the current value, so the safe order is:
subscribe, run the queries, then drop any event whose `seq` is not above the query reply's `seq`.

Events: `window.mapped`, `unmapped`, `destroyed`, `changed`, `focused`, `attention`; `output.changed`;
`workspace.changed` (src/session_control.cpp:458-534, src/session_entry.cpp:1086-1091); `settings.changed`,
`settings.effective_changed`, `config.error`, `config.recovered`, `integration.failed`,
`integration.recovered` (src/session_entry.cpp:136-138, 806-809, 1034-1039, 1066-1068, 1259, 1273).

Versioning: only `v: 1`. A wrong version gives `unsupported_version`, an unknown method `unknown_method`
(src/ipc_protocol.cpp:274-282). There is no capability list and no build version in any reply; only
`seasidectl --version` prints one (src/seasidectl.cpp:452). Minnow has to probe by calling a method.

There is no IPC reference. The user guide links to the C++ source instead (docs/user-guide.md:568-569). That is
the largest documentation gap for AI agents that script Minnow on Seaside.

### 2.3 `query.settings` and the Minnow mechanism

docs/user-guide.md:683-697 names Quickshell and Minnow as the intended users. It lets a shell build a
settings panel without editing the config file itself.

1. `query.settings` returns `revision` plus current values: keybinds, night_light, idle, window, clipboard,
   render (src/session_control.cpp:441-454), then power, cursor and applications (src/session_entry.cpp:722-726).
2. `action.settings_update` takes `setting`, `value`, and optionally `revision` and `chord`
   (src/ipc_protocol.cpp:314-340). The 11 settable names (src/config_edit.cpp:16-28):

| Setting | Accepted value |
|---|---|
| `night_light.enabled` | boolean or `"toggle"` |
| `night_light.temperature_kelvin` | 1000..10000 |
| `power.profile` | `"saver"`, `"balanced"`, `"performance"`, or null for system policy |
| `idle.display_off_after_minutes` | 0..1440 |
| `window.allow_edge_drag`, `clipboard.history` | boolean |
| `render.adaptive_sync` | `"off"`, `"fullscreen"`, `"always"`, `"toggle"` |
| `render.tearing` | `"off"`, `"client"`, `"always"`, `"toggle"` |
| `cursor.theme` | theme name or `"auto"` |
| `cursor.size` | 8..128 or `"auto"` |
| `keybinds` | action string with a `chord`; null removes the chord; null without a chord resets all |

3. Seaside rewrites only that value in the user's TOML, keeping comments and layout, checks the result
   (src/config_edit.cpp:420-454), saves it, and lets the normal file watcher apply it
   (src/live_config.cpp:494-502). The reply is `{accepted, changed, revision}` (src/session_entry.cpp:298-308).
4. `settings.changed {revision}` follows every accepted config change, including hand edits, so a panel
   should re-query on it (src/session_entry.cpp:1066-1068). `settings.effective_changed` reports the real power
   profile and default applications, which can differ from what was asked for.

Errors to handle: `settings_conflict` (stale revision, invalid file, or a competing save), `settings_busy`
(more than 8 queued edits), `settings_write_failed`, `config_rejected`, and `settings_apply_timeout` after
4 seconds (src/live_config.cpp:21-22, 161-167, 316-330, 396, 414-436, 450-458).

Not settable this way: gaps, borders, layout, wallpaper, blur, monitors, autostart, audio devices, colour scheme.
Every successful change is a disk write and a config reload, so a slider should send its value on release.

### 2.4 How well it serves each component

**Bar: good.** Workspaces, focus, outputs, night light, power profile and settings are covered.
- Get the active window from `window.focused`, but keep the last value while a shell surface has the
  keyboard: `window_id` becomes null whenever a layer surface holds focus (src/desktop.cpp:537-540).
- Titles need another source: a title change sends no IPC event.
- `output.changed` fires on mode, scale and position changes but does not carry them
  (src/session_control.cpp:488-513), so re-query.

**Workspace switcher: good.** Ten fixed workspaces; one monitor owns 1-10, two monitors split them 1-5 and 6-10, and
a third stays disabled (docs/user-guide.md:485-487). `query.workspaces` gives id, owner, output, visible and
focused (src/session_control.cpp:215-227). `workspace.changed` omits owner and focused, so combine it with
`window.focused`. There is no window count: count `query.windows` rows. The scratchpad appears as
`workspace_id: null` with `workspace_name: "scratchpad"` (src/session_control.cpp:182-188).

**Task list: weak.**
- *No focus-by-ID.* `action.focus` accepts a direction only (src/ipc_protocol.cpp:96). xdg-activation only
  raises `window.attention` (src/scene_bridge.cpp:3197-3211, src/desktop.cpp:823-828).
  Workaround, confirmed by reading but not run: `action.window_to_workspace` with the window's *current*
  `workspace_id` moves nothing, then shows that workspace and focuses the window
  (src/window_manager.cpp:1328-1349, 690-703; src/desktop.cpp:1017-1029). Limits: it fails for dialogs, pulls a scratchpad window
  out of the scratchpad, and for a pinned window switches to its home workspace.
- *No title, app_id or icon events.* The event diff covers only workspace, mapped state and flags
  (src/session_control.hpp:54-61, src/session_control.cpp:472-485). `ext_foreign_toplevel_list_v1` does send live titles and app
  IDs (src/window_capture.cpp:874-891). Join the two through `identifier`, which only `query.window_capture` returns,
  one call per mapped window (src/session_entry.cpp:673-689).
- *Attention has no state*: an event sets it, but nothing reports or clears it. Clear it on focus.
- Rows have no output, geometry, pid or recency order (src/session_control.cpp:246-261). There is no minimize.
- Icons: `icon_name` first, then `query.window_icon` for a PNG (src/session_control.cpp:387-397).

**Launcher: fine.** It needs a layer surface with exclusive keyboard focus and its own process launching.
IPC has no "run a command" action. Shell shortcuts must be Seaside binds such as `"Super+Space" = "exec ..."`,
which start `/bin/sh` and a client for each press (src/session_commands.cpp:57-69); Minnow's own command client
should therefore start very quickly.

## 3. Layer surfaces, blur and staying idle

### 3.1 Arrangement

- Background and bottom sit under windows; top and overlay sit above them (src/layer_scene.cpp:482-491).
- With no output given, a surface goes to the focused output (src/layer_scene.cpp:409-425). When an output goes
  away its surfaces are destroyed (574-590), so Minnow must recreate them.
- Surfaces with an exclusive zone are placed first, overlay down to background, then the others in what is left (291-307).
  A zone of -1 uses the full output (211). A config-error banner can push panels down (241-248).
- Changes are batched into one idle callback, and only the affected outputs are arranged (316-350).
- **Fullscreen hides every layer, overlay included**, except top or overlay surfaces with exclusive keyboard
  focus (91-95, 117-119). Volume popups and notifications do not show over a fullscreen app, and their popups
  are dismissed. Reserved space stays, so tiles do not resize (250-273).
- Exclusive keyboard focus works only on top and overlay (91-95, 800-818). On-demand focus comes from a click
  (src/desktop.cpp:1174-1179) and is dropped when window focus moves (src/desktop.cpp:1086-1088).
- A grabbing popup is destroyed if its layer has keyboard interactivity `none` (src/layer_scene.cpp:654-661). Menus from
  a bar therefore need `on_demand`.
- **Seaside's shortcuts always win over a focused layer.** They run before keys are delivered
  (src/tty_input.cpp:1547-1560, src/session_entry.cpp:583-604). A full-screen overlay is therefore not a lock: any `exec` bind and
  VT switching still work on top of it.

### 3.2 Blur

- Only windows get blur; the code walks the window list alone (src/scene_bridge.cpp:2449-2478). Layer namespaces are
  not read, so there are no layer rules either.
- Blur is off by default (docs/config.example.toml:174-176). When on, any commit from any surface schedules
  a frame on each output that is showing blur (src/scene_bridge.cpp:448-472), and blurred outputs cannot use direct scanout (2862-2868).
- Blur fails for a window if a buffer it samples uses explicit sync (src/scene_blur.cpp:406-415). A GPU-drawn
  Minnow wallpaper using explicit sync would switch off blur for the windows above it.

### 3.3 Rules for a shell client

| Do | Why |
|---|---|
| Commit only on a real change, with exact damage | An undamaged frame is not re-rendered, but still costs a display commit (src/scene_bridge.cpp:2722-2793, 2866) |
| Ask for frame callbacks only while animating | A pending callback alone schedules a frame (wlr:types/scene/surface.c:368-378) |
| Stop animations when callbacks stop | Layers hidden by fullscreen are disabled and get none (src/layer_scene.cpp:117-120) |
| Send `set_keyboard_interactivity` and `set_exclusive_edge` only when they change | Unlike the other setters, wlroots marks them changed even when the value is equal (wlr:types/wlr_layer_shell_v1.c, `set_keyboard_interactivity`, `set_exclusive_edge`), so each commit causes an arrange plus a focus refresh (src/layer_scene.cpp:363-365, 334-343; src/desktop.cpp:299-312) |
| Never animate an exclusive zone, or the margin on that edge | The margin counts towards the reservation (src/layer_scene.cpp:182), so every step lays out all windows again (src/desktop.cpp:285-286). Animate content inside a fixed surface |
| Use single-pixel buffers with a viewport for plain fills | wlroots treats them as solid colours (wlr:types/scene/wlr_scene.c:929-936), with no large buffer in memory |
| Keep top and overlay layers off outputs showing games | A visible one blocks tearing (src/scene_bridge.cpp:2346, src/layer_scene.cpp:873-883) |
| Use one-shot window thumbnails | A live capture makes a hidden app draw at about 60 Hz (src/window_capture.cpp:119-130) |
| Avoid polling screencopy | Capture blocks direct scanout, and screencopy keeps the lock 250 ms longer (src/output_capture.cpp:134-170) |
| Attach idle inhibitors to a visible surface | Hidden ones do not count (src/idle_power.cpp:57-66) |

Seaside itself is never fully idle: a session timer re-arms every 100 ms once ready
(src/session_entry.cpp:1515-1581, line 1577), about ten wakeups a second whatever the shell does. Measure
Minnow's wakeups on its own process, not from the system total.

## 4. What Seaside should add, smallest useful set first

### 4.1 Order

1. **IPC for a real task list.** `action.window_focus {window_id}`; title, app_id and icon in the window events;
   `identifier`, `output_id` and an attention flag in `query.windows`. All of it is Seaside's own code, and it
   removes both task-list workarounds.
2. **`ext_idle_notify_v1` and `ext_session_lock_v1`.** Together they allow auto-lock, dimming and a safe lock
   screen. wlroots ships helpers for both, but lock also needs Seaside to block input, shortcuts and capture while
   locked (inferred), so it is the largest item here.
3. **A way for overlays to show over fullscreen**, for volume popups and notifications. For example a config list
   of allowed layer namespaces. It costs direct scanout while visible (inferred), so keep it opt-in.
4. **`zwlr_foreign_toplevel_management_v1` and `ext_workspace_v1`.** Not needed if Minnow speaks Seaside's IPC, but
   they let Minnow use one code path across compositors and let other shells run on Seaside. wlroots has helpers.
5. **Blur for layer surfaces** through `ext_background_effect_v1`. wlroots 0.20.2 has no helper for it, so Seaside
   would write the protocol side and extend `prepare_blur`.
6. **Quality of life:** `zwp_keyboard_shortcuts_inhibit` (keybind capture in a settings panel), keyboard layout in
   queries and events, output power and management protocols, shell-registered global shortcuts.
7. **IPC polish:** an event filter in `events.subscribe`, a `query.version` with method names, a written or generated IPC
   schema, and replacing the 100 ms timer with events.

### 4.2 Hyprland features that need no Seaside work

- Click outside to close: an xdg popup with a grab on an `on_demand` layer (src/layer_scene.cpp:654-661), instead of Hyprland's
  focus grab.
- Window thumbnails: `ext_foreign_toplevel_image_capture_source_manager_v1`.
- Surface opacity: `wp_alpha_modifier_v1`.
- Global shortcuts: `settings_update` can write a keybind that runs Minnow's command client. Ask the user first, since it edits
  their config.

### 4.3 Notes for Minnow's Lua API

- Put compositor access behind one neutral module, for example `minnow.windows` and `minnow.workspaces`, with
  Seaside IPC as the first backend. Offer Seaside-only settings under a separate name.
- Report missing features clearly, for example `minnow.supports("session_lock")` plus an error that names the
  protocol and compositor. Quickshell mostly logs a warning and stays empty
  (qs:src/wayland/idle_notify/monitor.cpp:42), which is hard for an agent to diagnose.
- Keep one IPC connection per Minnow process, always drain it, and on disconnect reconnect and re-query everything.
- Do not expose `action.exit` and `automation.*` as ordinary helpers.

## 5. Conventions to share

| Area | Seaside | Suggestion for Minnow |
|---|---|---|
| Build | Meson >= 1.3, `cpp_std=c++23`, `warning_level=3`, `werror=true`, `wrap_mode=nodownload` (meson.build:1-10); fails early without `std::expected` and `std::jthread` (249-258) | Same. Make `werror` a developer default so packagers with newer compilers are not blocked. |
| Structure | Small static `*_foundation` libraries linked into thin executables (meson.build:260-283, 453-467, 736-748) | Same; it lets tests link one part. |
| Dependencies | System packages by pkg-config; one vendored tarball with a hash and a patch (subprojects/wlroots.wrap) | Same pattern if a patched Lua or renderer is needed. |
| Formatting | clang-format: LLVM base, 4 spaces, 100 columns (.clang-format) | Copy the file. |
| Linting | clang-tidy with warnings as errors (.clang-tidy), run with the format check as the `code-quality` test (tools/check-code:81-104, meson.build:1302-1307) | Same. |
| Errors | `std::expected` with an enum or a small `{code, message}` struct (src/ipc.hpp:16-21, src/config_edit.hpp:40-43); factories returning `std::expected<std::unique_ptr<T>, ...>` (src/ipc.hpp:46-48) | Same. Give Lua errors stable codes too. |
| Callbacks | C callbacks are `noexcept` and catch everything (src/live_config.cpp:139-152); standard-layout `static_assert` for listener structs (src/popup_grab.cpp:14) | Same, and the same rule at the Lua boundary. |
| Resources | pimpl, small RAII types for fds and event sources (src/live_config.cpp:32, 565-567) | Same. |
| Threads | One event-loop thread; bounded work queues for files and images (src/live_config.cpp:584-591) | Same; it suits low resource use. |
| Unit tests | GoogleTest with sentence-style names (tests/unit/layout_test.cpp:17); link-time `--wrap` to fake system calls (meson.build:558-559) | Same. |
| Integration tests | Real Wayland clients against a headless compositor, including a layer-shell panel (tests/integration/part9_panel.cpp) | Ask Seaside to offer its headless fixture, so Minnow can be tested against it. |
| Benchmarks | JSON-lines benchmarks with noise-aware comparison (docs/CONTRIBUTING.md:111-144) | Adopt from day one: startup time, memory, idle wakeups, commits per update. |
| Tested docs | The example config is loaded by a unit test (tests/unit/config_test.cpp:73) | Extend: run every Lua example in the docs as a test. This matters most for AI agents. |
| Commits | Conventional Commits (docs/CONTRIBUTING.md:409-411) | Same. |
| Packaging | PKGBUILD, Fedora spec and Ubuntu scripts, built from a tag in clean containers (.github/workflows/release.yml:79-135); MIT | Same targets, so the two install together. |
| CI | Release and Pages workflows only; no workflow runs the full tests on a push | Do better: build, test and lint on every push. |
| Agent files | `AGENTS.md` and `CLAUDE.md` are ignored by git (.gitignore) | Ship Minnow's agent-facing docs as ordinary files under `docs/`. |

Reuse the IPC design as well: Minnow's own command socket could use the same path style, JSON Lines, `v`/`id`/`seq` fields and
error shape, so an agent learns one protocol for both programs.

## Not verified

- Nothing was run. The focus workaround, the fullscreen hiding and the cost claims need a live check.
- Not read in full: `src/tty_drm.cpp`, `src/automation.cpp`, `src/output_config.cpp`, `src/media_playback.cpp`, `src/work_queue.cpp`,
  most of `src/session_entry.cpp` and parts of `src/scene_bridge.cpp` and `src/tty_input.cpp`. The protocol list comes from a search
  of all of `src`.
- Quickshell was checked only for which protocols each feature binds; other reports cover the modules.
