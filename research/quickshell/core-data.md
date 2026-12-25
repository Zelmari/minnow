# core-data: desktop entries, icons, models, clock, popups, menus, regions, screens, helpers

Scope: `src/core` files listed in the brief for this agent, headers and implementation read in full, plus `src/core/test`.
Paths are relative to the Quickshell root (commit 9b0f339). Files outside `src/core` were read only where they consume these types.
Qt claims were checked against the `dev` branch of qtbase/qtdeclarative on GitHub (copies in
`/tmp/claude-1000/s/053150058909/scratchpad/qtsrc-coredata/`), cited as `qt:<file>:<line>`. The installed Qt is 6.12.1, so line
numbers may differ slightly from it. Nothing was built or run. No memory or CPU number here was measured; computed figures say so.

## 0. General shell need, or only a bridge into QML?

| Component | Kind | Why |
|---|---|---|
| desktopentry, desktopentrymonitor | Shell need | Launchers, icons and names for windows, notifications |
| iconimageprovider | Shell need, QML-shaped | Icon theme lookup is needed; `image://icon/...` URLs are QML's only way to receive pixels |
| imageprovider (QsImageHandle) | Bridge | Exists to turn in-memory pixels into a URL QML's Image can load |
| iconprovider | Bridge | Turns a QML image URL back into a QIcon for QMenu |
| model (ObjectModel) | Bridge | QAbstractListModel around a list of C++ objects |
| scriptmodel | Bridge, but contains a needed idea | Keyed list diff, so list rows are kept rather than rebuilt |
| popupanchor | Shell need | xdg_positioner semantics. The manual positioner in the same file is only used off Wayland |
| platformmenu, qsmenuanchor | Bridge to QtWidgets | Shows menus through QMenu |
| qsmenu | Shell need | Abstract menu tree (tray menus) |
| qmlscreen | Shell need, thin wrapper | Output info |
| region | Shell need | Input region and blur region |
| transformwatcher | Bridge | Makes up for QML coordinate mapping not being reactive |
| clock | Shell need | |
| elapsedtimer, easingcurve | Script conveniences | One function each in Lua |
| colorquantizer | Optional extra | Wallpaper-based colours |
| util, stacklist | Internal C++ helpers | Mostly Qt signal/property boilerplate |
| common | Internal | Launch time and the original environment |

---

## 1. Desktop entries

### What it does
- QML singleton `DesktopEntries`: `applications` (ObjectModel, excludes Hidden and NoDisplay), `byId(id)`, `heuristicLookup(name)`,
  signal `applicationsChanged` (`desktopentry.hpp:294-319`).
- `DesktopEntry`: id, name, genericName, startupClass, noDisplay, comment, icon, execString, command (list), workingDirectory,
  runInTerminal, categories, keywords, actions, `execute()` (`desktopentry.hpp:50-108`).
- `DesktopAction`: id, name, icon, execString, command, `execute()` (`desktopentry.hpp:176-209`).
- External interface: XDG Desktop Entry spec files in `$XDG_DATA_HOME/applications` and each `$XDG_DATA_DIRS/applications`
  (`desktopentry.cpp:484-504`), inotify through QFileSystemWatcher.
- C++ consumers inside Quickshell: only notifications, to resolve an app icon (`src/services/notifications/notification.cpp:129`).

### How it works
- The manager is a lazy singleton, created on first use from QML (`desktopentry.cpp:433-436`).
- **First scan is synchronous on the UI thread, but its result is delivered later.** The constructor calls
  `DesktopEntryScanner(this).run()` directly (`desktopentry.cpp:415`), which reads and parses every file, then posts the result with
  `Qt::QueuedConnection` (`desktopentry.cpp:365-370`). So the UI thread pays for the whole scan, and the first
  `byId()` / `heuristicLookup()` / `applications` read still sees nothing.
- Later scans run on the global thread pool (`desktopentry.cpp:478-481`), one at a time with a single queued follow-up
  (`:472-476`, `:507-513`).
- Directories are scanned lowest priority first (`desktopentry.cpp:358`), later entries replace earlier ones by id. `Hidden=true`
  removes everything of lower priority with that id (`:522-533`).
- Id rule: subdirectory names joined with `-` (`desktopentry.cpp:382`, `:398`), as the spec asks.
- Localised keys: score 4/3/2/1 for lang_TERR@mod / lang_TERR / lang@mod / lang, mismatched territory or modifier scores 0
  (`desktopentry.cpp:62-74`, choice at `:186-197`). Locale comes from `LC_MESSAGES`, then `LANG` (`:80-81`).
