# windows-widgets

Scope: all of `src/window`, all of `src/widgets` (QML, C++, shaders), their tests, plus `src/core/region.*` and `src/core/popupanchor.*`. To follow the connections I also read `src/wayland/popupanchor.cpp`, `src/wayland/wlr_layershell/*`, `src/x11/panel_window.cpp` (part), and the mask/region users in `src/wayland/hyprland/surface/qml.cpp` and `src/wayland/background_effect/qml.cpp`.

Source references:
- `path:line` = Quickshell at commit 9b0f339.
- `Qt:file:line` = Qt 6.12.1 source, from github.com/qt/qtbase and github.com/qt/qtdeclarative at tag v6.12.1. Qt 6.12.1 is the version installed on this machine.
- `Mesa:file:line` = Mesa 26.3.2.
- `#N` = https://github.com/quickshell-mirror/quickshell/issues/N
- "(inferred)" = my reading of the code, not observed running. "(computed)" = arithmetic from sizes in the source, not a measurement.

Nothing was built or run. There are no measured memory numbers in this report, and I found no published per-window figures for Quickshell.

---

## 1. What it does

### 1.1 Window types

| Type | User sees | External interface |
|---|---|---|
| `QsWindow` | Uncreatable base with the shared properties (`src/window/windowinterface.hpp:48-277`) | none |
| `PanelWindow` | Bar, dock, overlay or wallpaper attached to screen edges (`src/window/panelinterface.hpp:76-158`) | `zwlr_layer_shell_v1` on Wayland; dock window and struts on X11 |
| `FloatingWindow` | Normal application window (`src/window/floatingwindow.hpp`) | `xdg_toplevel` |
| `PopupWindow` | Menu or tooltip placed relative to another window (`src/window/popupwindow.hpp`) | `xdg_popup` + `xdg_positioner` |

### 1.2 Shared window properties
- `visible`, and `backingWindowVisible` (really mapped).
- `implicitWidth` / `implicitHeight` = requested size. `width` / `height` = actual size. Writing `width`/`height` still works but logs a deprecation warning (`src/window/proxywindow.cpp:384-397`).
- `devicePixelRatio`, `screen` (writable), `color` (default **white**), `mask`, `surfaceFormat.opaque`, `updatesEnabled`, `windowTransform`.
- Functions: `itemPosition`, `itemRect`, and four `mapFromItem` overloads. None is reactive (`src/window/windowinterface.hpp:165-205`).
- Signals: `closed` (closed by user, compositor or error; not emitted for `visible = false`), `resourcesLost` (usually out of VRAM), `windowConnected`.
- Attached object `QsWindow` on any item: `window`, `contentItem`, size, and the mapping functions (`src/window/windowinterface.hpp:279-307`).

### 1.3 PanelWindow
`anchors`, `margins` (only on anchored edges), `exclusiveZone`, `exclusionMode` (`Normal`, `Ignore`, `Auto`; default `Auto`), `aboveWindows` (default true), `focusable` (default false). Layer and full keyboard mode are only reachable through the Wayland-specific `WlrLayershell` type.

### 1.4 FloatingWindow
`title`, `minimumSize`, `maximumSize`, `minimized`, `maximized`, `fullscreen`, `parentWindow`, `startSystemMove()`, `startSystemResize(edges)`.

### 1.5 PopupWindow and PopupAnchor
- `visible` (default **false**, the opposite of other windows), `grabFocus`, `anchor`. Deprecated: `parentWindow`, `relativeX`, `relativeY`.
- `anchor`: `window` **or** `item`, `rect`, `margins`, `edges` (default top-left), `gravity` (default bottom-right), `adjustment` (default slide), signal `anchoring`, function `updateAnchor()` (`src/core/popupanchor.hpp:76-189`).
- The anchor object is also used by `QsMenuAnchor` for native menus.

