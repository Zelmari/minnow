# qt-inventory: what Quickshell takes from Qt, what it costs, and what Minnow must supply itself

Source read: Quickshell `9b0f339` (paths relative to its root). Qt source checked at tag `v6.12.1`.
Labels used throughout:
- **[counted]** I counted it from source with a script. **[inspected]** read from binaries with `readelf`/`size`.
- **[source]** read in Quickshell or Qt source. **[Qt docs]** stated by Qt documentation.
- **[published: who]** a number somebody else measured. I did not reproduce any of them.
- **[computed]** arithmetic from source constants. **(inferred)** my reasoning, not confirmed.

I ran no Qt program. There is no first-hand runtime memory number in this report.

---

## 1. Qt modules and class families Quickshell uses

Counts are references in 408 non-test `.cpp/.hpp` files (57,823 lines), with comments, strings and `#include`
lines removed. **[counted]**

| Qt module | Class family | Refs | Files | Used for | Weight |
|---|---|---|---|---|---|
| QtCore | QObject, signals, Q_PROPERTY, metatype | 3129 | 282 | Every exposed type; the reflection QML binds to | Total |
| QtCore | QString, QList, QHash, QVariant... | 2667 | 270 | General containers | Total |
| QtCore | Logging (qCDebug, categories, rules) | 1312 | 157 | All logging | Heavy, replaceable |
| QtCore | Bindable properties (QBindable) | 673 | 64 | C++-side reactive properties | Heavy |
| QtCore | File, process, watcher, timer, thread pool | 351 | 52 | FileView, Process, hot reload, async work | Medium |
| QtCore | JSON, data stream, date/time | 166 | 39 | IPC, compositor JSON, clock | Medium |
| QtGui | Geometry, colour, QRegion | 302 | 66 | Value types, input masks | Medium |
| QtGui | QWindow, QScreen, QGuiApplication, clipboard | 170 | 49 | Windows, outputs, app lifetime | Heavy |
| QtGui | QImage, QPixmap, QIcon, QPainter | 80 | 19 | Icon themes, tray and notification pixmaps | Medium |
| QtGui (private) | QHighDpi | 17 | 4 | Logical to native pixels for layer-shell | Light |
| QtQml | Engine, components, type registration | 495 | 141 | The scripting layer | Total |
| QtQml | QJSValue, QJSEngine | 37 | 7 | Script values (ScriptModel, IPC) | Light |
| QtQuick | QQuickItem, QQuickWindow, image provider | 227 | 38 | Windows, item geometry, icons | Heavy |
| QtQuick | Scene graph (QSG*) | 32 | 9 | Only screencopy textures and the clip widget | Light |
| QtQuick (private) | QQuickWindowPrivate, QSGRenderLoop, QRhi | 9 | 4 | Polish hack, updatesEnabled, incubation, Vulkan import | Light but fragile |
| QtWaylandClient | QWaylandClientExtensionTemplate | 36 | 33 | Binding each extra Wayland protocol | Heavy |
| QtWaylandClient (private) | QWaylandWindow, ShellSurface, ShmBuffer... | 110 | 42 | Layer-shell, lock, popups | Heavy and fragile |
| QtDBus | QDBus* | 425 | 52 | Tray, MPRIS, UPower, notifications, BlueZ, NM | Heavy |
| QtNetwork | QLocalSocket, QLocalServer | 68 | 11 | IPC sockets | Light |
| QtNetwork | QNetworkAccessManager | 14 | 2 | Only to feed preprocessed QML to the engine (`src/core/qsintercept.cpp:87-131`) | Accidental |
| QtWidgets | QApplication, QMenu, QLabel... | 42 | 8 | Platform menus (opt-in pragma) and the crash window | Accidental |
| QtQuickControls2 | none in C++ | 0 | 0 | Looked up in `CMakeLists.txt:97` but never linked; loaded if a config imports it. Style forced to Fusion (`src/launch/launch.cpp:178-181`) | Config-driven |
| QtShaderTools | build only | - | - | Compiles one shader, `cliprect.frag` | Build only |
| QtSvg | plugin | - | - | SVG icons, "implicit dependency" (`BUILD.md`) | Needed in practice |