- Exec parsing merges the spec's two escape layers (string escapes, then quoting) into one state machine with an escape counter of up
  to 4 backslashes (`desktopentry.cpp:269-337`).
- `heuristicLookup`: exact id, lowercase id, then a linear scan for exact StartupWMClass, then lowercase StartupWMClass
  (`desktopentry.cpp:448-465`).
- Monitor: any directory event starts a 100 ms trailing debounce, then a **full** rescan of all directories
  (`desktopentrymonitor.cpp:28`, `:64-68`; `desktopentry.cpp:469-482`).

### Spec coverage
Handled: Type=Application, Name, GenericName, Comment, Icon, Exec, Path, Terminal (exposed, not acted on), Categories, Keywords,
NoDisplay, Hidden, StartupWMClass, Actions, locale variants (`desktopentry.cpp:113-158`).

Not handled:
- `TryExec`, `OnlyShowIn`, `NotShowIn`: no code reads them, so uninstalled or other-desktop-only apps are listed.
- `DBusActivatable`, `MimeType`, `StartupNotify`, `PrefersNonDefaultGPU`, `SingleMainWindow`, `Implements`, Type `Link`/`Directory`.
- Exec field codes are all dropped, including `%i`, `%c` and `%k`, which are meant to expand to the icon, name and file path
  (`desktopentry.cpp:311-318`). Inside quotes `%` is left as is, so `%%` stays doubled there (`:279-307`).
- Quoted empty arguments (`""`) are dropped, because an argument is only kept when non-empty (`desktopentry.cpp:321-334`).
- String escapes (`\s \n \t \r \\`) are decoded only in Exec, not in Name, Comment and so on. `\;` in lists is not decoded: lists are a
  plain split on `;` (`desktopentry.cpp:133-135`).
- `LC_ALL` is ignored (`desktopentry.cpp:80-81`).
- `execute()` ignores Terminal (documented, `desktopentry.hpp:97`) and passes no xdg-activation token to the new process
  (`src/core/qmlglobal.cpp:299-330`), so a launched app cannot prove the launch came from user input. The unparsed key map is stored
  (`desktopentry.hpp:45`, `:169`) but never exposed.

### Cost
- **Rescans fire on unrelated file activity.** The monitor adds every parent directory of each applications dir up to `/`
  (`desktopentrymonitor.cpp:13-23`). Qt's directory watch covers attribute changes, moves, creates and deletes
  (`qt:qfilesystemwatcher_inotify.cpp:251-259`). So creating or renaming any file directly in `$HOME`, `~/.local`, `~/.local/share` or
  `/` re-reads and re-parses every `.desktop` file. Any program that saves by rename or drops a temp or lock file in those folders triggers it (inferred from the watch mask, not observed).
- **Each rescan replaces overridden entries.** When the same id exists in a system dir and a user dir, the system file is processed
  first and takes over the existing object (`desktopentry.cpp:537-540`), then the user file finds no old object, makes a new one and
  deletes the first (`:541-543`, `:556-562`). So after every rescan each overridden app is a different object, script references to it
  are dead, and its row is removed and re-added.
- **One change notification per row.** `diffUpdate` inserts and removes one row at a time and each emits `valuesChanged`
  (`model.hpp:93`, `:127`, `:132-150`). With N visible apps the first load emits it N times, and a script binding such as
  `[...DesktopEntries.applications.values].sort(...)` (the documented pattern, `scriptmodel.hpp:88`) is re-evaluated for each one (inferred
  from QML binding semantics). `diffUpdate` itself is O(n^2).
- `applications` order comes from `QHash::values()` (`desktopentry.cpp:582`), so it is arbitrary and can reshuffle when the hash grows.
- Memory per app: 12 bindable properties with their own signals, a second full copy of the parsed struct (`desktopentry.hpp:169`), and
  the raw key map. Qt's implicit sharing means string data is mostly shared, not duplicated. All files are converted to UTF-16 to parse.

### Verdict
**CHANGE** (desktopentry and monitor). Needed, but: parse off the main thread and lazily, keep only the fields used, watch only the
applications directories, re-read only the changed file, and send one batched "changed" event.

### Traps
- An applications directory that does not exist at startup is never watched, nor are its parents (`desktopentrymonitor.cpp:47-48`). A user
  who creates `~/.local/share/applications` later gets nothing until restart.
- Subdirectories are watched one level deep, not through symlinks (`desktopentrymonitor.cpp:60-61`), but the scan is fully recursive and
  follows symlinks (`desktopentry.cpp:378-383`). New subdirectories are not added to the watch.
- In-place edits (open, truncate, write) are missed: Qt's directory mask has no `IN_MODIFY` or `IN_CLOSE_WRITE`. Editors that save by
  rename are seen. Minnow should watch `IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_CREATE`.
