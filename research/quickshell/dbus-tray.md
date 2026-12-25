# dbus-tray: D-Bus property layer, object manager, dbusmenu, system tray

Source: Quickshell 9b0f339. Paths are relative to the Quickshell root. Short names used below:
`props` = src/dbus/properties, `menu` = src/dbus/dbusmenu/dbusmenu, `item`/`host`/`watcher` =
src/services/status_notifier/*.

All files in src/dbus and src/services/status_notifier were read in full. To judge the workarounds I also read
the parts of core/ they depend on (model, qsmenu, platformmenu, imageprovider, iconimageprovider),
wayland/activation, and the D-Bus parts of MPRIS, notifications, UPower, Bluetooth and NetworkManager.
For "who needs this workaround" I compared against current upstream sources of Qt, KDE Plasma, Waybar, Chromium,
libayatana-appindicator and libdbusmenu 16.04, and Quickshell's public issue tracker (links in section 8).

Evidence labels: no label = read in the code. "(reported)" = an issue on the tracker, not reproduced by me.
"(inferred)" = my conclusion from reading, not run. Nothing was built or run.

---

## 1. What it does

### 1.1 Property layer (`props`)
Internal C++ only; no QML surface.
- `DBusBindableProperty<T, ..., Name, required>` ties one remote property to one Qt bindable field, with an
  optional "updated" callback (props.hpp:150-226). It finds its owner by `offsetof` arithmetic (props.hpp:219-222).
- `DBusDataTransform<T>` converts wire type to a C++ type, e.g. status string to enum (props.hpp:110-114). One-way
  transforms are allowed; the missing direction returns an error at run time (props.hpp:188-216).
- `DBusPropertyGroup` = all tracked properties of one interface on one object. Operations: `updateAllViaGetAll`,
  `updateAllDirect` (one Get per property; no caller in the tree), `requestPropertyUpdate`, `pushPropertyUpdate`,
  `updatePropertySet` (feed values obtained elsewhere) (props.hpp:228-266).
- `asyncReadProperty` = one-off Get (props.cpp:72-113). Used by the tray host and to read NM `DeviceType`.
- `tryLaunchService` = `StartServiceByName` (bus.cpp:23-59). Used by UPower and PowerProfiles only.
- External interface: `org.freedesktop.DBus.Properties` Get/Set/GetAll/PropertiesChanged.

### 1.2 Object manager (objectmanager.cpp)
Client of `org.freedesktop.DBus.ObjectManager`. Emits `interfacesAdded` for the initial snapshot and for live signals,
and `interfacesRemoved`. Only user: BlueZ (src/bluetooth/bluez.cpp:45-64).

### 1.3 dbusmenu client (`menu`), QML module `Quickshell.DBusMenu`
External interface: `com.canonical.dbusmenu`.
- `DBusMenuHandle`: refcounted, lazy handle to (service, path).
- `DBusMenuItem` (a `QsMenuEntry`): `isSeparator, enabled, text, icon, buttonType, checkState, hasChildren`,
  signal `triggered()` which the *user* emits to click, `updateLayout()`, `menuHandle`, `display()`.
- Not exposed: `shortcut`, `disposition`, access keys, `x-*` vendor properties, `TextDirection`, `Status`, `Version`,
  `ItemActivationRequested`. `EventGroup` is commented out of the XML and `AboutToShowGroup` is unused.

### 1.4 Tray, QML module `Quickshell.Services.SystemTray`
- `SystemTray.items`: sorted `ObjectModel<SystemTrayItem>`.
- `SystemTrayItem`: `id, title, status, category, icon, tooltipTitle, tooltipDescription, hasMenu, menu, onlyMenu`;
  `activate()`, `secondaryActivate()`, `scroll(delta, horizontal)`, `display(window, x, y)` (item.hpp:103-136).
- Not exposed: overlay/attention icons separately, `WindowId`, `AttentionMovieName` (bound but never read,
  item.hpp:198,229), `ContextMenu` (in the XML, never called), PID, `XAyatanaLabel`, `XAyatanaOrderingIndex`.
- External interfaces: `org.kde.StatusNotifierItem`, `org.kde.StatusNotifierWatcher` (both as owner and as client).

---

## 2. How it works

### 2.1 Property fetch, cache, invalidation
1. `setInterface` creates a second proxy for `org.freedesktop.DBus.Properties` and subscribes to `PropertiesChanged`
   (props.cpp:119-142). Then callers issue GetAll. Subscribe-before-fetch is the right order.
2. GetAll reply: known names are stored, unknown names ignored, missing *required* names logged (props.cpp:193-215).
3. `PropertiesChanged`: filtered by interface name; changed values stored; each *invalidated* name triggers one Get
   (props.cpp:312-335).
4. The cache is the bindable itself. There is no second copy of the variant. Untracked properties are dropped.
5. `exists()` becomes true once any value arrives (props.cpp:221), even if decoding then fails. MPRIS uses it for
   "volumeSupported" (src/services/mpris/player.cpp:246), the tray to decide whether to refetch IconThemePath.
6. Decoding is strict: the signature must match exactly, otherwise the old value stays and a warning is logged
   (props.cpp:47-67, 223-227).
7. Writes: callers set the local value first, then send Set (e.g. src/network/nm/backend.cpp:234-238). If Set fails
   there is only a log line (props.cpp:286-294), so **the UI keeps showing a value the service rejected**.
8. No retry, no coalescing, no timeout choice (libdbus default applies), no "stale" state, no owner-change handling.
   A service restart is each caller's problem: NetworkManager, MPRIS and the tray watch for it; UPower,
   PowerProfiles and BlueZ do not.

### 2.2 Object manager
`setInterface` connects both signals then calls GetManagedObjects (objectmanager.cpp:43-58). If the service is not running at
that moment it returns false and drops the proxy (objectmanager.cpp:35-41); nothing watches for the service to appear. BlueZ
started later is therefore never seen (bluez.cpp:61-64; reported as #1201). No handling for owner loss.

### 2.3 Tray startup and registration
1. First reference to `SystemTray` creates the host singleton, which creates the watcher singleton (host.cpp:25-26).
   Neither is ever destroyed, so removing the tray from the config does not stop it.
2. Watcher exports `/StatusNotifierWatcher` *before* requesting the name (watcher.cpp:32-49), so no caller can reach a
   name with no object. Correct order; keep it.
3. Host requests `org.kde.StatusNotifierHost-<pid>-<launch ms>` (host.cpp:36-40), then talks to the watcher over D-Bus even
   when it is its own. That gives one code path for "our watcher" and "someone else's".
4. Host subscribes to item signals, registers itself, then reads `RegisteredStatusNotifierItems` (host.cpp:65-120).
   Duplicates are ignored (host.cpp:148-152).
5. Each item: 6 SNI signals + PropertiesChanged, then GetAll. It becomes visible in `SystemTray.items` only after
   GetAll succeeds (item.cpp:325-342).

### 2.4 When another watcher already owns the name
- `RequestName` is sent with Qt's defaults, do-not-queue and do-not-allow-replacement. It fails, this is logged at debug
  level only, and the watcher waits for the name to be released (watcher.cpp:54-68).
- The host still works: it registers with the foreign watcher and lists its items. So Quickshell coexists with
  kded, Waybar and so on.
- When the owner exits: all items are deleted and signalled as removed (host.cpp:134-145), our watcher takes the name
  (watcher.cpp:70-75), its list starts empty, and items return only if the *apps* re-register. Chromium does
  (OnNameOwnerChangedReceived). Qt watches for registration. The tray visibly empties and refills.
- Several bars started together race to take the name; losers go back to waiting. Fine.
- If an item fails to load while we are not the watcher, the log blames the other host (item.cpp:336-340). Commit
  36d1dbe says the author had "debugged broken tray items that just end up being a bad host far too many times".
- **Bug:** the host reacts only to `serviceRegistered`/`serviceUnregistered` (host.cpp:48-60). When a restarted kded6 was
  queued for the name, ownership passes directly from old to new, and Qt emits only `serviceOwnerChanged`
  (confirmed in Qt's qdbusservicewatcher.cpp). The host never re-registers and items go stale or duplicate
  (PR #1554, open).

### 2.5 Menu lifecycle
1. Nothing is fetched until a menu is opened. `refHandle` 0 to 1 creates the client; back to 0 destroys the whole tree
   (menu.cpp:517-564). Good memory behaviour.
2. Open: `AboutToShow(0)` -> wait for reply -> `GetLayout(0, -1, [])` -> build the tree -> `menuChanged`. The
   `needUpdate` answer is ignored and errors are ignored: "showing anyway" (menu.cpp:315-332).
3. The full tree is fetched and instantiated at once, all submenus included, because children inherit `mShowChildren`
   (menu.cpp:364-366).
4. `LayoutUpdated(parent)` -> immediate full-depth GetLayout of that subtree. No debounce; revision ignored
   (menu.cpp:462-465).
5. `opened`/`closed`/`clicked` are sent as `Event` with data int 0 and a seconds-since-epoch timestamp
   (menu.cpp:439-458).

---

## 3. Workarounds list: which app or toolkit each is for

### 3.1 Present in Quickshell

| # | Workaround | Where | Who needs it | Source of attribution |
|---|---|---|---|---|
| 1 | Registration argument may be a path only: prefix it with the caller's unique name | watcher.cpp:155-160 | libappindicator / libayatana-appindicator, which pass `/org/ayatana/NotificationItem/<id>` | code comment is generic; confirmed in app-indicator.c |
| 2 | Registration argument may be a name only: append `/StatusNotifierItem` | watcher.cpp:164-166 | Qt (sends its unique name), Chromium | confirmed in qdbusmenuconnection.cpp, status_icon_linux_dbus.cc |
| 3 | Argument may be `name/path` combined: accepted as is | watcher.cpp:160-162 | Electron >= 43.4.1 | Waybar's watcher comment |
| 4 | Foreign watcher may list items without a path | item.cpp:53-56 | "spec is unclear"; other watchers | code comment |
| 5 | `IsStatusNotifierHostRegistered` always true | watcher.cpp:103-106 | Chromium/Electron wait or use a fallback icon until it is true. KDE's watcher also hardcodes true | confirmed in both |
| 6 | `/NO_DBUSMENU` means "no menu" | item.cpp:111-116 | KDE KStatusNotifierItem apps with the menu disabled | code comment, commit 39e14d3, Plasma source |
| 7 | Root menu item always counts as having children | menu.cpp:98 | **Blueman** omits it; crashed the platform menu | commit 08966f9, issue #5 |
| 8 | Empty property map with nothing removed = "do nothing" | menu.cpp:105-110 | "Some programs"; unnamed | code comment |
| 9 | AboutToShow failing does not stop the menu | menu.cpp:321-326 | apps that do not implement it; unnamed | log text |
| 10 | Re-fetch the layout on each additional open; public `updateLayout()` | menu.cpp:524-526, menu.hpp:58-64 | "bad client isn't updating it"; unnamed | code comment |
| 11 | On NewIcon also re-read IconThemePath, if it was ever present | item.cpp:70-86 | libayatana (theme path changes with the icon) (inferred) | none given |
| 12 | Scale pixmaps down with smooth filtering | item.cpp:180-195 | "some programs think it is a good idea to send 1000x+ images" | commit ce4e697 |
| 13 | NeedsAttention without attention icon: use the normal *pixmap* | item.cpp:172-177 | contributed fix; app unnamed | commit 115d671 |
| 14 | Most properties optional, compliance warnings off | item.hpp:218-232 | "Almost every tray item is missing properties" | commits 56b4ef3, d872ea8 |
| 15 | `Activate`/`SecondaryActivate`/token `UnknownMethod` tolerated | item.cpp:250, 267, 291 | libayatana returns UnknownMethod when the app has no click handler | app-indicator.c |
| 16 | `Communications` category accepted | item.cpp:415 | messengers; missing from the first version | commit fa74449, issue #28 |
| 17 | Image URL gets a changing suffix on each update | item.cpp:108, 313 | Quickshell's own problem: Qt caches images by URL | commit cdaff29 |
| 18 | Items are hidden until GetAll succeeds | item.cpp:325-334 | broken items | code comment |

### 3.2 Missing, and needed (seen in other hosts or on the tracker)

| Quirk | Who | What others do |
|---|---|---|
| Menu path advertised but no working dbusmenu behind it: must call `ContextMenu(x, y)` | **Steam** (Waybar comment), **Wine/Battle.net** (#1096), xembedsniproxy (#1129) | Waybar and Plasma fall back to ContextMenu. Quickshell never calls it, so right-click cannot work |
| `Activate` returns UnknownMethod *on purpose* so the panel shows the menu | libayatana-appindicator apps | Quickshell logs at debug level and does nothing (item.cpp:267-269); the config cannot tell |
| Submenus filled only on `AboutToShow(submenu id)` | Qt apps: Qt's exporter ignores `opened`, uses only AboutToShow | Plasma sends both per submenu. Quickshell sends AboutToShow for the root only (menu.cpp:80, only caller :562) |
| `AboutToShow` ignored, `opened` needed | **Firefox** (Plasma comment) | send both, always |
| Named icon not found, but a good IconPixmap was sent | Spotifast, ZapFast (#1259); PR #777 | fall back name -> pixmap. Quickshell shows the checkerboard |
| IconThemePath is a theme root (`hicolor/32x32/...`), not only a flat directory | KDE and Waybar both comment on this | Quickshell tries only `<path>/<name>` (iconimageprovider.cpp:22,35) |
| IconName is an absolute file path | Qt on Unity/indicator desktops (writes a temp file) | works in Quickshell only because Qt's theme lookup accepts absolute paths (inferred) |
| Non-standard `Status` string | **v2rayN** puts its server name there (#495) | treat unknown as Active. Quickshell keeps the zero default, `Passive`, which configs commonly hide |
| `Get` on IconName fails each time | **Discord** (#862) | log once per item. Only `InvalidArgs` is silenced (props.cpp:251) |
| All apps share one Id | Electron/Chromium: `chrome_status_icon_1` | Waybar and Plasma use the tooltip title; Plasma also reads /proc/PID/cmdline |
| Title empty, tooltip title set | Discord (Plasma comment) | use the tooltip title as title |
| `NewMenu`, `NewIconThemePath` signals | KDE apps; libayatana, Chromium | not subscribed in Quickshell |
| Text label beside the icon | Ayatana apps (`XAyatanaLabel`) | not supported by Quickshell or Waybar |
| Burst of New* signals | general | Plasma and Waybar both wait 10 ms, then do one GetAll |
| Activation token for *menu clicks* | apps with a "Show window" entry | Plasma sends ProvideXdgActivationToken before `clicked`. Quickshell only does so for `activate()` |
| Token for middle click | same | not sent (item.cpp:283-307) |
| Item name could start a service | hostile or odd clients | Waybar sets do-not-autostart on item proxies |

---

## 4. Icons, theme paths, activation tokens

### 4.1 Pixmaps
- Wire type `a(iiay)`: list of (width, height, ARGB32 big-endian). Byte-swapped on little-endian (item types .cpp:21-47).
- **Overallocation:** the swap buffer is `new quint32[data.size()]`, where size is in bytes, so 4x too large
  (dbus_item_types.cpp:24).
- **No validation:** width and height are trusted and never checked against the byte count
  (dbus_item_types.cpp:31-38). A wrong size reads uninitialised or out-of-bounds memory. Any session-bus client can send this.
  Waybar requires `size == 4 * w * h` in 64-bit arithmetic.
- **No size cap:** all sizes of all three pixmap lists stay in memory, uncompressed, as long as the item lives
  (item.hpp:195-197). One 1000x1000 frame is 4 MB. The tooltip's pixmap list is also decoded and kept but never exposed.
- Choice: smallest pixmap that is at least the requested size, else the largest (item.cpp:146-165). The "smaller" test uses
  OR on the two axes, so non-square lists can pick oddly.
- Scaling ignores aspect ratio (item.cpp:181,195,210). Non-square icons are stretched.
- Overlay is painted over the *whole* icon (item.cpp:216-219). Plasma and Waybar draw it half-size in the bottom right.
- Default request size with no size hint is 100x100 (item.cpp:350).
- **Crash:** decoding runs on Qt's image reader thread, which looks up a raw item pointer in an unlocked global map
  (core/imageprovider.cpp:16, 80-82; item.cpp:349-353) while the main thread may be deleting the item
  (host.cpp:168-172). Reported as use-after-free in #874, #882 and #1534.

### 4.2 Names and theme paths
- Name present: URL `image://icon/<name>?path=<IconThemePath>`. Lookup order: theme, then the flat file
  (iconimageprovider.cpp:18-35).
- Name + overlay, or any composited case: goes through `createPixmap`, which calls the theme lookup **without IconThemePath**
  (item.cpp:170, 188, 203). App-private icons with an overlay fail.
- NeedsAttention with only a normal `IconName`: neither branch looks at IconName, so the checkerboard is shown
  (item.cpp:97-108, 168-185). The changelog's "normal icon ignored" fix covers pixmaps only.
- dbusmenu `IconThemePath` is a *list*; it is joined with `:` and then used as one directory (menu.cpp:59-62 with
  iconimageprovider.cpp:22). Any menu with two or more paths fails.
- #1317 says extensionless names under IconThemePath do not load. Qt's source does try known extensions, but only when
  the name contains no dot, so I could not confirm the reported cause.
- dbusmenu `icon-data` is PNG bytes, decoded at full size on each request, with no cap (menu.cpp:498-508).

### 4.3 Activation tokens (new, commit 3c5323b, unreleased)
- `activate()` asks for an xdg-activation token using the last input serial, sends `ProvideXdgActivationToken`, **waits
  for the reply**, then calls `Activate(0, 0)` (item.cpp:226-261). UnknownMethod is tolerated.
- No serial, no window or no protocol: plain Activate.
- An app that never answers the token call delays the click by the full D-Bus timeout. D-Bus keeps message order per
  sender, so both calls can be sent back to back with no wait.
- Relies on Qt private headers (wayland/activation.cpp:5-8). Minnow owns its Wayland client, so this becomes simple.
- Coordinates are always 0, 0.

---

## 5. Cost

Measured by me on this machine: file sizes only (`ls -lL`, December 2026 Arch packages). libQt6DBus 841 kB + libdbus-1
346 kB; libsystemd 1435 kB; GLib route (libgio + libglib + libgobject) 3827 kB. File size is not RAM use. On this machine
libdbus-1 itself links libsystemd, so libsystemd is loaded either way. I did not measure RAM or wakeups.

- **Extra thread.** QtDBus reads the socket on its own thread and posts to the main thread (QDBusConnectionManager is a
  QThread). Each incoming message can wake two threads. One poll loop avoids it.
- **Blocking calls on the UI thread.** Creating a proxy for a well-known name does a synchronous GetNameOwner when the
  name is not cached (Qt: qdbusabstractinterface.cpp:104, qdbusintegrator.cpp:2601-2618). Registering names and `serviceOwner()`
  checks are also synchronous (watcher.cpp:56, 117, 140; host.cpp:40). A stuck bus freezes the bar.
- **Match rules.** One per signal, so 7 per tray item, plus an owner watch for well-known names. One rule on
  (sender, path) covers an item.
- **Round trips.** NewIcon = 2 or 3 separate Gets (item.cpp:70-74), each of which can bump the image index and cause a new decode
  and texture upload. NewStatus is free (value is in the signal).
- **Objects.** Two proxies per interface (its own + Properties), each a QObject. NM multiplies this by every access point.
- **Menus** cost nothing until opened. Keep that.
- **Never stops.** Once touched, the tray watcher, host and all items live until exit.

---

## 6. Verdicts

| Component | Verdict | Reason |
|---|---|---|
| Typed property binding (idea) | KEEP | One declarative table per interface; no duplicate cache; decode straight into fields |
| Property binding (implementation) | CHANGE | Drop offsetof tricks and Qt metatypes; add coalescing, failure rollback, stale state, owner tracking |
| QtDBus / generated XML proxies | STRIP | Extra thread, hidden blocking calls, two objects per interface |
| `updateAllDirect` | STRIP | No callers |
| `tryLaunchService` | CHANGE | Fold into a service-presence helper that also retries and watches (#1590) |
| Object manager | CHANGE | Needed for BlueZ and useful for NM; must survive service absence and restart (#1201) |
| dbusmenu client | CHANGE | Needed. Lazy + refcounted is right; property deltas, submenus, ordering and icon paths are wrong |
| Platform (QMenu) menus, `display()` | STRIP | Needs QApplication/QtWidgets. Ship a menu drawn by Minnow as a documented Lua component |
| Tray watcher | KEEP | Without KDE nobody else provides it. Rewrite with the fixes in section 7 |
| Tray host | KEEP | Same code path for own and foreign watcher |
| Tray item | CHANGE | Resolved icon, automatic fallbacks, ContextMenu, dedup of Electron ids |
| Pixmap handling | CHANGE | Validate, cap, choose one size, downscale once, free the raw bytes, main thread or owned copy |
| Overlay + attention icons | KEEP | Small once icon resolution is one function |
| `AttentionMovieName` | STRIP | Bound but unused in Quickshell. Only a fallback image path in Waybar |
| Activation tokens | KEEP | Extend to middle click and menu clicks |
| Global app menus (dbusmenu for windows) | LATER | Asked for (PR #484). The client is reusable; expose it by (service, path) |
| XEmbed tray icons | STRIP | xembedsniproxy exists; Minnow only needs ContextMenu and real coordinates |
| Tooltip icon, `ItemActivationRequested`, dbusmenu `Status` | LATER | Rarely used (inferred) |

---

## 7. Traps

### Bugs in Quickshell that Minnow must not copy
1. **Partial menu updates wipe state.** `ItemsPropertiesUpdated` carries only changed properties. Quickshell passes an empty
   "removed" list, and its code reads that as "reset everything not mentioned" (menu.cpp:471-476 with the nine
   `removed.isEmpty() ||` tests at :147-233). Checkboxes, icons and submenu arrows vanish until reopened (#1438). The
   spec, libdbusmenu's server and Plasma's client all treat it as a delta. GetLayout *is* a full set. Use two functions.
2. **Watcher removes the wrong items.** Matching is `item.startsWith(service)` with no `/` (watcher.cpp:78-83), so `:1.2`
   leaving also matches `:1.23/...`. Only the last match is announced as removed (watcher.cpp:80, 85-89), so an app
   with two icons leaves one behind. KDE matches `name + "/"` and signals each.
3. **Check-then-watch race.** Owner is checked before the watch is added (watcher.cpp:140-146). A client that exits in between
   stays forever; one user counted 122 dead items after a day (#1190). Add the match first, then check.
4. **Queued name handover** is missed (section 2.4, PR #1554). Treat any NameOwnerChanged as "lost" then "gained".
5. **Sort is not an ordering.** `category < || id >=` can be true both ways round (status_notifier/qml.cpp:32-35), so order depends
   on start order (#1616).
6. **Reorder ignored.** If a menu keeps the same ids in a new order, `childrenChanged` stays false and the old order
   remains (menu.cpp:376-413).
7. **Item moved between submenus.** The global id map is overwritten, then the other parent's cleanup deletes the new
   object while its new parent still lists it (menu.cpp:394-399, 383-387, 423-437). Likely dangling pointer (inferred).
8. Removing `label` clears only the internal text, not the text shown (menu.cpp:147-150).
9. `setInterface(nullptr)` does not clear the stored pointer (props.cpp:119-126), so `isConnected()` stays true on a deleted
   proxy. Bluetooth does exactly this on battery removal (src/bluetooth/device.cpp:279-280).
10. Defaults lie: a missing Category reads as `Hardware` although the docs call `ApplicationStatus` the fallback
    (item.hpp:49-54); a bad Status reads as `Passive` (#495).
11. Malformed struct data can abort the process inside libdbus: notification `image-data` (#1065). Never read a container
    without checking its signature first.
12. A PropertiesChanged subscription made *after* an InterfacesAdded snapshot can miss a change; adapters stuck "off"
    (PR #1372).

### Protocol facts to design around
- Messages from one sender arrive in order. Subscribe, then GetAll, and no change is lost.
- A property absent from a fresh GetAll should go back to its default. Quickshell leaves the old value.
- Any session client can register an item with any size of icon, menu or string. Cap everything. Waybar caps menus at
  1000 entries, icon files at 64 MiB, and rejects invalid names and paths.
- Default D-Bus call timeout is long (25 s in libdbus). Use short ones for clicks and AboutToShow, and show the menu
  without waiting past a deadline.
- Some apps drop their tray icon but keep the connection. If GetAll returns UnknownObject, remove the item.
- An empty tray for a moment after a watcher change is normal. Delay removal briefly to avoid flicker (suggestion).

---

## 8. What a small C++23 D-Bus layer must support

### 8.1 What each service needs

| Need | Tray | MPRIS | Notif. | UPower + PPD | BlueZ | NM |
|---|---|---|---|---|---|---|
| Bus | session | session | session | system | system | system |
| Typed properties, GetAll + changed + invalidated | yes | yes | - | yes | yes | yes |
| Property writes | - | yes | - | PPD | yes | yes |
| Single Get on demand | icons | Position, Metadata | - | - | - | DeviceType |
| "Does this property exist" | theme path | volume, loop, shuffle | - | - | battery | - |
| Own a well-known name, retry when freed | watcher | - | yes | - | - | - |
| Export objects: methods, properties, signals | watcher | - | yes | - | agent (later) | secret agent (later) |
| Deferred replies | - | - | - | - | pairing agent | secret agent |
| Caller's unique name (and PID) | yes | - | useful (#345) | - | - | - |
| Watch one name | yes | - | yes | yes | yes | yes |
| Watch a name *prefix* + ListNames | - | `org.mpris.MediaPlayer2.*` | - | - | - | - |
| ObjectManager client | - | - | - | - | yes | recommended |
| Enumerate by method + Added/Removed signals | watcher list | - | - | yes | - | yes (what Quickshell does) |
| Service activation | never | never | - | yes | optional | - |
| Polkit interactive flag | - | - | - | optional | optional | yes (inferred) |

### 8.2 Wire types that must decode
- Basic: `b y n q i u x t d s o`, variants, `as ao ay`, `a{sv}`.
- Tray: `a(iiay)`, `(sa(iiay)ss)`. Menu: `(ia{sv}av)` recursive, `a(ia{sv})`, `a(ias)`, `aas`.
- Notifications: `(iiibiiay)`. PPD: `aa{sv}`. ObjectManager: `a{oa{sa{sv}}}`.
- NM: `a{sa{sv}}` both ways, plus `aay au aau aa{sv} a(ayuay) a(ayuayu) a{ss}` inside variants
  (src/network/nm/utils.cpp:260-284). Quickshell hand-decodes these because QtDBus leaves them opaque.
- Tolerance: MPRIS `trackid` arrives as `s` or `o`, lengths as different integer types. Allow a per-field "accept any
  integer" / "string or path" mode; reject everything else without aborting.
- Large `ay` must be readable in place, without copying.

### 8.3 Functional requirements
1. One connection per bus, opened on first use, closed when unused. One thread, driven by Minnow's own poll loop.
   No synchronous call in the API at all, including names, owners and connection setup.
2. `call(...)` with a required timeout, cancellation by destroying a handle, result as `std::expected<T, Error>`. Error
   keeps the D-Bus error name, so UnknownMethod can drive fallbacks.
3. Callbacks never run inside the library's dispatch, and may destroy their owner.
4. Subscriptions as RAII handles. Identical match rules shared. Coarse rules on (sender, path) or `path_namespace`, demuxed locally.
5. `Service` presence object: absent / starting / present(unique name). Handles owner change as lost + gained, optional
   activation, retry on return. Every client is built on it, so restart handling is not optional.
6. Property table: static `constexpr` array of {name, signature, decode into field, dirty bit}. After a message, one
   "changed" callback with the set of dirty bits. Unknown names are skipped without allocating.
7. Refresh policy per interface: trust PropertiesChanged; or debounce N ms then GetAll (tray). Requests made while a fetch is
   in flight cause exactly one more fetch.
8. Writes: send, keep `pending`, commit when PropertiesChanged or success arrives, restore on failure, and report the error to Lua.
9. ObjectManager mirror: one `path_namespace` PropertiesChanged match + Added/Removed match *before* GetManagedObjects. One round
   trip, no per-object matches, no snapshot race. NM offers this at `/org/freedesktop`, which libnm uses, and it
   would replace Quickshell's one-GetAll-per-object pattern.
10. Interest-based matches: NM access point updates subscribed only while a config shows the list (filter on `arg0`).
11. Server side: static method/property/signal table, sender access, deferred reply, PropertiesChanged emission,
    export-before-RequestName, name request with "retry when free".
12. Limits: message size used, array lengths, menu depth and count, pending calls. Log once per (peer, problem).
13. Sensitive messages (NM secrets) not logged and wiped; sd-bus has `sd_bus_message_sensitive`.
14. Tests on a private bus with misbehaving fake apps, one per row of section 3.

### 8.4 Which library
- **sd-bus (libsystemd)**: recommended. No extra thread, exposes fd/events/timeout for an external loop, async match and name
  calls, vtables for exported objects, reads arrays in place. It does *not* offer a property cache, ObjectManager client, or
  presence tracking; those are ours. LGPL-2.1+, dynamically linked, compatible with an MIT project. Systems without systemd can use
  elogind's or basu's copy (both provide the sd-bus API).
- **GDBus**: brings GLib/GObject, its own worker thread and per-message GVariant allocation. Larger.
- **libdbus-1**: low level, and aborts on some misuse (#1065).
- **Own wire protocol**: possible but adds auth, marshalling and validation work for little gain.

### 8.5 Seaside already has most of the bottom half
`src/session_bus.{hpp,cpp}` in Seaside (MIT, same author, 95 + 527 lines) is an asynchronous sd-bus adapter with deadlines,
cancellation, a dispatch budget, and callbacks that run only after sd-bus has unwound. It has a 1321-line test and a private
dbus-daemon harness (`tests/unit/test_dbus_daemon.hpp`). It covers requirements 2 and 3 and part of 1 and 12.
Changes needed for Minnow:
- It is tied to `wl_event_loop` from wayland-**server** (session_bus.hpp:14, 53). Minnow is a client; abstract the loop.
- Default limit of 16 pending calls (session_bus.hpp:46) is too low for enumerating NM without ObjectManager.
- Interactive authorization is off for the whole bus (session_bus.cpp:364). Minnow needs it per call.
- No helpers for signals, exports, presence or properties. Callers use raw sd-bus and must remember `refresh_events()`
  (session_bus.hpp:71-72, media_playback.cpp:188-196).
- `media_playback.cpp:66-111` shows the cost of hand decoding: about 45 lines for six properties. That is what the property table
  removes.
- No reconnect after bus loss, by design.

---

## 9. Lua API notes

Confusing or implicit in QML:
- `triggered()` is a *signal the user emits* to click an entry. Agents will write a handler for it instead.
- `menu` is a handle; children need a separate `QsMenuOpener`, whose existence is what opens the menu.
- `display()` silently requires the `UseQApplication` pragma (core/platformmenu.cpp:81-86).
- `onlyMenu` exists, but the user must know to check it, and libayatana's UnknownMethod case is invisible.
- `ObjectModel` indexing `model[3]` is not reactive, `model.values[3]` is (core/model.hpp:26-37).
- `icon` is an opaque URL that must be paired with `sourceSize`, or it decodes at 100x100.
- `checkState` returns Qt's enum; separators have "no meaningful value" for other fields.

Suggested shape (names illustrative):

```lua
local tray = minnow.tray            -- starts on first use, stops when nothing uses it

for _, item in ipairs(tray.items) do end   -- plain array, stable order: category, then name
tray:on("changed", function() end)

item.id          -- string, never nil. Unique per item, not the app-supplied id
item.app_id      -- string or nil. App-supplied; Electron apps often share one
item.name        -- string, never empty: title, else tooltip title, else app id
item.status      -- "passive" | "active" | "attention"; unknown values become "active"
item.icon        -- image, already resolved: attention, name, theme path, pixmap, overlay
item.tooltip     -- { title = string, body = string } or nil
item.has_menu    -- boolean

item:click{ button = "left", anchor = widget }   -- left | middle | right
-- left:   Activate; if unsupported or menu-only, opens the menu
-- right:  dbusmenu; if none is served, ContextMenu at the anchor's position
-- returns nothing; failures go to the log and to item:on("error", fn)
item:scroll{ dx = 0, dy = 1 }

local menu = item:open_menu()       -- subscribes; close() or garbage collection releases it
menu.state                          -- "loading" | "ready" | "failed"
menu.entries                        -- array of:
-- { kind = "item"|"separator"|"submenu", label, enabled, icon,
--   toggle = nil|"check"|"radio", checked = true|false|"mixed" }
entry:activate()
entry:open_submenu()                -- same type as open_menu()
```

Principles:
- One `click` call holds every fallback, so a five-line config behaves correctly with Steam, Wine, Ayatana and Electron.
- Strings for enums, and list the allowed values in the type annotation.
- Document per field: type, whether it can be nil, default when the app omits it, and which event reports a change.
- Expose a generic `minnow.dbus` module later for user scripts (call, watch, properties), using the same typed layer.
- Ship a fake-app test tool so users and agents can try a tray config without the real apps.

---

## 10. Links
- Tray and D-Bus issues: https://github.com/quickshell-mirror/quickshell/issues/N for N = 5, 345, 495, 862, 874, 882, 1065, 1096,
  1129, 1190, 1201, 1259, 1317, 1438, 1534, 1590, 1616; PRs 484, 777, 1372, 1554
- Plasma item source: https://github.com/KDE/plasma-workspace/blob/master/applets/systemtray/statusnotifieritemsource.cpp
- Plasma watcher: https://github.com/KDE/plasma-workspace/blob/master/statusnotifierwatcher/statusnotifierwatcher.cpp
- Plasma menu client: https://github.com/KDE/plasma-workspace/blob/master/libdbusmenuqt/dbusmenuimporter.cpp
- Waybar: https://github.com/Alexays/Waybar/blob/master/src/modules/sni/item.cpp and watcher.cpp
- Chromium: https://github.com/chromium/chromium/blob/main/chrome/browser/ui/views/status_icons/status_icon_linux_dbus.cc
- Ayatana: https://github.com/AyatanaIndicators/libayatana-appindicator/blob/main/src/app-indicator.c
- Qt: https://github.com/qt/qtbase/tree/dev/src/dbus and src/gui/platform/unix/{dbusmenu,dbustray}
- libdbusmenu 16.04 (spec XML, server.c): https://launchpad.net/libdbusmenu/16.04

## 11. Not verified
- No RAM, wakeup or timing measurements. No crash reproduced.
- Issue reports are users' claims; I read the bodies returned by GitHub's search API, truncated, and no comment threads.
- PR #1433 ("fall back to ContextMenu when no dbusmenu is served"): title only.
- The upstream files are development branches fetched 2026-12-24 and may differ from released versions.
- NM's ObjectManager path comes from libnm source (nm-client.c); I did not query a running NetworkManager.
- NM writes needing the interactive polkit flag, and basu/elogind parity with the newest sd-bus calls, are assumptions to check.