44 files include private Qt headers and there are 16 Qt-version checks **[counted]**. `BUILD.md` says Quickshell
"MUST be rebuilt against each Qt release or crashes via ABI mismatches will occur."

**Main reading of this table:** Quickshell's own drawing code is tiny. It ships 7 widget QML files, one shader and
one screencopy node. Everything a user sees is drawn by Qt Quick. Dropping Qt means Minnow writes the renderer,
text, images, layout, input, focus, animation and reactive properties itself.

---

## 2. What QML gives a config author for free

"Uses" is the number of instantiations (or property uses) in four large public Quickshell configs: caelestia,
end-4, Dux/DMS and iNiR, 2,804 `.qml` files at December 2026 **[counted]**.
Caveats: Dux and iNiR dominate the totals. Configs wrap `Text`/`Rectangle` in their own types (`StyledText`), so
base types are **undercounted**; `font.*` and `radius` are better signals. The ratings are my judgement.

### Scene elements
| Item | Uses | Rating | Verdict | Reason |
|---|---|---|---|---|
| Item/container | 2236 | Essential | KEEP | Grouping, geometry, visibility |
| Rectangle with radius, border | 1650 (3557 radius) | Essential | KEEP | One rounded-rect shader or CPU routine covers most of a shell. Include per-corner radii |
| Gradient | 80 | Nice | KEEP (linear only) | Cheap inside the rect primitive |
| Text | 134 bare, 3425 `font.*` | Essential | CHANGE | See text below |
| Image | 135, 262 sourceSize | Essential | CHANGE | Always decode at display size, async, no CPU copy kept |
| Icon by theme name | 61 IconImage | Essential | KEEP | Tray, launcher and taskbar need it |
| Shadow | 38 DropShadow + 36 shadowEnabled | Nice | CHANGE | Analytic rounded-rect shadow in the rect primitive, not a blur pass |
| Clip to rounded rect | 48 | Essential | CHANGE | Qt's rectangular `clip` cannot do it. Quickshell's version needs two offscreen textures plus a shader (`src/widgets/ClippingRectangle.qml:55-91`). Clip in the image/rect shader instead |
| Rectangular clip | 411 | Essential | KEEP | Scissor |
| Vector paths, arcs | 75 Shape, 23 arcs | Nice | KEEP arc/ring; LATER general paths | Rings and graphs are common; arbitrary paths are not |
| Canvas | 22 | Nice | LATER | Graphs can be a dedicated `graph` element |
| Animated GIF | 21 | Unnecessary | LATER | Costs a frame timer forever |
| Particles, 3D, video, web view | 0-5 | Unnecessary | STRIP | Not shell work |

### Positioning
| Item | Uses | Rating | Verdict | Reason |
|---|---|---|---|---|
| Row/column/grid layouts | ~2,600 | Essential | CHANGE | QML has two overlapping families (`Row` and `RowLayout`). Offer one flex model |
| Anchors | 10,526 | Nice | CHANGE | Mostly `fill` and `centerIn`. Give those two plus align/margin on the parent layout |
| `Layout.*` hints | 4150 | Essential | KEEP | As plain child properties: grow, min, max, align |
| Implicit size (content decides size) | everywhere | Essential | KEEP | Popups and bars size to content. Quickshell needs a manual polish hack because Qt layouts do not update in hidden windows (`src/window/proxywindow.cpp:328-336`, QTBUG-126704) |
| Margin wrappers | - | Essential | CHANGE | Quickshell's wrapper sets up 10 bindings per instance (`src/widgets/marginwrapper.cpp:12-86`). `padding` should be a field on every container |
| Virtualised lists | 39 ListView, 10 GridView | Essential | KEEP | Launchers, notification history |
| Repeater | 733 | Essential | KEEP | Keyed list diffing in core |