- A mask file containing only `Hidden=true` with no `Type` is discarded before Hidden is read (`desktopentry.cpp:115`), so it masks nothing.
- Trailing whitespace and CRLF broke parsing until October 2026 (`changelog/next.md`, commit 30a5d60).
- Action order must follow the `Actions=` list, not group order (`desktopentry.cpp:202-206`, commit c030300).
- Ids passed to `byId` may differ from the desktop id only by case, hence the lowercase map (`desktopentry.cpp:438-446`, commit db23c02 "paper over id casing issues").

### Lua API notes
- `byId()` and `heuristicLookup()` are plain functions with no change signal, so `icon: DesktopEntries.byId(x).icon` stays wrong if it was
  evaluated before the scan finished. Nothing in the docs says so. In Lua, either make the first call block until loaded, or return a
  value and document an `apps.on_change`.
- Suggested shape: `minnow.apps.list()`, `minnow.apps.get(id)`, `minnow.apps.match(app_id)` (documented match order),
  `app:launch{ files=..., terminal=... }`. `launch` should expand field codes, honour Terminal, pass an activation token, and put the
  child in its own systemd scope. Return plain read-only tables, sorted by name.

---

## 2. Icons and images

### What it does
- `Quickshell.iconPath(name)`, `iconPath(name, check)`, `iconPath(name, fallback)`, `hasThemeIcon(name)` (`src/core/qmlglobal.cpp:333-346`)
  return `image://icon/<name>?path=...` or `?fallback=...` strings (`iconimageprovider.cpp:68-84`).
- `IconImageProvider` answers those URLs with `QIcon::fromTheme`, then the fallback name, then a loose file in the given path, then a
  magenta/black checkerboard (`iconimageprovider.cpp:12-66`).
- `QsImageHandle` / `QsIndexedImageHandle`: a global map from id to live handle, served as `image://qsimage/<id>` or `image://qspixmap/<id>`
  (`imageprovider.cpp:15-46`, `:60-93`). Users: tray icons, notification images, dbusmenu PNGs.
- `iconprovider`: wraps an image URL as a QIcon for QMenu, caching one pixmap because "QMenu re-calls pixmap() every time the mouse moves"
  (`iconprovider.cpp:17-36`).
- Icon theme: Qt platform theme, or `//@ pragma IconTheme` / `QS_ICON_THEME` (`src/launch/launch.cpp:78`, `:116`, `:135-137`).

### Where decoded image memory lives, and whether it is freed
Quickshell itself has no image cache and never tunes Qt's (no use of `purgeCache`, `QPixmapCache` limits or `QSG_TRANSIENT_IMAGES`
anywhere in `src`). Up to five copies exist for one visible themed PNG icon:

1. **Source bytes.** Notification images keep the raw, uncompressed D-Bus pixel array for the life of the notification
   (`src/services/notifications/dbusimage.hpp:39`). dbusmenu keeps the compressed PNG (`src/dbus/dbusmenu/dbusmenu.hpp:42`).
2. **The native-size decode inside QIcon.** `PixmapEntry::basePixmap` is loaded once and kept as long as the QIcon lives
   (`qt:qiconloader.cpp`, `PixmapEntry::pixmap`). `QIcon::fromTheme` keeps QIcons in a global QCache (`qt:qicon.cpp:1410-1424`) with the
   default limit of 100 icons, counted by entry, not bytes (`qcache.h:142`). A 512 px app icon shown at 24 px keeps its 512 px decode (1 MB, computed).
3. **The scaled copy in QPixmapCache**: 10 MB limit, trimmed about 25% per minute when idle (`qt:qpixmapcache.cpp:61`, `:244-279`).
4. **A CPU QImage in Qt Quick's pixmap cache**, held for as long as any Image shows it, even after upload to the GPU. It is dropped after
   upload only if `QSG_TRANSIENT_IMAGES` is set (`qt:qquickpixmapcache.cpp:137-150`).
5. **The GPU texture** (atlas or own).

Copies 2 to 4 may share one buffer when sizes and formats match (inferred from Qt implicit sharing), so this is an upper bound.

Freeing: images no longer shown move to an unreferenced list capped at 2 MB, and a quarter of that list's bytes are dropped every
30 s until it is empty (`qt:qquickpixmapcache.cpp:47-50`, `:108`, `:1448-1457`). So memory is freed, but slowly, and a 30 s wakeup runs until it drains.
The cache key is URL + region + requested size (`qt:qquickpixmapcache.cpp`, `QQuickPixmapKey` use in `load`), so **each distinct size is a separate
decode and copy**. An icon whose size is animated decodes on every new size; IconImage's docs warn against exactly this (`src/widgets/IconImage.qml:19-22`).

