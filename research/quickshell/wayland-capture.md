# wayland-capture: buffers, screencopy, toplevels, workspaces

Quickshell commit 9b0f339. Paths are relative to the Quickshell root unless prefixed:
- `wlroots:` = wlroots 0.20 branch, commit 4748d7d, cloned to `scratchpad/wayland-capture-src/wlroots`
- `seaside:` = /home/zelmari/Projects/seaside
- `proto:` = /usr/share/wayland-protocols/staging (wayland-protocols 1.50)

Nothing was built or run. Every behaviour below comes from reading source. "(inferred)" marks conclusions
that follow from the code but were not observed.

Read in full: all files in src/wayland/buffer, src/wayland/screencopy (3 backends), src/wayland/toplevel,
src/wayland/windowmanager, src/windowmanager and its three manual QML tests. There are no automated tests for
any of this. Also read: src/wayland/output_tracking.*, src/core/stacklist.hpp, src/core/model.hpp.

---

## 0. Summary for the design doc

1. A **task list is nearly free**. It is one Wayland global, event driven, no polling. The cost Quickshell adds
   is per-property signals with no batching.
2. A **live window preview is the most expensive thing a shell can offer**. Each one costs full-resolution
   buffers, a full-resolution GPU copy per frame, a repaint of the shell window, and (for hidden windows) it wakes
   the application itself to render. No protocol offers a scaled-down capture.
3. The cheap correct preview is a **still**: capture once, downscale to thumbnail size, then destroy the session
   and the full-size buffers. Quickshell never does the last two steps.
4. Quickshell's window previews work **only through a Hyprland protocol**. The standard replacement
   (ext-image-copy-capture with a foreign-toplevel source) is now in Hyprland, Sway 1.12, labwc, COSMIC, river and
   Seaside. Minnow should build on that one.
5. **No standard protocol says which workspace a window is on.** That needs compositor IPC.
6. **Seaside today exposes neither** `zwlr_foreign_toplevel_manager_v1` **nor** `ext_workspace_manager_v1`, so a
   standard task list or workspace switcher is empty there (section 7).

---

## 1. What it does

### 1.1 Buffer layer (src/wayland/buffer), internal, no script API
| Piece | Role | External interface |
|---|---|---|
| `WlBufferManager` | Singleton; picks dmabuf or shm; reports `ready` | - |
| `WlBufferSwapchain` | Two lazily allocated buffers, front/back flip | - |
| `WlDmaBuffer` | GBM buffer wrapped as `wl_buffer` | `zwp_linux_dmabuf_v1` v5, libgbm, libdrm |
| `WlShmBuffer` | shm fallback | `wl_shm` through private Qt class `QWaylandShmBuffer` |
| `WlBufferQSGDisplayNode` | Scene node: rotation, aspect fit, linear filter | Qt Quick scene graph |

Env switches: `QS_DISABLE_DMABUF` (buffer/manager.cpp:96), `QS_NO_BUFFER_REUSE` (buffer/manager.cpp:44).

### 1.2 ScreencopyView (src/wayland/screencopy/view.hpp:17-102)
- Properties: `captureSource` (ShellScreen, Toplevel or null), `paintCursor`, `live`, `hasContent`, `sourceSize`,
  `constraintSize`.
- Function: `captureFrame()`. Signal: `stopped()`.

Backend selection (screencopy/manager.cpp:26-56):

| Source | First choice | Second choice |
|---|---|---|
| Screen | `ext_image_copy_capture_manager_v1` + output source manager (ICC) | `zwlr_screencopy_manager_v1` v3 |
| Toplevel | `hyprland_toplevel_export_manager_v1` v2 | none |

ICC is never used for toplevels, although the protocol supports it.

### 1.3 Toplevels (src/wayland/toplevel), `zwlr_foreign_toplevel_manager_v1` v3
- `ToplevelManager` singleton: `toplevels` (ObjectModel), `activeToplevel`.
- `Toplevel` properties: `appId`, `title`, `parent`, `activated`, `screens`, and writable `maximized`, `minimized`,
  `fullscreen`.
- `Toplevel` functions: `activate()`, `close()`, `fullscreenOn(screen)`, `setRectangle(window, rect)`,
  `unsetRectangle()`. Signal: `closed()`.