### Bindings
| Item | Uses | Rating | Verdict | Reason |
|---|---|---|---|---|
| Automatic property bindings | in nearly every file | Essential idea | CHANGE | Reactivity is why people like QML. The Lua form should be explicit: functions that read signals re-run when those signals change |
| `onXChanged` | 3663 | Essential | KEEP | `signal:subscribe(fn)` |
| Loader/lazy creation | 896 + 125 | Essential | CHANGE | Make it the default: hidden windows should not exist. Quickshell's FAQ calls Loaders ["the main thing you can do"](https://quickshell.org/docs/guide/faq) to cut memory |
| States/transitions | 70 / 114 | Unnecessary | STRIP | Low use; state variable plus `animate` covers it |

### Animation
| Item | Uses | Rating | Verdict | Reason |
|---|---|---|---|---|
| Animate on change (`Behavior`) | 1965 | Essential | KEEP | By far the most used form. One per-property `transition = {duration, easing}` field |
| Number and colour tweens, easing | 1227 + 381 | Essential | KEEP | Curves incl. cubic bezier |
| Sequences, parallel | 177 | Nice | KEEP small | |
| Springs | 8 | Nice | LATER | Dux added springs separately, so some demand exists |
| Endless animations | 49 | Allowed, discouraged | CHANGE | Must stop when the surface is hidden or occluded |

### Text, images, input, accessibility
| Item | Uses | Rating | Verdict | Reason |
|---|---|---|---|---|
| Shaping, bidi, font fallback, emoji | implicit | Essential | KEEP | Window titles and notifications contain any script. Needs HarfBuzz-class shaping plus fontconfig |
| Elide, wrap, max lines | 698 / 436 | Essential | KEEP | Titles always overflow |
| Simple markup | 37 | Essential, small | KEEP subset | Notification bodies allow `<b> <i> <u> <a>`. No HTML engine |
| PNG, JPEG, SVG, WebP | - | Essential | KEEP | Icons, wallpapers, album art |
| Raw pixmaps | - | Essential | KEEP | Tray and notification D-Bus images |
| GIF, TIFF, TGA, ICNS, WBMP | - | Unnecessary | STRIP | Qt loads these as plugins; users rarely need them |
| Click, hover, wheel, drag | 540 + ~190 | Essential | CHANGE | QML has two systems (MouseArea and handlers). Offer one |
| Drag and drop between apps | 19 DropArea | Nice | LATER | |
| Touch, pinch | 0 pinch | Nice | tap/drag KEEP, pinch STRIP | |
| Key handling, focus | 481 / 945 | Essential | KEEP | Launcher, menus, lock screen |
| Single-line text input | 23 | Essential | KEEP | Launcher, password, Wi-Fi. Low count, but no shell works without it |
| IME (text-input-v3) | 109 mentions | Essential | KEEP | CJK users cannot search otherwise. Noctalia implemented it itself (`lib/wayland/text_input_service.cpp`) |
| Multi-line editor | 10 | Nice | LATER | |
| Accessibility tree | 809, 680 in Dux alone | Nice | LATER, plan roles now | Two of four configs use none. Require `role`/`label` fields in the element schema from day one so AT-SPI can be added without an API break |
| RTL mirroring | 314, almost all Dux | Nice | KEEP in layout | Cheap if designed in |