### Other findings
- Lookup is fast when `icon-theme.cache` exists: Qt maps that file and only stats directories the cache lists, but ignores it if any theme
  directory is newer (`qt:qiconloader.cpp:260-290`, `:491-510`). Without a cache it stats every size directory for `.png` and `.svg`. `index.theme` is
  parsed through QSettings per theme in the inheritance chain.
- Qt also does dash fallback (`a-b-c`, `a-b`, `a`) (`qt:qiconloader.cpp:563-572`). So `iconPath(name, true)`, documented to return `""` if the icon
  does not exist, returns a URL when only a generic parent icon exists. `hasThemeIcon` checks the resolved name and is right.
- `iconPath(name, true)` calls `fromTheme(...).isNull()` on the UI thread. Icon decode is also on the UI thread by default, since
  `asynchronous` defaults to false (`src/widgets/IconImage.qml:32-34`).
- `icon.pixmap(w, h)` (`iconimageprovider.cpp:39`) uses `qApp->devicePixelRatio()` (`qt:qicon.cpp:937-939`), which Qt documents as the highest ratio of
  any screen. On mixed-scale setups, low-scale outputs get oversized icons.
- I found no code that reloads visible icons when the icon theme changes. The URL stays the same, so QML has no reason to reload (inferred).

### Verdict
- iconimageprovider: **CHANGE**. Do our own lookup against mapped `icon-theme.cache` files, pick the file for size x scale, decode
  straight to the target pixel size, upload, and free the CPU copy. Cache by bytes, drop on last use plus a small LRU.
- imageprovider handles: **CHANGE**. Lua gets image objects, not URLs. Version numbers in URLs only exist to defeat QML's cache.
- iconprovider: **STRIP** (only QMenu needs it).

### Traps
- Never reuse image ids: QML served stale pixels for a recycled id until handles got ever-increasing ids and a change counter
  (`imageprovider.cpp:15-18`, `:89-93`, commit cdaff29).
- Tray `IconThemePath` is only searched as a flat folder for the basename (`iconimageprovider.cpp:18-22`, `:35`), not as a theme directory
  tree. Apps that ship `hicolor/22x22/...` under it fail unless Qt finds the name elsewhere (inferred from the lookup order).
- `?path=` is parsed before `?fallback=` and takes the rest of the string, so a URL with both is misread (`iconimageprovider.cpp:18-31` versus
  `:75-81`). No current caller passes both.
- Notification images: rowstride must equal width x channels or Quickshell warns and then uses the data anyway
  (`src/services/notifications/dbusimage.cpp:45-48`). Real senders may pad rows, so honour the stride.
- Zero-size requests are replaced by 2x2 and invalid ones by 100x100 (`iconimageprovider.cpp:37-38`), because QML asks before layout.

---

## 3. List diffing: ScriptModel and ObjectModel

### What it does
- `ObjectModel<T>`: read-only list of QObjects as a QAbstractListModel with one role `modelData`, plus `values`, `indexOf` and four signals
  for pre/post insert and remove (`model.hpp:40-69`). Every service list (tray, windows, notifications, workspaces) is one.
- `ScriptModel { values: <expression>; objectProp: "key"; comparisonMode: Structure|Identity }` (`scriptmodel.hpp:62-141`). It keeps list rows
  alive when a JS expression returns a new array. Without it Repeater and ListView destroy and rebuild all rows (`scriptmodel.hpp:38-41`).

### How the diff works (`scriptmodel.cpp:73-239`)
Greedy walk of the old and new lists together:
1. Equal items: advance both.
2. New item exists later in old: if the current old item is not in the rest of new, remove a run of such items (`:132-149`). Otherwise move a
   run of matching consecutive items as one block (`:150-175`).
3. New item not in old: insert the whole run of new items (`:176-201`).
4. At the end: remove leftover old items, or append leftover new items (`:106-128`).
5. A final pass swaps in new values that matched by key or structure but are not the same object, and emits `dataChanged` for each run
   (`:208-228`). This was missing until October 2026 (commit d7ee6d1), so rows showed old data.

Equality: strict identity, else compare `objectProp` values, else (default) deep structural comparison with cycle protection
(`scriptmodel.cpp:24-70`, `:88-99`). Native types such as QObjects are never compared by fields (`:31-34`, commit c6a5160).

Setting `values` while a diff is running stores the newest list and applies it after (`:232-236`, `:241-246`). Tests cover 13 fixed diff
cases, structural equality, modes and data updates (`test/scriptmodel.cpp:109-336`). There is no randomised test and none for re-entrancy.