### 1.4 Workspaces (src/windowmanager + src/wayland/windowmanager), `ext_workspace_manager_v1` v1
- `WindowManager` singleton: `windowsets`, `windowsetProjections`, `screenProjection(screen)`.
- `Windowset` (a workspace or tag): `id`, `name`, `coordinates`, `active`, `projection`, `shouldDisplay`, `urgent`,
  `canActivate/canDeactivate/canRemove/canSetProjection`; `activate()`, `deactivate()`, `remove()`,
  `setProjection()`.
- `WindowsetProjection` (a protocol "group", a set of outputs): `screens`, `windowsets`.
- `ScreenProjection`: a synthetic projection that collects every windowset on one screen.
- Only ext-workspace is implemented (windowmanager/module.md:9). Hyprland and i3 have separate modules.

---

## 2. How it works

### 2.1 Start-up and readiness
- The buffer manager is created by the first `ScreencopyView` (view.cpp:133-149). Configs without one pay nothing at
  runtime, but the build always needs libdrm, gbm, egl and Vulkan headers (buffer/CMakeLists.txt:1-4).
- `ready` needs two things (buffer/manager.cpp:63-92):
  1. Default dmabuf feedback: device, format table and tranches (dmabuf.cpp:175-305).
  2. The renderer's importable formats, which requires an initialised scene graph. If no window is up yet, it waits
     on a scenegraph-init callback.

### 2.2 Render format discovery
- **OpenGL** (dmabuf.cpp:328-448): EGL device to DRM node, then `eglQueryDmaBufFormatsEXT` and
  `eglQueryDmaBufModifiersEXT`. *External-only* modifiers are skipped, so some multi-GPU NVIDIA setups fall back to
  shm (426-427). Implicit modifiers are always assumed supported.
- **Vulkan** (450-581): DRM node found by stat-ing /dev/dri entries against `VkPhysicalDeviceDrmPropertiesEXT`.
  11 formats are probed, and each modifier is checked for sampling. Implicit modifiers are disabled as "broken"
  (576).

### 2.3 Buffer allocation (dmabuf.cpp:644-829)
1. Walk the compositor's feedback tranches. If the request names a device, skip other tranches.
2. Intersect requested formats/modifiers with renderer formats. If the request has no modifier list (both
   wlr-screencopy and the Hyprland protocol omit it), intersect with the tranche's modifiers instead.
3. Prefer ARGB8888, then XRGB8888 (148-168). XRGB has undefined alpha, which shows as transparency on Vulkan.
4. Open the tranche device's render node, cached by weak pointer (585-642).
5. `gbm_bo_create_with_modifiers2(..., GBM_BO_USE_RENDERING)`, or plain `gbm_bo_create` when only implicit modifiers
   exist. Implicit is refused across GPUs (751-767).
6. `create_immed` to wrap it as `wl_buffer`.
7. Any failure falls back to shm (buffer/manager.cpp:128-134), first advertised shm format only (shm.cpp:79-80).

### 2.4 From captured buffer to scene
- **dmabuf, GL**: plane fds to `eglCreateImage`, `glEGLImageTargetTexture2DOES`, wrapped as a QSG texture
  (dmabuf.cpp:887-1016).