### 1.6 Region
`Region`: `shape` (Rect/Ellipse), `item` or `x,y,width,height`, overall and per-corner `radius`, nested `regions`, `intersection` (Combine/Subtract/Intersect/Xor). Used for the input mask, Hyprland's visible region (`src/wayland/hyprland/surface/qml.cpp:118-136`) and the blur region (`src/wayland/background_effect/qml.cpp:96-119`).

### 1.7 Widgets
| Widget | Purpose |
|---|---|
| `WrapperManager` | Picks the one visual child of a container |
| `MarginWrapperManager` | Same, plus margins and sizing the container from the child |
| `WrapperItem`, `WrapperMouseArea`, `WrapperRectangle` | `Item` / `MouseArea` / `Rectangle` with a `MarginWrapperManager` inside |
| `ClippingRectangle` | Rectangle that clips its content to rounded corners |
| `ClippingWrapperRectangle` | Both of the above |
| `IconImage` | Square image configured for icons |

---

## 2. How it works

### 2.1 Why there is a proxy window
Two objects exist per window. The QML-facing `WindowInterface` forwards every property and signal to a `ProxyWindowBase`, which owns the real `QQuickWindow`. The proxy exists for three reasons:

1. **Hot reload without flicker.** The content item and the native window are separate objects. On reload, the new proxy takes the native window from the old proxy with the same reload id, and puts its own items in it (`src/window/proxywindow.cpp:67-104`, `181-198`). The surface stays mapped.
2. **Destroy on hide.** The native window can be deleted while the user's object, its properties and its items survive (`src/window/proxywindow.cpp:296-320`).
3. **Backend choice.** `PanelWindow` is one type to the user but has different Wayland and X11 implementations.

Details that matter for a hot reload design:
- The old window is reused only if the requested surface format is identical (`:145-153`), and for layer surfaces only if the state is compatible (`src/wayland/wlr_layershell/surface.cpp:93-101`).
- Nothing is shown until the reload finishes; `visible = true` is only stored before then (`:291-294`).
- If the reused window was already visible, no expose event will come, so the expose handler is called by hand (`:99-102`).
- Children of the interface object need a manual reload pass, because the QML engine makes the interface the owner of nested objects (`:73-84`).