### Cost
- Each "is this item in the other list" test is a linear scan, so a diff is O(n*m) comparisons, and in the default mode each comparison may
  walk two JS objects. The docs call Identity "faster" (`scriptmodel.hpp:102-103`) but it is not the default.
- Block moves call `QList::move` per element (`:168-170`).
- ObjectModel's `diffUpdate` is also O(n^2) and notifies per row (see section 1).

### Verdict
- ObjectModel: **STRIP** the type. Services expose plain Lua arrays plus one batched change event.
- ScriptModel: **STRIP** the type, **KEEP** the idea. The toolkit's list element takes `items` and a required `key` function, and does the diff
  itself with a key-to-row map (O(n)) plus longest-increasing-subsequence for minimal moves.

### Traps
- Duplicates are "undefined" behaviour (`scriptmodel.hpp:66-67`). A keyed diff should report duplicate keys with the key and both indexes.
- Moves need "remove old, then insert", or elements appear twice. ObjectModel got this wrong until April 2026 (`model.hpp:140-146`,
  commit 055e384).
- Script code can re-enter during change callbacks. Collect the operations first, then notify.
- Storing raw pointers to script-visible objects in a model caused use-after-free crashes (commit a611932, `changelog/v0.3.1.md:10`).

### Lua API notes
Two list types, `.values` versus the model itself, `model[3]` silently not reactive (`model.hpp:26-37`), and copying before `sort()`
(`scriptmodel.hpp:81-90`) are the most confusing things in this group. One plain-table list with a `key` removes all four.

---

## 4. Clock and timers

### SystemClock (`clock.hpp`, `clock.cpp`)
- `enabled`, `precision` (Hours, Minutes, **Seconds by default**, `clock.hpp:36-37`), `date`, `hours`, `minutes`, `seconds`. All four values
  share one `dateChanged` signal (`clock.hpp:42-48`).
- One QTimer per SystemClock, re-armed after each tick for the next boundary (`clock.cpp:61-88`).
- Wakeups: 1 per second at Seconds, 1 per minute at Minutes, 1 per hour at Hours, plus the repaint each causes. Two clocks are two timers
  (Qt coarse timers may align them, inferred).
- **No link to visibility.** A clock in a hidden popup keeps ticking unless the script sets `enabled: false`.
- **The timer is monotonic.** QTimer uses `steady_clock` (`qt:qtimerinfo_unix.cpp`, throughout), which does not advance during suspend, and nothing listens for
  clock changes. After resume or a manual clock change the display is wrong until the remaining interval elapses: up to a minute at
  Minutes, up to an hour at Hours.
- **Minute precision is coarser than documented.** Docs say within 50 ms (`clock.hpp:26-29`). Qt turns coarse timers of 20 s or more into
  "very coarse" whole-second timers (`qt:qtimerinfo_unix.cpp:282-288`, `:309-315`), so a minute tick can be up to about a second off. If it fires more
  than 500 ms early, `setTime` publishes the old minute and a second timer is armed (`clock.cpp:46-59`, `:66-71`).
- History worth reusing: naive versions broke at midnight (commit a4903ea), re-fired a few ms later when the timer was early (9555b20), and broke
  on clock changes (1d2bf5d). Absolute wall-clock deadlines avoid all three.

Verdict: **CHANGE**. One `timerfd` on `CLOCK_REALTIME` with an absolute deadline and `TFD_TIMER_CANCEL_ON_SET` for the whole shell, set to the finest
unit any *visible* element needs. An absolute wall-clock deadline that passed during suspend is due immediately on resume, and the flag makes the read fail with ECANCELED on a clock step (timerfd_create(2)). Default to minutes, or derive the unit from the
format string: `clock{ format = "%H:%M" }` needs one wakeup a minute.

### ElapsedTimer (`elapsedtimer.hpp`)
`elapsed`, `restart` and Ms/Ns variants over QElapsedTimer. **STRIP**: one function, `minnow.monotonic()`, returning seconds.

### EasingCurve (`easingcurve.hpp`)
QEasingCurve plus `valueAt` and `interpolate` for numbers, points and rects. **CHANGE**: a pure function `minnow.ease(name_or_bezier, t)` shared
with the animation system. No object needed.

---

## 5. Popup positioning

### What it does
`PopupAnchor` (`popupanchor.hpp:76-205`), used by PopupWindow and QsMenuAnchor: `window` or `item`, `rect`, `margins`, `edges` (point on the anchor rect),
`gravity` (direction to grow), `adjustment` (Flip, Slide, Resize flags; default **Slide only**, `popupanchor.hpp:70`), `anchoring` signal, `updateAnchor()`.
These map one to one onto `xdg_positioner`: anchor rect, anchor, gravity, constraint_adjustment. The flag values equal the protocol's, so they
are sent unchanged (`src/wayland/popupanchor.cpp:43`).