- **dmabuf, Vulkan**: explicit-modifier `VkImage`, imported fd (dup'd because Vulkan takes ownership), one
  foreign-queue acquire barrier, then Qt's image view is swapped for one with alpha forced to 1 on opaque formats
  (1018-1299). This reaches into private Qt RHI structs.
- **shm**: a new texture is created and uploaded from the QImage on *every frame*. The authors call it "dumb and
  expensive" (shm.cpp:66-70).
- "Zero copy" applies to the client only. The compositor always does one full GPU copy into the client's buffer
  (`wlroots:types/wlr_ext_image_copy_capture_v1.c` `copy_dmabuf`; `wlroots:types/wlr_screencopy_v1.c`
  `frame_dma_copy`).
- Textures are cached per swapchain slot and reused while the slot's buffer pointer is unchanged
  (buffer/manager.cpp:181-199).

### 2.5 Capture pacing
```
captureFrame -> compositor copies -> ready -> swap -> item.update()
   -> shell window repaints -> updatePaintNode consumes the frame
   -> if live: captureFrame again            (view.cpp:156-176)
```
- At most one frame is in flight. Requesting the next one from the paint step ties the rate to the shell window's own
  frame callbacks, so a hidden shell window stops capturing. This is a good design worth keeping.
- The first capture is immediate. Later ones wait for source damage: `copy_with_damage` (wlr_screencopy.cpp:124-128),
  `ignore_damage=0` (Hyprland backend :116), and built into ICC's `capture`. A static source costs no client wakeups.
- There is **no frame-rate cap**. The rate is the lower of source damage and shell refresh.
- ICC sends buffer constraints once per session. The two older protocols re-send them for every frame, so each frame
  needs two round trips instead of one.
- ICC damage tracking (image_copy_capture.cpp:114-179): with two buffers, the back buffer is missing the previous
  frame's changes, so the last damage box is passed to `damage_buffer`. New buffers damage everything.

### 2.6 Rotation
- ICC reports the transform per frame. wlr-screencopy does not, so Quickshell binds its *own* extra `wl_output` per
  capture just to read `geometry.transform`, using a subclass cast to reach a protected Qt field, and holds back the
  first frame until it arrives (wlr_screencopy.cpp:144-200).

### 2.7 Toplevels
- A handle becomes visible to scripts after its first `done` (wlr_toplevel.cpp:165-173). After that, `done` is
  ignored and each event emits its own change signal at once (182-236).
- `activeToplevel` clears on deactivate and sets on activate (toplevel/qml.cpp:154-161).
- `activate()` uses Qt's last input device seat (wlr_toplevel.cpp:85-90).
- `setRectangle` handles windows with no surface yet by waiting for them to become visible (112-161).
- `WlOutputTracker` copes with `wl_output`s that arrive before Qt has made a QScreen (output_tracking.cpp:23-79).

### 2.8 Workspaces
- This is the best-designed part of my area. Raw protocol state is staged in plain structs and published in one batch
  on `done`, inside a Qt property update group, with only changed values notifying (windowset.cpp:74-123).
- Creates are applied before destroys, and projections around windowsets, so scripts never see a dangling null
  (75-76).
- Outgoing requests are coalesced: any number of `activate()`-style calls in one loop turn produce one `commit`
  (57-72).

---

## 3. Cost

### 3.1 Memory per preview (width x height x 4 bytes, before tiling padding; arithmetic, not measured)
| Source | One buffer | Live (2 buffers) | 320x180 thumbnail instead |
|---|---|---|---|
| 1920x1080 | 7.9 MiB | 15.8 MiB | 0.22 MiB |
| 2560x1440 | 14.1 MiB | 28.1 MiB | 0.22 MiB |
| 3840x2160 | 31.6 MiB | 63.3 MiB | 0.22 MiB |

- Ten live 1440p previews are about 281 MiB in the client alone.
- A still view allocates one buffer, because the second is created on demand, but keeps that full-size buffer and the
  capture session until the source changes (view.cpp:120-131, 106-113).
- The compositor adds its own swapchain per captured window: `wlroots:types/ext_image_capture_source_v1/scene.c`,
  `seaside:src/window_capture.cpp:336-360`.

### 3.2 GPU work per live frame
| Step | Who | Size |
|---|---|---|
| Render the window into a private buffer | compositor (window capture only) | full |
| Copy into the client buffer | compositor | full, or damaged region with ICC |
| Repaint the shell window showing it | client (Qt Quick redraws the window) | shell window |
| Recomposite the shell surface | compositor | shell window |

- Copying a 4K source at 60 Hz writes about 2 GB/s and reads the same again (arithmetic).
- On Seaside every window frame reports full damage (`seaside:src/window_capture.cpp:459-468`), so partial copies do
  not help there.
- The shm path is a full `read_pixels` in the compositor ("TODO: only copy damaged region") plus a full upload in the
  client.

### 3.3 Hidden costs
- **Live preview of a hidden window makes that application render.** The compositor sends it frame callbacks so it
  produces new content. Seaside does so explicitly at a 16 ms period (`seaside:src/window_capture.cpp:119-130,
  607-613`). wlroots' scene source also sends frame-done (`scene.c` `source_handle_output_frame`), which should have
  the same effect (inferred). An overview with 20 live previews can wake 20 idle apps.
- **An open ICC output session blocks direct scanout.** wlroots takes `wlr_output_lock_attach_render` when the session
  starts and drops it when the session is destroyed, plus software cursors if `paint_cursors` is set
  (`wlroots:types/ext_image_capture_source_v1/output.c` `output_source_start/stop`). Seaside takes the render lock too
  (`seaside:src/output_capture.cpp:134-187`). Quickshell keeps the session open after a single still, so one forgotten
  monitor thumbnail keeps full-screen games on the slower composited path.
- **Live capture of the output the shell is on never settles.** Drawing the frame damages the output, which triggers
  the next frame (inferred from 2.5). Window sources avoid this.
- **wlr-screencopy forces an output frame per request** through `wlr_output_update_needs_frame`, even with no damage
  (`wlroots:types/wlr_screencopy_v1.c` `frame_handle_copy`). ICC only does so if damage is pending.

### 3.4 Toplevels and workspaces
- Three QObjects per window (`ToplevelHandle`, its `WlOutputTracker`, `Toplevel`) with about ten forwarded signals
  (toplevel/qml.cpp:17-30). Small in absolute terms.
- No polling or timers. Wakeups equal compositor events. Titles are the chatty one (terminals, browsers, spinners),
  and `titleChanged` fires without comparing old and new (wlr_toplevel.cpp:188-192).
- Once bound, the manager is never released, so title wakeups continue after the config stops using the list.
- Workspaces: a full pass over all workspaces per `done`. Counts are small. Fine.

### 3.5 Dependencies
libgbm, libdrm, EGL, Vulkan headers and several private Qt headers, all for one widget.

---

## 4. Verdicts

| Component | Verdict | Reason |
|---|---|---|
| Window list and control (wlr-foreign-toplevel v3) | **KEEP** | Core feature, near-zero cost, widest support |
| ...its update model | **CHANGE** | Stage per window, apply on `done`, publish once per event batch |
| ext-foreign-toplevel-list | **CHANGE (add)** | Gives a stable string id, and is the handle standard capture requires |
| ext-workspace backend | **KEEP** | Right protocol; staged batching is worth copying as a design |
| Windowset/Projection naming | **CHANGE** | Call them workspace and output set; three "projection" concepts is too many |
| `ScreenProjection` type | **STRIP** | A filter function: workspaces for output X |
| Window-to-workspace link | **CHANGE (add)** | Missing from standards; fill from compositor IPC behind a capability flag |
| Still window preview | **CHANGE** | Capture, downscale, free everything. The default mode |
| Live window preview | **LATER** | Real cost. When added: capped rate, visible only, one or few at a time |
| ICC backend | **KEEP**, extend to windows | One protocol for outputs and windows, one round trip per frame |
| Hyprland toplevel-export backend | **STRIP** | Hyprland 0.57.2 already advertises the standard one |
| wlr-screencopy backend | **LATER** | Only needed for output capture on niri, Wayfire and older compositors |
| Output (monitor) preview | **LATER** | Niche in a shell; blocks scanout; loops on its own output |
| Cursor painting | **STRIP** for previews | Forces software cursors on wlroots outputs |
| shm buffer path | **KEEP** for stills | Needs no GPU stack at all; fine for one-shot thumbnails |
| dmabuf path | **CHANGE** | Only load it if the renderer uses the GPU; negotiate against one renderer, not two |
| Vulkan import path | **STRIP** unless Minnow's renderer is Vulkan | ~290 lines, private Qt structs, missing sync |

---

## 5. The cheapest correct way

### 5.1 Task list
1. Bind `zwlr_foreign_toplevel_manager_v1` (up to v3) only when a script first asks for windows. Release it (`stop`,
   destroy handles) when the last user goes away.
2. One plain struct per window: id, title, app_id, flags, output bitmask, parent. Events write to a *pending* copy.
3. On `done`, move pending to current and record which fields really changed.
4. Publish **once, after the whole Wayland event batch is dispatched**, not on each `done`. A focus change is two
   windows with two separate `done`s (`wlroots:types/wlr_foreign_toplevel_management_v1.c:177-195` schedules one idle
   per window), so per-`done` publishing still shows a moment with no active window.
5. Tell the renderer which fields changed. An icon-only task bar must not repaint on title changes.
6. Send `set_rectangle` only when a button's geometry changes.

Idle cost: zero wakeups. Per window: well under 1 KiB plus strings (estimate).

### 5.2 Window preview, still (default)
1. Bind `ext_foreign_toplevel_list_v1`, `ext_foreign_toplevel_image_capture_source_manager_v1` and
   `ext_image_copy_capture_manager_v1` on first use.
2. Create source, create session, destroy the source object, wait for constraints `done`.
3. Allocate one buffer. shm if Minnow renders on the CPU, dmabuf if on the GPU.
4. Create frame, attach, damage all, capture, wait for `ready`.
5. Downscale to the displayed size. Use an area filter or repeated halving: a single bilinear pass aliases badly
   below half size, and Quickshell only does the single pass.
6. **Destroy the frame, session and full-size buffer.** Keep only the thumbnail.
7. Refresh on demand (hover, window focus lost), not on a timer.

Steady cost for ten 320x180 thumbnails: about 2.2 MiB and zero wakeups. The peak is one full-size buffer if captures
are queued one at a time.

### 5.3 Window preview, live (later)
- Same session, kept open. **Pace by delaying the next `capture` request**: the compositor accumulates damage while no
  request is pending, so skipped frames cost the client nothing.
- Default cap of 10 to 15 fps, only while the widget is visible, only for the hovered window. Make the cap a required,
  documented parameter.
- One buffer is enough if each frame is downscaled (and the GPU has finished) before the next request. That halves the memory in 3.1.
- Option to prototype: attach the captured `wl_buffer` straight to a **subsurface** with `wp_viewport` scaling. The
  client then does no GPU work and needs no GL context. Limits: two buffers and release tracking, no rounded corners
  or blending with widgets, compositor-quality scaling (inferred, untested).

### 5.4 Workspace switcher
- Bind `ext_workspace_manager_v1` lazily; stage and publish on `done`; coalesce requests into one `commit` per loop
  turn. Sort by `coordinates`, then arrival order: the protocol gives no list order and Quickshell does not document
  that its list is creation-ordered.

---

## 6. What each protocol exposes and what is missing

| Need | wlr-foreign-toplevel v3 | ext-foreign-toplevel-list v1 | ext-workspace v1 |
|---|---|---|---|
| title, app_id | yes | yes | - |
| stable id | **no** | yes (`identifier`, unique, never reused) | optional `id` |
| active/max/min/fullscreen | yes | no | - |
| activate, close, minimise... | yes | no | activate, deactivate, remove, assign |
| outputs | yes | no | per group |
| parent (dialogs) | yes | no | - |
| usable as capture source | no | yes | - |
| icon | no | no | - |
| urgent | **no** | no | per workspace |
| pid, geometry, stacking order | no | no | - |
| **window to workspace** | **no** | **no** | **no** |

- **The two window lists cannot be joined by any standard.** Showing a preview (ext handle) for a task button (wlr
  handle) needs a match. Options:
  - Hyprland: `hyprland_toplevel_mapping_manager_v1` maps handles to window addresses.
  - Sway: IPC `get_tree` includes `foreign_toplevel_identifier` (sway 1.12 sway/ipc-json.c:589).
  - Seaside: `query.window_capture` returns the ext `identifier` for a `window_id`.
  - Otherwise: match (app_id, title) and creation order. Ambiguous for identical windows; say so in the docs.
- **Window to workspace** sources: Hyprland IPC, Sway `get_tree`, niri IPC (`Window.workspace_id`), Seaside
  `query.windows`, COSMIC `zcosmic_toplevel_info_v1` (`ext_workspace_enter`), KDE `org_kde_plasma_window_management`.

### Compositor support
From wayland.app's probe data (github.com/vially/wayland-explorer, commit 7dee5a7, generated with `wlprobe`), except
where noted. Probes run as an ordinary client, so privileged globals can be missing.

| Compositor | wlr toplevel | ext list | ICC output | ICC window | wlr-screencopy | ext-workspace |
|---|---|---|---|---|---|---|
| Hyprland 0.57.2 | v3 | yes | yes | yes | v3 | yes |
| Sway 1.12 (release notes and source) | v3 | yes | yes | yes | v3 | yes |
| labwc 0.20.2 | v3 | yes | yes | yes | v3 | yes |
| river 0.5.0 | v3 | yes | yes | yes | v3 | no |
| COSMIC 1.11.0 | no | yes | yes | yes | no | yes |
| niri 26.04 | v3 | yes | **no** | **no** | v3 | yes |
| Wayfire 0.9.0 | v3 | no | no | no | v3 | no |
| KWin 6.7, Mutter 51 | no | no | no | no | no | no |
| **Seaside (source)** | **no** | yes | yes | yes | v3 | **no** |

- wayland.app's Sway row is still 1.11 (June 2025). Window capture and ext-workspace arrived in 1.12:
  https://github.com/swaywm/sway/releases/tag/1.12
- niri has no window capture route in this data, so previews need a graceful "unsupported" there.

---

## 7. Seaside

- It exposes ext-foreign-toplevel-list, ICC for outputs and windows, and wlr-screencopy v3 to clients of the same user
  (`seaside:src/output_capture.cpp:623-648`, `src/window_capture.cpp:807-808`). Previews can use the standard path.
- No code for wlr-foreign-toplevel-management or ext-workspace exists in `seaside:src`. Quickshell's `ToplevelManager`
  and `WindowManager` are therefore empty on Seaside.
- Its IPC covers most of the gap: `query.windows`, `query.workspaces`, `action.*`, `events.subscribe`, including the
  window-to-workspace link (`src/ipc_protocol.cpp` method table; `src/session_control.cpp:215-260`).
- Gap found: **no IPC event carries title changes.** `window.changed` compares only workspace, flags and mapped state
  (`src/session_control.hpp:54-61`, `src/session_control.cpp:458-485`). Titles must come from the ext list, joined by `identifier`, which
  takes one `query.window_capture` call per window.
- Two ways forward, since the user owns both projects:
  1. Add the two standard protocols to Seaside. wlroots 0.20 ships helpers for both, and Minnow then needs no
     Seaside-specific code for a basic task bar.
  2. Write a Seaside IPC backend for Minnow, and add `identifier` plus a title event to the IPC.
  Option 1 serves every shell; option 2 is still useful for window-to-workspace.

---

## 8. Traps

### Bugs in Quickshell that Minnow must not repeat
1. **Mode change during live ICC capture aborts the shell.** `buffer_constraints` failure hits `qFatal`
   (image_copy_capture.cpp:181-186). The protocol calls it a normal race: "re-allocate its buffers and retry"
   (`proto:ext-image-copy-capture`). wlroots updates constraints and then copies the new-size frame into the old-size
   buffer in the same commit (`output.c` `source_handle_output_commit`), so a pending capture should hit it every time
   (inferred).
2. **ICC stalls for good after one failed allocation.** It logs "waiting for updated buffer creation parameters", but
   `capturePending` is already cleared, so the next `done` does nothing (image_copy_capture.cpp:94-100, 114-124).
3. **No dmabuf global means no capture at all, not shm.** `ready` depends on dmabuf feedback (buffer/manager.cpp:90-92,
   dmabuf.cpp:313-316), so on a software-rendered compositor the view stays blank with no warning.
4. **Busy loop on allocation failure** in the wlr and Hyprland backends: destroy and re-request immediately
   (wlr_screencopy.cpp:115-122). The comment admits it is "spammy".
5. **Switching source leaves the old source connected.** `setCaptureSource` never disconnects (view.cpp:33-53), so
   when the *previous* window closes, the current preview is cleared.
6. **`constraintSize` with one dimension is wrong.** It computes `height / constraintWidth` instead of scaling
   (view.cpp:23-27). 1920x1080 constrained to width 300 gives height 3.6.
7. **Null crash if Vulkan import fails**: `createQsgTexture` may return null and is dereferenced (buffer/manager.cpp:195-198).
8. **`remove()` on a workspace can never work.** `bCanRemove` is never assigned (windowset.cpp:156-169), so the guard
   always rejects it.
9. **Removed workspaces are leaked, with a dangling pointer.** `WlWindowset` objects are dropped from the lists but
   never deleted (windowset.cpp:96-104), while their `impl` is freed. A script holding one and calling `activate()`
   is a use after free.
10. **`fullscreenOn(null)` dereferences null** (toplevel/qml.cpp:68-71, wlr_toplevel.cpp:107-110).
11. **Capture source objects leak**: `create_source` results are never destroyed (image_copy_capture.cpp:222-232).
    The dmabuf format table fd is not closed either (dmabuf.cpp:175-186).
12. **Only the source manager is checked, not the copy manager** (screencopy/manager.cpp:30-37). Louvre 2.14.1
    advertises the first without the second in the wayland.app data, which would call a null proxy (inferred).
13. `setProjection` to a screen picks from `QHash::values()`, so "oldest projection" is really arbitrary order
    (windowset.cpp:219-227).

### Protocol and compositor quirks
- **Never compare `dev_t` values.** The ICC spec says so outright (primary and render nodes differ). Quickshell does
  (dmabuf.cpp:646). Use `drmDevicesEqual`.
- **GPU sync.** `ready` is sent once the copy is *submitted*, not finished. GL drivers with implicit sync cope. A
  Vulkan client must export the dmabuf's fence itself, as wlroots does (`render/vulkan/renderer.c`
  `buffer_export_sync_file`). Quickshell has no such code and only issues its acquire barrier when the texture is
  first created, so tearing or stale frames are possible on Vulkan (inferred).