### 2.2 Create and show
1. Build the surface format: 24-bit depth, 8-bit stencil, RGB8, and alpha 8 or 0 (`:110-141`).
2. Create the window, and add three Vulkan extensions for dmabuf import to every window, needed or not (`:156-166`).
3. Connect signals, set screen, size, colour, mask, and attach the content item (`:200-248`).
4. **Run layout by hand before showing** (`:328-336`), because Qt layouts do not update in invisible windows. Without it, a window sized from its content opens at the wrong size. Qt closed that report as Invalid (https://qt-project.atlassian.net/browse/QTBUG-126704), so toolkits must handle it themselves.
5. On first expose, a lint pass warns about zero-size items (`:338-345`).

### 2.3 Hide and destroy
| Window | On hide |
|---|---|
| Panel (layer shell) | Native window **deleted** (`src/wayland/wlr_layershell/wlr_layershell.cpp:108-115`) |
| Popup | Native window **deleted** (`src/window/popupwindow.cpp:147`) |
| Floating, X11 panel | Native window **kept** |

Panels are deleted because Qt attaches a buffer before the layer surface has received its configure event when geometry changes and hide happen in the same frame. That is a protocol error that kills the client. This is a Qt problem, not a protocol requirement.

### 2.4 Closed by the compositor
- `zwlr_layer_surface_v1.closed` → `QWindow::close()` → `visible` becomes false, window deleted, `closed()` emitted (`src/wayland/wlr_layershell/surface.cpp:209`, `src/window/proxywindow.cpp:266-274`).
- There is no automatic recovery. After suspend or monitor unplug, panels stay gone until the config sets `visible = true` again (#1214).

### 2.5 Moving between screens
`setScreen` on a visible window is hide → set screen → show (`:413-418`), which for a panel means full destroy and re-create. #1291 (open) shows this path is broken: the hide is mistaken for an external close, so `closed()` fires wrongly and the visible state desynchronises. A later real close then goes unnoticed, and the next show creates a normal app window instead of a panel.

The popup re-anchor path has the same shape (`src/window/popupwindow.cpp:75-83`): it calls `setVisibleDirect(false)` while the window still counts as visible. That would clear the user's "wants visible" flag, so a later `visible = false` does nothing (inferred; the `reparentLate` test only checks the popup is visible right after).

### 2.6 Resizing
- Panels: implicit size is sent to the compositor on the next polish. On an axis anchored to both sides, 0 is sent ("compositor decides"); otherwise at least 1 (`src/wayland/wlr_layershell/surface.cpp:70-75`).
- Floating: implicit size is ignored once the window is visible (`src/window/floatingwindow.cpp:62-72`).
- Every size change recalculates the mask (`src/window/proxywindow.cpp:48-49`).

### 2.7 Exclusive zone
- Auto mode reserves the implicit size plus the margin on the **far** side, because the protocol already counts the anchored edge's margin (`src/wayland/wlr_layershell/wlr_layershell.cpp:22-31`).
- It only applies with exactly 1 or 3 anchors (`src/window/panelinterface.hpp:25-38`).
- "Ignore other zones" is the magic value -1 on the wire. Quickshell passes it through a scaling function, so at some scale factors it becomes another number and the mode stops working (`src/wayland/wlr_layershell/surface.cpp:176`, `245`; #1346).

### 2.8 Input mask
- No mask = whole window takes input. With mode Combine, the region is used as is; other modes are applied to the window rectangle (`src/core/region.cpp:244-252`).
- An **empty** region needs a special case: Qt treats "empty" as "no mask", so Quickshell also sets a "transparent for input" flag (`src/window/proxywindow.cpp:666`, `Qt:qwaylandwindow.cpp:541-565`).
- Rounded corners are rasterised into pixel rows (`src/core/region.cpp:172-223`), and Qt sends one `wl_region.add` request per rectangle (`Qt:qwaylanddisplay.cpp:285-293`). Rounded masks therefore cost many small requests.

### 2.9 Everything goes through a full frame
Mask, margins, layer, exclusive zone, blur region, Hyprland opacity and popup position are all applied in the window's polish step (`src/window/proxywindow.cpp:322-326`, `659-673`; `src/wayland/wlr_layershell/wlr_layershell.cpp:117-124`; `src/window/popupwindow.cpp:128-145`). In Qt 6, a scheduled polish always ends in a rendered and presented frame, even if nothing visual changed (`Qt:qsgthreadedrenderloop.cpp:736-744`).

So changing only a mask redraws the entire window. The protocol needs only a `wl_surface.commit` without a buffer.

### 2.10 Colour and opacity
- The colour is premultiplied by hand before being given to Qt, and the surface format is then set again because Qt's setter changes the alpha size as a side effect (`src/window/proxywindow.cpp:446-455`).
- Opaque or not is decided **once**, from the colour's alpha at creation or `surfaceFormat.opaque` (`:126-132`). It cannot change later (`:479-484`).
- Windows with alpha never get an opaque region, so the compositor blends the whole surface even where it is solid (`Qt:qwaylandwindow.cpp:693-698`, `1862-1865`).

### 2.11 Pixel ratio
- Quickshell only forwards Qt's change event (`src/window/proxywindow.cpp:644-650`).
- Qt uses `wp_fractional_scale_v1` with a viewport when available, otherwise integer buffer scale (`Qt:qwaylandwindow.cpp:242-249`, `1524-1572`). Buffer size = logical size × scale.
- Scale changes are a crash cluster: #1552, #1446, #1474, #1589, #1609, and #1630, where a 4 → 1.33 change combined the new logical size with the old scale and requested an 18432 px buffer.

### 2.12 Popups
- A popup shows only when three things are true: the user wants it, the anchor window exists, and that window is really mapped (`src/window/popupwindow.cpp:25-37`). This allows any creation order.
- `edges` = which point of the anchor rectangle; `gravity` = which way the popup grows from it. These map one to one onto `xdg_positioner`.
- Before mapping, position is passed to Qt through `_q_waylandPopup*` window properties. After mapping, `xdg_popup.reposition` is used, or hide/show on older compositors (`src/wayland/popupanchor.cpp:31-95`, `102-116`).
- With `item`, the position is read when the popup is shown and does **not** follow the item (`src/core/popupanchor.hpp:81-91`).
- The compositor's final position is never exposed to the user (#729).
- A comment says no compositor supports reactive positioners, so Quickshell repositions whenever the parent moves or resizes (`src/wayland/popupanchor.cpp:86-100`).
- `xdg_positioner` requires the anchor rectangle to stay inside the parent's window geometry (xdg-shell.xml, `set_anchor_rect`). Quickshell does not clamp it (inferred).

**In Seaside** (`/home/zelmari/Projects/seaside/src/layer_scene.cpp`):
- It creates layer shell version 5 (`:492`).
- It keeps popups inside the full output, not the area left by bars (`popup_unconstrain`, `:646`).
- It destroys a popup that takes a grab if its panel has keyboard interactivity "none" (`:657-660`). A menu with a grab on a non-focusable bar closes at once.
- It destroys popups opened on a hidden panel (`:702-706`) and dismisses open ones when the panel is hidden, for example by fullscreen.
- I saw no handling of reactive positioners in that file.

### 2.13 Widgets
- **Child selection**: with more than one child it logs a warning and unparents the others (`src/widgets/wrapper.cpp:31-46`). `undefined` means "back to the default child"; `null` means "no child".
- **Margins**: 10 internal bindings compute the child's x, y, width, height and the container's implicit size (`src/widgets/marginwrapper.cpp:12-86`). The child must set only its implicit size, because its geometry is overwritten.
- With `resizeChild: false`, margins stop being distances and become an alignment **ratio** (`:37-53`).
- `WrapperRectangle` forces `border.width: 0`, because merely reading `border` in Qt sets it to 1 (`src/widgets/WrapperRectangle.qml:61-65`).
- **ClippingRectangle**: a hidden rectangle is drawn to one offscreen texture (red = fill, green = border), the content to a second, and a shader combines them (`src/widgets/ClippingRectangle.qml:55-91`, `src/widgets/shaders/cliprect.frag`).
- **IconImage**: requests the image at the displayed size (`src/widgets/IconImage.qml:59-66`), so animating the size reloads the image at each step (inferred). Its own docs say not to use it for images that change size often.

### 2.14 Tests
- Automated: 8 popup tests and 5 attached-object tests. The popup tests assert that a reload emits no `visibleChanged`.
- Manual only: panel, parent window, margin wrapper.
- No automated tests for regions, masks, layer surfaces, scale changes or clipping.

---

## 3. Cost

### 3.1 What one visible window costs

| Resource | Per window? | Source |
|---|---|---|
| Render thread | **Yes**, one each | `Qt:qsgthreadedrenderloop.cpp:68` |
| QRhi with its own GL context (or Vulkan device) | **Yes**, one each | same; `Qt:qrhigles2.cpp:801-817`; `Qt:qsgrhisupport.cpp:1120-1210` |
| Colour buffers | Yes. GL: normally 2, up to 4. Vulkan: asks for 3 | `Mesa:egl_dri2.h:355`; `Qt:qrhivulkan.cpp:2380-2385` |
| Depth + stencil buffer | Yes, window-sized | `src/window/proxywindow.cpp:120-124` |
| Image atlas texture | Yes, created on first small image | `Qt:qsgrhiatlastexture.cpp:39-54`, `201` |
| Glyph textures, image textures, shader pipelines | Yes, not shared between windows | `Qt:qsgdefaultrendercontext.cpp` (`m_glyphCaches`), `Qt:qsgcontext.cpp:548-567` |
| Vertex/index buffer pools | Yes, up to 2 MB each | `Qt:qsgbatchrenderer.cpp:89` |
| QML items, proxy, interface, 16 forwarded signals | Yes | `src/window/windowinterface.cpp:136-156` |
| Two Wayland event threads | Once per process | `Qt:qwaylanddisplay.cpp:567-581` |

Quickshell sets no render loop, graphics API or persistence option and never calls `releaseResources` (checked with grep), so Qt's defaults apply. The threaded loop is the default where the platform supports threaded OpenGL (https://doc.qt.io/qt-6/qtquick-visualcanvas-scenegraph.html). The basic loop also uses one QRhi per window.

**The same icon in bars on three monitors is uploaded three times**, once per context. Qt also keeps the CPU copy of each image after upload unless `QSG_TRANSIENT_IMAGES` is set (`Qt:qquickpixmapcache.cpp:138-145`).

### 3.2 Sizes (computed, 4 bytes per pixel, scale 1)

| Window | One colour buffer | Atlas, once an image is used |
|---|---|---|
| 2560×40 bar | 400 KiB | 4096×512 = **8 MiB** |
| 3840×2160 overlay | 31.6 MiB | 4096×4096 = **64 MiB** |

For a bar, the atlas is 20 times larger than the visible buffer. The atlas is at least 512 px per side and otherwise the next power of two above the window size.

### 3.3 What stays allocated while hidden
- **Floating window: everything on the GPU side.** Hiding removes the surface role and attaches a null buffer (`Qt:qwaylandwindow.cpp:657-666`). Because the scene graph is persistent by default (`Qt:qquickwindow.cpp:723-724`), cleanup returns early (`Qt:qsgthreadedrenderloop.cpp`, `invalidateGraphics`). Thread, context, atlas and glyphs all remain. Colour buffers probably remain too, since Mesa trims only during swaps (inferred).
- **Panel or popup: GPU side is freed**, but all QML items, bindings and JS objects stay. Unused decoded images stay in a 2 MB cache for about 30 s (`Qt:qquickpixmapcache.cpp:47`, `108`).
- The price is paid on show: every tooltip or menu open creates a thread, a context, pipelines, and uploads glyphs and images again. The GUI thread is blocked until the first frame has been rendered and submitted (`Qt:qsgthreadedrenderloop.cpp:567-577`, `819-824`).

### 3.4 Wakeups and redraws
- Idle windows cost no CPU: the render thread sleeps, and updates follow frame callbacks.
- **Any visual change redraws the whole window** and reports the whole surface as damaged (`Qt:qwaylandglcontext.cpp:509` passes no damage). A clock tick redraws the full bar.
- **Starting any animation requests a frame from every window** (`Qt:qsgthreadedrenderloop.cpp:1074-1081`).
- With more than one window visible, animations run from a CPU timer instead of the display's vsync (`:1131`). Any setup with a bar on two monitors is in this case.
- Known upstream: https://qt-project.atlassian.net/browse/QTBUG-126099 and https://qt-project.atlassian.net/browse/QTBUG-141353, both open. `updatesEnabled` exists to work around this.

### 3.5 Widget costs
- `ClippingRectangle`: two textures of the item's size plus a depth/stencil buffer (shared between same-size layers), and an extra render pass whenever content changes. The mask texture is redrawn only when the rectangle itself changes (`Qt:qsgrhilayer.cpp:72`, `201`).
- `MarginWrapperManager`: 24 bindable properties per instance (`src/widgets/marginwrapper.hpp:173-203`), to express padding.

---

## 4. Verdict

| Component | Verdict | Reason and how |
|---|---|---|
| Interface + proxy split | **STRIP** | Exists because of QML ownership and Qt window limits. Use one window object with explicit create, map, unmap, destroy |
| Keeping surfaces across hot reload | **KEEP** | No flicker on reload. Match by a stable window `id`; keep the surface if its type and output are unchanged |
| Render thread + GPU context per window | **CHANGE** | Largest cost here. One renderer for the process, with one glyph and image cache shared by all windows |
| Depth/stencil buffer per window | **STRIP** | A 2D shell can draw back to front (inferred) |
| Hide behaviour | **CHANGE** | Same rule for all windows: unmap, free the window's buffers, keep shared caches so re-show is cheap |
| Whole-window redraw | **CHANGE** | Track damage per window; redraw and report only what changed |
| State applied through a full frame | **CHANGE** | Commit mask, margins, zone and layer without rendering |
| PanelWindow | **KEEP** | The core of a shell. Expose `layer` and `keyboard` directly instead of `aboveWindows` and `focusable` |
| Exclusive zone modes | **CHANGE** | One field: `exclusive = "auto"`, a number, or `"ignore"`. Never scale the -1 value |
| Compositor-close recovery | **CHANGE** | Re-create panels automatically when their output returns |
| FloatingWindow | **KEEP** | Needed for settings windows. Title, sizes, close, fullscreen |
| Floating extras (parent, minimise, system move/resize) | **LATER** | Rare in a shell |
| PopupWindow | **KEEP** | Menus and tooltips |
| PopupAnchor model | **CHANGE** | Keep the `xdg_positioner` model; follow the item automatically, report the final geometry, and give a reason on dismissal |
| `parentWindow`, `relativeX`, `relativeY` | **STRIP** | Already deprecated upstream |
| Own X11 positioner and X11 panel | **STRIP** | Only needed if Minnow supports X11 |
| Region: rectangles and items | **KEEP** | Needed for click-through overlays and blur |
| Region: default behaviour | **CHANGE** | Add a mode that derives the input area from interactive elements; track ancestor movement |
| Region: ellipse, Xor, nesting, per-corner radius | **LATER** | Rare and expensive on the wire |
| `surfaceFormat.opaque` | **CHANGE** | Compute the opaque region from what is drawn; let it change at any time |
| `updatesEnabled` | **STRIP** | Workaround for Qt's cross-window redraws |
| `windowTransform` | **STRIP** | Always null; only forces bindings to re-run |
| `mapFromItem` family | **CHANGE** | One function returning a rectangle in window coordinates |
| `QsWindow` attached object | **CHANGE** | `element.window`, valid before the window is mapped |
| Deprecated writable `width`/`height` | **STRIP** | One name for requested size, a read-only name for actual size |
| `WrapperManager` | **STRIP** | Containers should simply hold children |
| `MarginWrapperManager` and the `Wrapper*` types | **STRIP** | Make `padding` a property of every container, and size to content by default |
| `ClippingRectangle`, `ClippingWrapperRectangle` | **CHANGE** | A `clip = true` property on any box with a `radius`, done with a rounded-rectangle test in the normal shader. No offscreen textures for simple cases |
| `IconImage` | **KEEP** | An `icon` element: name or path, one `size`, correct scale, shared cache |
| Zero-size item lint | **KEEP** | Good idea, and valuable for AI-written configs. Report file and line |

---

## 5. Traps

**Protocol and lifecycle**
1. Never attach a buffer to a layer surface before its first configure. Handle "resize and hide in the same frame" explicitly.
2. Hiding internally and being closed by the compositor must be separate code paths. Mixing them causes #1291.
3. Outputs disappear and return on suspend. Quickshell's screen object goes dangling, and Qt invents placeholder screens with empty names (#1214).
4. Callbacks can show, hide or destroy the window that is calling them. #620 (show and hide inside `windowConnected`) and #910 (anchor binding during a compositor close) are both crashes.
5. Two panels created together can swap positions between starts (#125). Give panels a defined creation order.
6. On scale change, compute buffer size from the new size **and** new scale together (#1630).
7. Special protocol values such as exclusive zone -1 must bypass scaling (#1346).
8. Running out of VRAM must hide the window, not abort. Lock screen surfaces miss this handling and abort (#1529).

**Layout and sizing**

9. Lay out content before the first map, or the window opens at the wrong size.
10. A panel anchored on both sides gets its size from the compositor, so width is unknown until the first configure.

**Masks**

11. An empty mask and no mask are opposites. Do not represent both as an empty list.
12. An item's position on screen depends on all its ancestors. Tracking only its own x/y leaves masks and blur stale (`src/core/region.cpp:41-44`; #697).
13. Existing Quickshell bugs, for the regression list: destroying a region's item does not update the mask (`src/core/region.cpp:50-52`), and a region replaced inside the list is never connected (`:295-307`).

**Popups**

14. Grabs need a recent input serial and must be requested before mapping. Seaside also requires the parent panel to accept keyboard input (section 2.12).
15. Clamp the anchor rectangle to the parent's geometry.
16. A click that dismisses a popup may also hit the button that opened it, which reopens it (inferred; common toolkit problem).
17. Do not copy the X11 positioner: it compares a vertical position with the screen's **left** edge (`src/core/popupanchor.cpp:275`).

**Other**

18. `colorChanged` never fires before the window exists, because the new value is stored before being compared (`src/window/proxywindow.cpp:440-444`).
19. Resetting `anchor.rect` changes the value without a signal or a new position (`src/core/popupanchor.cpp:150`).
20. #1130 (open) reports anchored panels that stop presenting after the first frame on Hyprland. The cause is not known to me; test frame callbacks there early.

---

## 6. Lua API notes

Names below are suggestions.

```lua
local bar = minnow.panel {
  id = "bar",                 -- stable id: keeps the surface across reloads
  output = "all",             -- one instance per monitor, follows hotplug
  anchor = { "top", "left", "right" },
  height = 32,
  layer = "top",              -- background | bottom | top | overlay
  keyboard = "none",          -- none | on_demand | exclusive
  exclusive = "auto",         -- "auto" | number | "ignore"
  background = "#1e1e2ecc",
}

local menu = minnow.popup {
  anchor = button,            -- any element; follows it while open
  side = "bottom",            -- which side of the anchor
  align = "start",            -- start | center | end
  if_blocked = { "flip", "slide" },
  grab = true,
  on_dismiss = function(reason) end,  -- "outside" | "parent_hidden" | "compositor"
}
```

What would make an AI-written config wrong in Quickshell, and the fix:

| Quickshell behaviour | Fix |
|---|---|
| `visible` defaults to true for panels, false for popups | State it on each type's page, or use `popup:open()` / `:close()` |
| `width` and `implicitWidth` both writable, one deprecated | One writable name. Actual size is read-only, and writing it is an error |
| Default colour is white | Default to transparent, or make it required |
| Opaque at creation blocks transparency later | No such limit |
| Setting `exclusiveZone` silently changes `exclusionMode` | One field |
| `edges` + `gravity` flags are hard to picture | `side` + `align`, with a diagram. Keep the raw form for advanced use |
| Popup does not follow its item | Follow by default |
| Mapping functions are not reactive | Say so in the first line, or make them reactive |
| Attached window is null until mapped (#671) | Always valid |
| Child geometry silently overwritten by wrappers | Error that names the property and the replacement (`padding`) |
| With `resizeChild: false`, margins become a ratio | Separate `align` property |
| Wrapper drops extra children with a warning | Containers accept any number of children |
| `closed` does not say why | Pass a reason |

Errors should name the element's `id`, the config file and line, the bad value and the accepted values.

---

## 7. Not verified, not read
- Nothing was run. The cost section comes from reading source. **Before fixing budgets, measure** one bar, two bars, a hidden floating window and a repeated tooltip.
- That hidden floating windows keep their colour buffers in Mesa is inferred.
- The popup re-anchor bug (2.5) is inferred from the code path in #1291.
- Seaside: only the layer shell and popup parts of `layer_scene.cpp` were read.
- X11 panel and the Hyprland surface and blur files were read only where they touch windows, polish and regions. Hyprland focus grab was not read.
- Upstream issues are reports by users. I confirmed the code path for #697, #1291 and #1346; the others are cited as reported.