### How it works
- Two implementations behind a static pointer (`popupanchor.cpp:206`, `:374-385`):
  - **Wayland** (`src/wayland/popupanchor.cpp:18-96`): before the popup exists, writes private QtWayland window properties `_q_waylandPopup*` (`:102-116`).
    Afterwards builds its own positioner and calls `xdg_popup.reposition`. With xdg_wm_base older than v3 it hides and re-shows the popup (`:34-39`).
  - **Generic** (`popupanchor.cpp:208-370`): computes screen coordinates itself, for X11.
- State is compared with the last sent state to skip no-op repositions (`popupanchor.cpp:22-27`). The Wayland path stuffs "popup exists" into the
  anchorpoint field so the comparison notices when the popup went away (`src/wayland/popupanchor.cpp:24-26`).
- Repositions happen on parent move or resize, popup resize, and anchor property changes, deferred to the polish step
  (`src/window/popupwindow.cpp:18-23`, `:47-60`, `:128-145`).
- Item anchors are mapped to window coordinates only at show time or on `updateAnchor()` (`popupanchor.cpp:187-204`; documented at `popupanchor.hpp:83-87`).
  If the item moves later, the popup does not follow.
- `positioner.set_reactive()` is sent, but the authors note "no compositor supports it enough to test" (`src/wayland/popupanchor.cpp:86-88`).

### Verdict
**CHANGE** (PopupAnchor): keep the xdg_positioner model, **STRIP** the generic positioner if Minnow is Wayland only. The layout engine knows
element positions, so an anchor to an element can follow it automatically and reposition only when the rect really changes.

### Traps
- xdg_positioner needs a non-empty anchor rect. A zero-size item crashed Quickshell (`changelog/v0.2.0.md:64`), hence the 1x1 clamps (`popupanchor.cpp:122-123`, `:142-143`,
  `:197-198`).
- Seaside handles `xdg_popup.reposition` and unconstrains against the full output, but has no code for the `reactive` flag
  (`/home/zelmari/Projects/seaside/src/layer_scene.cpp:646-652`, `:672-676`; no match for "reactive" in `src`). Minnow must reposition itself.
- Seaside destroys a popup that takes a grab when its layer surface has keyboard interactivity `none` (`layer_scene.cpp:657-661`). A bar needs `on_demand` before it opens a
  grabbing menu.
- Quickshell always sends reposition token 0 and ignores the `repositioned` event (`src/wayland/popupanchor.cpp:90`), so it cannot tell which geometry a
  configure belongs to.
- The generic positioner compares y against `screenGeometry.left()` instead of `top()` (`popupanchor.cpp:275`). Do not port its maths.
- `resetRect()` clears the user rect without emitting a signal or recomputing (`popupanchor.cpp:150`).

### Lua API notes
`edges` and `gravity` are protocol words and the usual mistake is to set one without the other. The `anchoring` signal exists only because
QML coordinate mapping is not reactive. Suggested: `popup{ anchor = button, side = "bottom", align = "center", gap = 4, overflow = {"flip","slide"} }`,
where `side` sets both edge and gravity. Default overflow should include flip.

---

## 6. Menus