- **Negative `set_rectangle` sizes are a fatal protocol error** and disconnect the whole shell
  (`wlroots:types/wlr_foreign_toplevel_management_v1.c:141`). Quickshell passes script values through. Clamp them.
- **`activate` needs a seat.** With no input yet, Quickshell silently does nothing. Fall back to the first seat.
- **Capabilities are requests, not promises.** Minimise, maximise and workspace actions may be ignored. State changes
  only when the compositor says so.
- **Workspace `id` is optional.** Without it the workspace is temporary, and nothing should be persisted against it.
  Quickshell documents it as always persistent.
- **Monitor hotplug**: `wl_output`s can be referenced before they are fully described. Quickshell may leave a
  workspace group without screens until the next `done` (TODO at windowset.cpp:248). Minnow owns its own output
  objects, so it can key on `wl_output` and avoid the problem.
- **Capture can end at any time** (window closed, display sleep, user revoked). Quickshell's `live` stays true while
  the view is dead. The state must be visible to scripts.
- **External-only modifiers** (NVIDIA multi-GPU) need `GL_TEXTURE_EXTERNAL_OES` or a fallback.
- **Privileged globals**: Sway hides these protocols from sandboxed clients, and Seaside from other users and its
  isolated workspace clients. "Global missing" is a normal runtime state.