### Display and effects
| Item | Uses | Rating | Verdict | Reason |
|---|---|---|---|---|
| Fractional scaling | implicit | Essential | KEEP | `wp_fractional_scale_v1` + `wp_viewporter`, logical units in the API |
| Damage tracking | Qt lacks it | Essential | **Minnow must do better** | See section 3 |
| Frame pacing | implicit | Essential | CHANGE | Frame callbacks per surface. Qt falls back to a timer with more than one window |
| Custom fragment shaders | 34, 80 `.frag` files | Nice | LATER | Used for wallpaper transitions and visualisers, not bars |
| Blur behind a window | 69 | Essential look | KEEP | Compositor does it via `ext-background-effect-v1`. Costs Minnow nothing |
| Blur inside a window | 78 blurEnabled | Nice | LATER | Qt says blur and shadow ["are the heaviest effects"](https://doc.qt.io/qt-6/qml-qtquick-effects-multieffect.html). Offer pre-blurred static images |
| Offscreen layers (`layer.enabled`) | 301 | Avoid | STRIP from API | Each costs [`width x height x 4`](https://doc.qt.io/qt-6/qml-qtquick-item.html) of GPU memory. Mostly used for rounded masking and shadows, which Minnow's primitives do directly |

**A proof of scope exists.** Noctalia v5 dropped Quickshell and Qt for its own C++/OpenGL ES stack, MIT licensed,
with **Luau** plugins. Its replacement for this section is about 41,000 lines: `lib/render` 17,971 and `lib/ui`
23,398 **[counted]**. Text is Pango + Cairo. Its script-facing vocabulary is close to the "essential" rows above:
row, column, box, label, glyph, image, button, input, toggle, slider, select, progress, ring, graph, scroll,
drop zone. Clone: `/tmp/claude-1000/s/053150058909/scratchpad/noctalia/noctalia`.

---

## 3. Known runtime cost of Qt Quick

### 3.1 Libraries on disk [inspected, Arch qt6 6.12.1]
`qt6-declarative` is not installed here. I unpacked the Arch package (checksum matched the pacman database).

| Library | File size |
|---|---|
| libQt6Gui | 9.4 MiB |
| libQt6Quick | 7.6 MiB |
| libQt6Widgets | 7.6 MiB |
| libQt6Core | 6.7 MiB |
| libQt6Qml | 5.9 MiB |
| libQt6Network | 2.0 MiB |
| QmlModels, WaylandClient, DBus, OpenGL | 0.7-1.2 MiB each |
| libicudata (pulled in by QtCore) | 31.6 MiB |
| If a config imports Controls: Templates2 + Fusion + Basic + impls | about 9 MiB more |

| Load-time closure | Objects | Files | Writable segments |
|---|---|---|---|
| `quickshell` 0.3.2 | 80 | 117.4 MiB (Qt 43.3) | 3.3 MiB |
| Wayland client + xkbcommon + FreeType + HarfBuzz + fontconfig | 18 | 9.9 MiB | 0.2 MiB |
| LuaJIT | 5 | 4.3 MiB | 0.07 MiB |
| Mesa's EGL driver (any GL client loads it) | 38 | 248.6 MiB (LLVM 147, gallium 53) | 6.0 MiB |

Notes: `quickshell` misses 3 unresolved libraries (jemalloc, cpptrace, pxbackend) and excludes plugins and Mesa.
File size is not RAM: only touched pages load. The writable column is what each process can own privately from
library data. So **Qt's library size explains only a few MiB of private memory** (inferred). Its code pages are
still billed to the shell when it is the only Qt program running.

**The GPU driver matters as much as Qt.** Dux found it worth explicitly unmapping LLVM pages touched at startup
(dux-qt-runtime `README.md`). Any Minnow that uses GL or Vulkan pays that too; a CPU renderer into `wl_shm` would
not (inferred). That makes "do we need a GPU at all for a bar?" a real question for the design doc.

### 3.2 Per window [source + computed]
- Each window gets its own render thread and its own graphics device. Qt docs: the threaded loop "uses a dedicated
  context or device object for each rendering thread, and so for each QQuickWindow"
  ([QQuickWindow](https://doc.qt.io/qt-6/qquickwindow.html)). Source: `qsgthreadedrenderloop.cpp:894, 1284`.
- So glyph caches, texture atlas, shaders and pipelines are not shared between windows.
- Atlas size follows window size (`qsgrhiatlastexture.cpp:39-40`), created on the first small image.
- Quickshell keeps Qt's 24-bit depth + 8-bit stencil default (`src/window/proxywindow.cpp:115-124`).
- Qt asks to keep graphics resources of hidden windows by default (`setPersistentGraphics` is true and Quickshell never
  changes it). Quickshell destroys only popups on hide (`src/window/popupwindow.cpp:147`,
  `src/window/proxywindow.cpp:276, 296-320`). I did not verify exactly which buffers survive a hide on Wayland. Dux
  added explicit release of hidden windows' buffers, which suggests stock Qt keeps some (inferred).

| Window [computed] | One buffer | 2 colour + depth/stencil | Atlas, if created |
|---|---|---|---|
| Bar 2560x40 | 0.4 MiB | 1.2 MiB | 8 MiB |
| Fullscreen 1920x1080 | 7.9 MiB | 24 MiB | 16 MiB |
| Fullscreen 2560x1440 | 14 MiB | 42 MiB | 32 MiB |
| Fullscreen 3840x2160 | 32 MiB | 95 MiB | 64 MiB |

These are ceilings from constants. Drivers may allocate lazily or compress. Many configs use fullscreen transparent
windows to catch clicks or draw popups, which hits the lower rows.

### 3.3 Redraw behaviour
- Qt Quick presents whole frames: its Wayland path calls plain `eglSwapBuffers` with no damage
  (qtbase `qwaylandglcontext.cpp:509`) **[source]**. A blinking cursor redraws the whole window, and the compositor
  must treat the whole surface as changed.
- [Quickshell PR #1448](https://github.com/quickshell-mirror/quickshell/pull/1448) (open) adds partial damage.
  **[published: PR author, AMD 890M, niri]** CPU time -10%, client GPU time -16%, compositor GPU time -19%. The
  author warns the test is not typical use.
- With more than one visible window, Qt stops pacing animations by vsync and uses a timer
  (`qsgthreadedrenderloop.cpp:1109-1145`). A shell always has more than one. Quickshell also documents repaints
  hitting all windows with the alternative driver (`src/launch/launch.cpp:244-252`, QTBUG-126099).

### 3.4 Text
- Glyphs are stored as distance fields at a fixed 54 px base (108 px for thin fonts), one cache per font face per
  window (`qdistancefield.cpp:714-717`, `qsgdefaultrendercontext.cpp:340-345`) **[source]**.
- A 54 px cell is about 4.5 KiB: 100 Latin glyphs about 0.4 MiB, 3,000 CJK glyphs about 13 MiB, per face, per
  window **[computed]**. A 12 px bitmap glyph is well under 1 KiB.
- The atlas also wastes space. [dux-shell #4780](https://github.com/duxlabs-dev/dux-shell/issues/4780) reports VRAM
  going from ~300 MB to ~1.7 GB, which the maintainer traced to CJK glyph textures **[published: user report]**.
- Quickshell added a `DropExpensiveFonts` pragma that rejects woff/woff2 fonts to avoid "lag and excessive memory
  usage" (`changelog/v0.3.0.md:46`, `src/launch/launch.cpp:193-231`).

### 3.5 Images
- Qt keeps the decoded CPU copy after uploading to the GPU unless `QSG_TRANSIENT_IMAGES` is set
  (`qquickpixmapcache.cpp:138-145`) **[source]**. Every visible image is therefore stored twice.
- Unused images: 2 MiB cap, a quarter evicted every 30 s (`qquickpixmapcache.cpp:47-50, 108`). Small. Images in use
  are the cost, so `sourceSize` matters.

### 3.6 QML engine
- JS heap: 64 KiB chunks. GC does not run below about 1 MiB, then lets the heap reach 2x live size
  (`qv4mm.cpp:73-76, 1274-1280`). JS stack reserves 4 MiB and GC stack 2 MiB of address space
  (`qv4engine.cpp:121-122`). Incremental GC since Qt 6.8 ([docs](https://doc.qt.io/qt-6/qtqml-javascript-memory.html)).
- QML objects live on the C++ heap, not the JS heap (same page). Quickshell links jemalloc because "the QML engine
  and the quickshell reloader both cause large amounts of heap fragmentation ... leading to a perceived memory leak"
  ([commit](https://git.outfoxxed.me/poz/quickshell/commit/a8506edbb931867d881d5b854f7d15cb74e9086f)).
- **[published: Qt, 2018]** Qt Quick Controls example: 36.3 MB in Qt 5.6, 18.5 in 5.9, 13.0 in 5.12 beta
  ([blog](https://www.qt.io/blog/2018/11/16/qt-quick-performance-improvements-qt-5-12-lts)). Old, but the only
  official engine figure I found. I found no official Qt 6 number.
- **Quickshell loses QML's bytecode cache.** Qt caches compiled QML only for local files
  (`qv4compileddata.cpp:140, 201`), and Quickshell loads configs from `qs:` URLs. Its source says so
  (`src/launch/launch.cpp:233`). Every start recompiles everything.
  [PR #1049](https://github.com/quickshell-mirror/quickshell/pull/1049) (open) fixes it **[published: PR author]**:
  warm start 1.28 s to 0.77 s and about 40 MB less RSS.
- Hot reload builds a second engine beside the first, then destroys the old one
  (`src/core/generation.cpp:144-170`), so memory peaks at reload.

### 3.7 Whole-shell measurements by other people
| Who | Change | Before | After |
|---|---|---|---|
| [Dux 2.2](https://duxlabs.dev/blog/v2-2-release), December 2026 | Quickshell 0.3.2 to a fork, still Qt Quick | 372 MiB PSS idle | 224 MiB |
| | GPU memory idle | 398 MiB | 259 MiB |
| | Launch to first layer surface | 3,277 ms | 1,035 ms |
| | CPU idle (of one core) | 0.44% | 0.34% |
| [Noctalia v5](https://noctalia.dev/blog/announcing-noctalia-v5) | Quickshell to own C++/GLES, no Qt | "roughly 300 MB of RAM per monitor" | "about one-sixth" |

Dux: Ryzen AI 9 HX 370, two 1440p/1600p displays, median of 3 runs, two processes counted. They state the results
"do not isolate the runtime from other changes in 2.2." Noctalia gives no method. Both are self-reported by projects
promoting their own replacement. **I found no independent Quickshell benchmark.**

---

## 4. What is Qt's fault, what is Quickshell's, what is the config's

| Cost | Qt design | Quickshell | Config author |
|---|---|---|---|
| Thread + GPU device per window | **Yes** | Could group windows; does not | Number of windows, copies per monitor |
| Whole-frame redraw, no damage | **Yes** | | Anything that animates triggers it |
| Large glyph fields, cached per window | **Yes** | | Number of font faces and of windows |
| Images stored twice | **Yes** (default) | Does not set the opt-out | Missing `sourceSize` |
| Engine + fragmentation | **Yes** | Reloader adds to it, jemalloc masks it | Number of live objects and bindings |
| Recompiling at every start | Cache is local-file only | **Yes**, custom URL scheme | Config size (Dux: 275k lines) |
| Hidden windows keep graphics resources | Default | **Yes**, only popups are destroyed | Not using LazyLoader |
| Offscreen layers and blur | Costly when used | ClippingRectangle needs two | **Yes**, 301 layers in four configs |
| Constant wakeups | Animation timer | | **Yes**: 49 endless animations, 150 repeating timers, 611 `Process` uses (spawned commands) |

**What the evidence supports**
- Fixing only the Qt/Quickshell integration, with the config still in QML, saved Dux about 40% of memory and 68% of
  startup. So a large part of today's cost is neither inherent to Qt nor the config author's fault.
- 224 MiB remained. Noctalia's claim, if right, is about 50 MB per monitor without Qt. The remaining gap is plausibly
  Qt Quick itself plus config size, but **nobody has published a controlled split** (inferred).
- The FAQ's main advice is "use Loaders". A framework whose defaults are wasteful will be used wastefully. Minnow
  should make the cheap path the default one.

**What this means for Minnow** (inferred, for the design doc)
1. One render context for all surfaces, one glyph cache, one image cache.
2. Real damage tracking from the first commit. Retrofitting it onto Qt took Dux a 760-line tracker plus a
   1,287-line render path.
3. No frame, no timer and no wakeup while nothing changes. Hidden surface means no buffers.
4. Bitmap glyphs at the exact size used, not 54 px distance fields.
5. Decode images at display size, drop the CPU copy.
6. Rounded clip, border, gradient and shadow in one primitive, so no config ever needs an offscreen layer.
7. Cache compiled Lua or keep loading fast enough not to need it.
8. A lint/`minnow doctor` that names costly patterns: endless animations, sub-second timers, unsized images.

---

## 5. Traps and bugs seen while reading
- Zero-size item lint never fires: it checks for scheme `qsintercept` (`src/debug/lint.cpp:62`) but the scheme is
  `qs` (`src/core/rootwrapper.cpp:102`).
- `colorChanged` is never emitted without a window: the value is assigned before it is compared
  (`src/window/proxywindow.cpp:440-444`).
- Screencopy sizing with one constraint divides instead of scaling by aspect ratio
  (`src/wayland/screencopy/view.cpp:23-26`).
- ColorQuantizer cancel does nothing: workers receive a default `false` flag (`src/core/colorquantizer.cpp:183`,
  `.hpp:35-40`), and `cancelAsync` blocks the GUI thread until the global pool drains (`.cpp:272`).
- Layer-shell: Qt could reset a window's screen on creation (`src/wayland/wlr_layershell/surface.cpp:104-107`).
- Session lock: Qt committed a null buffer, which the protocol forbids. Quickshell carries three version-specific
  workarounds (`src/wayland/session_lock/surface.cpp:79-207`). Direct protocol use avoids this whole class.
- xdg_popup: "nobody supports set_reactive", so popups are repositioned by hand
  (`src/wayland/popupanchor.cpp:86-100`).

## 6. Lua API notes
- One layout family, one pointer-input system, one image element, one text element. QML has two or more of each, and
  that is a common way for people and AI agents to pick the wrong one.
- Animation as data on the property (`transition = { opacity = {ms=200, ease="out"} }`), not separate objects.
- Reading `border` in QML silently sets its width to 1 (`src/widgets/WrapperRectangle.qml:61-65`). No getters with
  side effects in Lua.
- Reject unknown property names with an error naming the closest valid one.

## 7. Limits of this report
- No runtime measurements were made. The clear next step is a controlled one: an empty Qt Quick layer-shell bar,
  versus the same bar in GLES, versus `wl_shm`, each measured for PSS, GPU memory and wakeups.
- I read in full: `src/widgets` implementations, `src/ui`, `launch.cpp`, `proxywindow.cpp`, `popupwindow.cpp`,
  `generation.cpp`, `rootwrapper.cpp`, the image/icon providers, lazy loader, layer-shell and lock surfaces, and the
  buffer manager. I read `dmabuf.cpp` only in part. Counts cover the whole tree.
- Qt bug reports (QTBUG-*) could not be opened; I cite them as Quickshell's source describes them.
- PR and issue contents were read through a page summariser, because GitHub's API rate-limited me.
- Vulkan presentation in Qt was not checked for damage support.
- Config commits counted: caelestia `6dfba12`, end-4 `cbd6bd0`, dux-shell `9d24443`, iNiR `a2d3532`. I deleted those clones
  and the unpacked Arch packages after counting, to free memory; the Dux runtime (`16ff512`), Noctalia (`4990542`) and Qt
  source files remain under the scratchpad in `dux/`, `noctalia/` and `qtsrc/`.
- Scripts: `/tmp/claude-1000/s/053150058909/scratchpad/tools/` (`count.py`, `qmlcount.py`, `anim.py`, `closure.py`).