### What it does
- `QsMenuHandle` (something that can yield a menu), `QsMenuEntry` (isSeparator, enabled, text, icon, buttonType, checkState, hasChildren,
  `triggered()`, `display()`), `QsMenuOpener` (gives a menu's `children`) (`qsmenu.hpp`). dbusmenu implements them.
- `QsMenuAnchor` (`open()`, `close()`, `anchor`, `menu`, `visible`) and `QsMenuEntry.display()` show the tree as native `QMenu` windows (`platformmenu.cpp`).

### How it works
- Native menus need a QApplication, so the user must add `//@ pragma UseQApplication` or get an error (`platformmenu.cpp:81-86`, `:124-129`; `qsmenuanchor.cpp:20-25`).
  The core library links Qt Widgets either way (`src/core/CMakeLists.txt:58`).
- The whole tree is built up front: each entry's constructor builds its children (`platformmenu.cpp:54-55`, `:180-197`), one QMenu per submenu. Any change in a menu's children deletes
  and rebuilds that menu's child widgets, once per changed row (`:64`, `:170`).
- Reference counts tell the source app a menu is open: `ref()` emits `opened`, last `unref()` emits `closed` (`qsmenu.cpp:37-45`), and dbusmenu loads or drops the layout from
  the handle's count (`src/dbus/dbusmenu/dbusmenu.cpp:517-536`).
- The Wayland hook rewrites submenu geometry with several fixes: "geometry is intermittently null" until `sizeHint()` is called, a first-row offset, and a one-pixel
  shift that made both Qt and the compositor flip (`src/wayland/platformmenu.cpp:24-52`).

### Verdict
- platformmenu, qsmenuanchor: **STRIP**. They bring in Qt Widgets, do not go through the shell's own rendering, and need several positioning workarounds.
- qsmenu: **CHANGE**. Keep a small menu data model, let the toolkit draw it with ordinary Minnow elements in popups, and ship one good default menu.

### Traps
- `display(PopupAnchor*)` never checks that a menu exists (`platformmenu.cpp:123-151`), unlike the other overload (`:87-89`), so a root entry without children
  dereferences null. dbusmenu avoids it by always reporting the root as having children (`src/dbus/dbusmenu/dbusmenu.cpp:98`).
- Changing `QsMenuAnchor.menu` while open drops the platform menu but stays "open" and never releases the old handle (`qsmenuanchor.cpp:101-121`), so the reference counts end up wrong.
- `QsMenuOpener` takes a new reference on every `menuChanged` without releasing the previous one (`qsmenu.cpp:77-83`). Safe only if the old root was destroyed.
- Reference counting that scripts can see is hard to get right. In Lua, tie it to the popup being visible.

---

## 7. Screens (`qmlscreen`)

`ShellScreen`: name, model, serialNumber, x, y, width, height, physicalPixelDensity, logicalPixelDensity, devicePixelRatio, orientation, primaryOrientation
(`qmlscreen.hpp:31-47`). A wrapper over QScreen. The wrapper list is rebuilt on screen add, remove and primary change, reusing wrappers for screens still present
(`src/core/qmlglobal.cpp:116-143`).

- After unplugging, a stored screen returns `"{ NULL SCREEN }"`, 0 or 0.0 and warns (`qmlscreen.cpp:36-142`). Re-plugging makes a new object (`qmlscreen.hpp:18-20`).
- `serialNumber` is always empty on Wayland: Qt's Wayland screen class does not override it and the base returns an empty string (`qt:qplatformscreen.cpp:267-270`, no `serialNumber`
  in `qt:qwaylandscreen.cpp`). The docs do not say so.
- "Some callers can potentially pass a freed QScreen", and correctness depends on handler registration order (`src/core/qmlglobal.cpp:91-92`).

Verdict: **CHANGE**. Read `wl_output` and `xdg_output` directly. Key outputs by name (`DP-1`), so a config refers to a name that may come and go, and gets `nil` rather
than a fake string. Expose make, model and description, not serial. Drop orientation duplicates.

---

## 8. Region

`Region`: shape Rect or Ellipse, `item` or x/y/width/height, per-corner radius, nested child regions combined with Combine, Subtract, Intersect or Xor
(`region.hpp:50-110`). Used for the input mask (`src/window/proxywindow.cpp:660-669`) and the blur region (`src/wayland/background_effect/qml.cpp:96-119`).

- Rounded corners and ellipses become QRegion rectangles, so the result is roughly one rectangle per scanline of each curve (inferred from QRegion's rectangle-only
  representation). Every one is sent to the compositor on each change.
- Only the item's own x, y, width and height are watched (`region.cpp:41-44`), not its ancestors', so a region goes stale when a parent moves. The docs suggest emitting
  `changed()` by hand (`region.hpp:161-165`).
- Origin is truncated and size rounded up (`region.cpp:161-167`), so a fractional origin can leave the last pixel column uncovered.
- With the default Combine mode the mask replaces the whole-window area rather than adding to it (`region.cpp:244-252`).
- Replacing a child in the list does not connect the new child's signals (`region.cpp:295-307`), so it can be destroyed while still referenced.
- `Intersect` is described as the opposite of `Xor` (`region.hpp:37-42`), which is not a useful way to explain either.

Verdict: **CHANGE**. Compute the input region from the element tree: every element with an input handler, or marked `input = true`, adds its rect. Offer explicit rects as
an override. For click-through, plain bounding rects are enough. Keep corner radius only for blur.

---

## 9. TransformWatcher

Watches every item on the path between two items and emits `transformChanged` when any x, y, size, scale or rotation changes (`transformwatcher.cpp:76-90`). Its `transform` property
is always undefined and only exists to force a binding to re-evaluate (`transformwatcher.hpp:33-36`). Nothing else in Quickshell uses it.
- It connects 8 signals per item on the path (`:77-85`). A re-parent rebuilds the path but does not emit `transformChanged` (`:84`, `:124-128`), and setting `a`, `b` or `commonParent`
  emits no change signal (`:139-183`).