---

## 9. Lua API notes

What is confusing today:
- `captureSource` is typed as a bare object. Which types work depends on the compositor and is only in prose.
- `live = true` looks harmless and has the highest cost in the toolkit.
- `maximized = true` is an assignment that may be ignored and reads back `false`. Requests should be functions.
- "Windowset", "projection" and "ScreenProjection" need the source to understand.
- `model[3]` does not update but `model.values[3]` does (core/model.hpp).
- A closed window's object simply dies.
- Missing support shows up as an empty list, the same as "no windows".

Suggested shape:
```lua
-- Capabilities are explicit, so an agent can branch instead of guessing.
minnow.supports("windows")            -- true/false
minnow.supports("window_workspace")   -- needs compositor IPC
minnow.supports("window_preview")

-- Plain data plus request functions. One callback per batch.
minnow.windows.on_change(function(ev)
  -- ev.added, ev.removed: lists of windows; ev.changed[id] = { title = true, active = true }
end)
for _, w in ipairs(minnow.windows.list()) do
  -- w.id, w.title, w.app_id, w.active, w.minimized, w.outputs, w.parent_id
  -- w.workspace_id is nil unless supports("window_workspace")
end
w:request_activate()   -- "request_" says the compositor may refuse
w:request_close()

minnow.workspaces.list{ output = "DP-1" }   -- replaces projections; sorted
ws:request_activate()

-- Still by default. Live needs an explicit rate.
ui.window_preview{ window = w.id, width = 320 }
ui.window_preview{ window = w.id, width = 320, live = { max_fps = 10 } }
-- widget state: "loading" | "ready" | "ended" | "unsupported"
```
Rules worth stating in the docs:
- Pass window ids, not objects. A stale id makes requests return `false, "closed"` instead of crashing.
- Values change only inside the event callback, never mid-function.
- Every preview doc entry should state its memory and GPU cost.

---

## 10. Not verified
- No runtime measurement of any kind. GPU cost, wakeup counts and memory are from code and arithmetic.
- The subsurface preview idea, the Vulkan sync concern, the output self-capture loop and the ICC abort were reasoned
  from source, not reproduced.
- Hyprland, niri, KWin and COSMIC capture code was not read, only their advertised globals.
- Whether KWin or COSMIC grant these protocols to an ordinary unprivileged shell.
- Quickshell's Hyprland IPC module was only skimmed for the window mapping (another agent's area).