Verdict: **STRIP**. A layout engine that owns all geometry can offer `element:rect_in(other)` and an `on_layout` callback.

---

## 10. ColorQuantizer

Median cut over an image file on the thread pool, giving 2^depth average colours (`colorquantizer.cpp:42-136`). Properties: source, depth, imageRect, rescaleSize, colors.
- **Cancelling blocks the UI thread.** `cancelAsync` calls `QThreadPool::globalInstance()->waitForDone()` (`:268-272`), which waits for *all* pool work, including desktop entry
  scans. It runs whenever a property changes while a job is active (`:246-247`) and in the destructor (`:195`).
- **The cancel flag has no effect once a job starts.** `run()` calls `quantizeImage()` with the default argument, a fresh `false`, instead of its own flag (`:35`, `:181-183`), and
  the recursive calls do the same (`:81`, `:132-133`). So the wait lasts the full job.
- Memory: one 16-byte QColor per opaque pixel in an unreserved list (`:69-77`), then copies for each half (`:128-129`). With the default `rescaleSize` of 0 (no scaling) a 3840x2160 image needs
  about 133 MB for the first list and as much again for the two halves (computed).
- Sums are 32-bit ints (`:98-108`), which overflow above about 8.4 million bright pixels at depth 0, the default depth.

Verdict: **LATER**, and as a small off-thread function that always downsamples. External tools such as matugen already cover theming.

---

## 11. Internal helpers

- `util.hpp`: macros and templates for Qt member and signal boilerplate, string literals, guarded emitters. `DROP_EMIT_SET` has its test inverted (`util.hpp:54-60`) and `DECLARE_MEMBER_SETONLY` is cut off
  mid-token (`:117`). Neither is used. **STRIP**.
- `stacklist.hpp`: small-buffer vector, used only by the dmabuf code (`src/wayland/buffer/dmabuf.hpp:185-191`, `manager.hpp:62-72`). `operator+` returns a reference to a temporary
  (`stacklist.hpp:102-104`). **STRIP**, use a standard container.
- `common.hpp`: `LAUNCH_TIME`, and `INITIAL_ENVIRONMENT`, the environment before config pragmas changed it (set at `src/launch/launch.cpp:176`, used for child processes at
  `src/io/processcore.cpp:17`, commit 2773e54). **KEEP** the environment idea: apps launched from the shell must not inherit variables the shell set for itself.
- Tests: transformwatcher, ringbuf, scriptmodel, stacklist and objectmodel are covered (`test/CMakeLists.txt`). There are **no tests** for desktop entries, icons, the clock, popup
  positioning, regions or menus, which is where most of the bugs above are.

---

## 12. Verdict summary

| Component | Verdict | One line |
|---|---|---|
| DesktopEntries | CHANGE | Lazy, off-thread, fuller spec support, one batched event |
| DesktopEntryMonitor | CHANGE | Watch only applications dirs, re-read only what changed |
| ObjectModel | STRIP | Bridge. Use plain Lua lists plus one change event |
| ScriptModel | STRIP type, KEEP idea | Keyed diff built into the list element |
| IconImageProvider | CHANGE | Own lookup, decode at target size, free CPU copy after upload |
| QsImageHandle providers | CHANGE | Image objects instead of URLs |
| IconProvider | STRIP | Only feeds QMenu |
| PopupAnchor | CHANGE | xdg_positioner only, follows elements automatically |
| Generic PopupPositioner | STRIP | X11 only |
| PlatformMenu, QsMenuAnchor | STRIP | Needs Qt Widgets |
| QsMenu | CHANGE | Small menu data model drawn by the toolkit |
| QuickshellScreenInfo | CHANGE | wl_output directly, keyed by name |
| Region | CHANGE | Derived from the element tree, rects only for input |
| TransformWatcher | STRIP | Works around QML |
| SystemClock | CHANGE | One wall-clock timerfd, minute default, idle when hidden |
| ElapsedTimer | STRIP | One function |
| EasingCurve | CHANGE | Pure function |
| ColorQuantizer | LATER | Optional |
| util, stacklist | STRIP | Qt boilerplate |
| common | KEEP | Original environment for child processes |

## 13. Not verified
- No runtime measurements. The five-copies list is from reading Qt's code; buffer sharing between copies was not checked at runtime.
- That a QML binding re-runs per `valuesChanged` is standard QML behaviour, not observed here.
- Only Seaside was checked for `reactive` support. Other compositors were not.
- Qt sources are from the `dev` branch, not the exact 6.12.1 release.
