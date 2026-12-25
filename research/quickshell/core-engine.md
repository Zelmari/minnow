# core-engine: how a Quickshell config becomes a running shell, and how reload works

Source: Quickshell commit 9b0f339. Paths are relative to the Quickshell root. "Qt 6.12.1" citations are to the
matching qtdeclarative tag, fetched to `/tmp/claude-1000/s/053150058909/scratchpad/qtsrc-coreengine`. Nothing was built or run: every behaviour
below comes from reading code, and anything that depends on runtime order I did not observe is marked (inferred).
No memory or timing numbers were measured, and none are claimed.

## 0. Summary: product need or QML workaround?

The assigned `src/core` files total 4,671 lines (`wc -l`, headers included).

| Group | Files | Lines | Why it exists |
|---|---|---|---|
| QML/Qt workarounds | scan, scanenv, qsintercept, incubator, boundcomponent, singleton, plugin, toolsupport, enginecontext | 1,738 | QML module lookup, QML loading cost, QML scoping, QML registration, qmlls |
| Reload machinery | rootwrapper, generation, reload, persistentprops | 1,075 | Product need, but about half the difficulty is QObject/engine teardown order |
| Lazy loading | lazyloader | 370 | Need is real (don't build what isn't shown); async half is a QML cost workaround |
| Per-screen instancing | variants | 297 | Product need |
| Delayed destruction | retainable | 325 | Need is real (exit animations); mechanism is a QObject workaround |
| Global API | qmlglobal | 688 | Product need, includes deprecated aliases |
| Small types, docs, root | types, doc.hpp, shell | 178 | types yes; doc.hpp is typegen glue; ShellRoot is optional legacy |

What the product needs from all this is six things:
1. Load a config directory; report errors with file and line.
2. Notice edits and reload without flicker.
3. Keep surfaces and named state across the reload.
4. Create one thing per output, and react to hotplug.
5. Build hidden things only on demand.
6. Keep a removed object's data readable while it animates out.

Everything else in these files serves QML.

## 1. What each component does

### 1.1 Startup path
- `launch()` reads `//@ pragma` lines from the root file up to the first `import` (src/launch/launch.cpp:88-131),
  sets env vars, creates the Qt app, runs plugins (`:306`), starts IPC (`:316`), builds `RootWrapper` (`:319`).
- `RootWrapper` (src/core/rootwrapper.cpp) owns the current `EngineGeneration` and does load and reload in one
  function, `reloadGraph(hard)` (`:57-198`). If the first load fails the process exits with -1 (`:45-47`).
- `EngineGeneration` (src/core/generation.cpp) is one complete config instance: its own `QQmlEngine`, scanner
  result, URL interceptor, network factory, image providers, incubation controller, singleton registry, file watcher
  and extension table (generation.hpp:57-70).
- External interfaces: inotify through `QFileSystemWatcher`; no polling in the normal case (Qt uses a
  `QSocketNotifier` on an inotify fd and falls back to a polling engine only if inotify init fails:
  /tmp/claude-1000/s/053150058909/scratchpad/qtsrc-io/qfilesystemwatcher_inotify.cpp:201-223 and qfilesystemwatcher.cpp:341-347).

### 1.2 Scanner, preprocessor, interceptor (scan, scanenv, qsintercept)
- `QmlScanner` walks from the root file, reads every capitalised `.qml` and `.qml.json` in each reached directory,
  and MD5-hashes it (scan.cpp:25-31, 44-84). It follows `import "dir"`, `import qs.x.y` and `root:` paths (:159-193,
  :252-280).
- It writes synthetic `qmldir` files in memory so singletons and `internal` types work without the user writing one
  (:86-123). Files with `pragma Singleton` are listed as singletons (:160).
- Preprocessor: `//@ if <js>` / `//@ endif`, evaluated by a process-lifetime `QJSEngine` (:201-227, :371-379).
  Available functions: `hasVersion`, `hasQtVersion`, `env`, `isEnvSet` (scanenv.hpp:13-18). Masked lines become
  comments so line numbers stay right (:229).
- `Foo.qml.json` becomes a singleton `Foo` with typed read-only properties (:291-369).
- `QsUrlInterceptor` maps `root:` and `qs:@/qs/...` URLs to config files and blackholes other `qs:` imports
  (qsintercept.cpp:22-70). `QsInterceptNetworkAccessManager` serves the in-memory files (:96-127).

### 1.3 Reload types (reload, persistentprops, singleton, shell)
- `Reloadable`: base for anything that takes state from its predecessor. User-facing property: `reloadableId`.
  Virtual `onReload(old)` runs exactly once per object, with null when nothing matched (reload.hpp:77-80,
  reload.cpp:39-52).
- `Scope` (`ReloadPropagator`): reloads its children in order. `ShellRoot` is a Scope plus `settings`; it has been
  optional since commit c21df95.
- `Singleton`: a Scope registered under its file URL.
- `PersistentProperties`: copies properties declared on it from the old instance. Signals `loaded`, `reloaded`.
- `PostReloadHook`: internal base for things that must not start until the old config is gone. Users: Process,
  IpcHandler, NotificationServer, GlobalShortcut, IdleMonitor, I3IpcListener.

### 1.4 Lazy and per-screen (incubator, lazyloader, variants)
- `LazyLoader`: `item`, `loading`, `active`, `activeAsync`, `component`, `source`.
- `Variants`: `model`, `delegate`, `instances`; each delegate gets `modelData`. This is the documented way to put a bar
  on every screen (`model: Quickshell.screens`).
- `QsIncubationController`: decides when QML may build objects in slices.

### 1.5 The rest
- `BoundComponent`: loads a component and mirrors its own declared properties and `onX` functions onto it, to break
  QML cyclic-dependency errors (boundcomponent.hpp:13-19).
- `Retainable` / `RetainableLock`: ref-count that delays destruction. Used by exactly two types: `Notification`
  (src/services/notifications/notification.hpp:68) and polkit `AuthFlow` (src/services/polkit/flow.hpp:16).
- `Quickshell` singleton (qmlglobal): ids, screens, paths (`shellDir`, `dataDir`, `stateDir`, `cacheDir`), `env`,
  `execDetached`, `iconPath`, `clipboardText`, `reload(hard)`, `watchFiles`, `workingDirectory`, `hasVersion`,
  signals `reloadCompleted`, `reloadFailed`, `lastWindowClosed`.
- `QuickshellTracked`: process-wide list of screen objects (see 2.3, it is what makes reload matching work).
- `toolsupport`: mirrors the config into a runtime dir with synthetic qmldirs and links `.qmlls.ini` to it, so the
  editor language server resolves `qs.` imports. Active only if the user created `.qmlls.ini` (toolsupport.cpp:105-116).
- `types`: `box`, `margins`, `Edges`. `doc.hpp`: empty macros read by an external doc generator.
- `enginecontext.hpp`: dead. The class is declared, never implemented, never used (only hit in `src` is itself).
- `src/ui`: the "Config reloaded / failed" popup with the error text and copy buttons.

## 2. How it works

### 2.1 One full soft reload, step by step

1. **Edit.** inotify event reaches `EngineGeneration::onFileChanged` on the main thread (generation.cpp:238).
   - Path no longer watched (editor replaced the file by rename): remember it in `deletedWatchedFiles` and wait for
     the directory event (:239-240, :256-269). This is the vim case.
   - File is empty: ignore, it is the truncate half of a truncate+write save (:242-245). This is the VS Code case.
   - MD5 unchanged: ignore (:247-250). Added because Nix builds caused random reloads (commit 9a9c605).
   - Otherwise emit `filesChanged`, which calls `reloadGraph(false)` directly. **No debounce.**
2. **Scan.** All reachable files are read and hashed again (rootwrapper.cpp:60-61), and the qmlls mirror is updated (:63).
3. **Early side effects on the old config.** `watchFiles` is reset to true and the working directory is reset
   (:67-72). This is before any error check, so a *failed* reload still changes the running config's directory.
4. **Preprocessor errors** return here with a signal and a log line, but no popup (:74-96).
5. **New generation.** New `QQmlEngine` (generation.cpp:43); the root component is compiled (rootwrapper.cpp:98-104).
6. **Compile errors:** the new generation is thrown away, the old one keeps running and also starts watching files
   only the failed version knew about (:106-145, generation.cpp:220-236). `reloadFailed` fires **twice** (:132, :141).
7. **Create.** The whole new tree is constructed while the old one is still on screen (:147-160). Initial bindings and
   `Component.onCompleted` run now, **before any old state is available**. Windows do not map yet:
   `setVisible` only records intent until `reloadComplete` (src/window/proxywindow.cpp:291-294).
8. **Lock old incubators** so old and new do not fight over the render loop (generation.cpp:145-151).
9. **Reload phase**, root first: `root.onReload(oldRoot)` recursively (:156-158). Windows, persisted properties, socket
   servers and the session lock hand over here. Unmatched windows are created and shown here.
10. **Singletons** are reloaded after the whole root tree (:160).
11. **Leftovers.** `reloadFinished` fires; any `Reloadable` nobody reached gets `reload(nullptr)` (:161-162,
    reload.cpp:28-34).
12. **Old generation teardown** (`destroy()`, generation.cpp:75-132): drop the watcher; `deleteLater` the root; when
    the root's `destroyed` fires, interrupt JS; then on a queued call (after children are destroyed) unregister the
    engine, force a GC, delete the engine, delete the generation. The two-stage order is deliberate: in-flight
    `Loader`s touch the engine in their destructors (:92-94, fixed in 4594680).
13. **Post-reload** in the new generation, triggered by the old generation's `destroyed` (:165, :172-180). Only now do
    processes start, IPC handlers register, shortcuts bind, and the notification server switch over.
14. **Watcher armed** for the new files (rootwrapper.cpp:185, generation.cpp:182-218), **popup shown** (:188-197).
    (Both run in the same call as step 12's `deleteLater`, so before step 13.)

A **hard** reload passes null as the old generation (rootwrapper.cpp:167), so nothing is matched, and step 13 runs
*before* the old generation is destroyed (generation.cpp:167-169, rootwrapper.cpp:169-171). See trap T4.

### 2.2 What survives, and how it is matched

| Thing | Survives? | Matched by | Code |
|---|---|---|---|
| Root object | handover | position (root to root), only if it is a Reloadable | generation.cpp:156 |
| Direct children of ShellRoot / Scope / Singleton | handover | **index in the child list**; `reloadableId` is ignored | reload.cpp:57-71 |
| Reloadables nested in windows or plain objects | handover | `reloadableId`, depth-first, not crossing into another Reloadable's scope | reload.cpp:92-127 |
| `Variants` instances | handover | equal model value; for maps, the old entry with the most equal key/value pairs | variants.cpp:16-72 |
| Singletons | handover | file URL | singleton.cpp:49-53 |
| `LazyLoader` item | handover, and forced synchronous if the old one was loaded | loader's own match | lazyloader.cpp:15-31 |
| Native window (`wl_surface`, role, buffer) | yes, moved | owner's match, and same surface format; layer-shell also needs same namespace | proxywindow.cpp:67-104, :145-156, wlr_layershell.cpp:40-55, wlr_layershell/surface.hpp:29-31 |
| Window contents (items, animations, scroll, focus, text) | **no**, rebuilt | - | proxywindow.cpp:186-188, :242 |
| `PersistentProperties` values | yes, by property name | owner's match | persistentprops.cpp:12-20 |
| Session lock object | yes, manager moved | owner's match | src/wayland/session_lock.cpp:34-43 |
| Session lock surfaces | **meant to, but do not** (T2) | screen pointer | session_lock.cpp:106, :149 |
| Screen objects | yes | process-wide list, same pointer | qmlglobal.cpp:101-144 |
| Notifications | only if `keepOnReload` | server is a process singleton; re-emitted | src/services/notifications/server.cpp:67-94 |
| Service connections (D-Bus, PipeWire, compositor IPC) | yes | C++ process singletons | e.g. server.cpp:62-65 |
| Polkit agent registration | yes | explicit takeover from the previous generation | src/services/polkit/agentimpl.cpp:67-79 |
| Child processes | **no**, SIGKILL then restarted | - | src/io/process.cpp:31-39 |
| Socket server | path re-bound, clients dropped | owner's match | src/io/socket.cpp:123-130, :196-216 |
| Timers, plain QML properties, JS state | no | - | engine is deleted |

Why windows do not flicker when matched: the old tree is detached from the `QQuickWindow` and the new tree is
attached to the same one. The compositor keeps showing the last buffer until the new tree renders.

### 2.3 Non-obvious details worth keeping
- **Screen identity.** `Variants` over screens matches by pointer equality, which works only because
  `QuickshellTracked` outlives generations. It is initialised before anything else so its `screenAdded` handler runs
  first (launch.cpp:302-304, qmlglobal.cpp:91-93). Minnow equivalent: match outputs by connector name (plus
  make/model/serial), never by object.
- **Search order in teardown.** The post-reload step used to walk the tree; it became a signal because `Repeater` does
  not parent its children (commit 0416032). Tree walking is unreliable whenever users can create objects freely.
- **Watch the directory as well as the file** (generation.cpp:187-195). Needed for rename-style saves.
- **Watch files from a failed load** (commit 4472b27), otherwise fixing a newly added broken file does nothing.
- **Load the root through a wrapper.** An `Item` root is put in a floating window (rootwrapper.cpp:149-156), so a
  one-file experiment just works.
- **Reuse is refused when format differs.** Changing a window between opaque and translucent recreates it
  (proxywindow.cpp:126-156). Same limit will apply to any EGL/Vulkan surface.
- **`BoundComponent` and `LazyLoader` use incubators whose callback can fire while the incubator is still in use.**
  LazyLoader was fixed to `deleteLater` (lazyloader.cpp:182-184, commit 2c0e46c); BoundComponent still deletes
  directly (boundcomponent.cpp:127).

### 2.4 Lazy loading in detail
- The controller builds objects in slices. With windows tracked it follows the render loop, one third of a primary-screen
  frame per slice (incubator.cpp:129-135); with none it runs 10 ms slices from a timer (:104-116). It needs private Qt
  headers (:3) and replaced an earlier version that caused use-after-free crashes (commits e9a574d, bcc3d42).
- `Variants` inside a `LazyLoader` still blocks (lazyloader.hpp:79-84). Reading `.item` while loading also blocks (:93).
- During reload, loaders whose old item existed are forced synchronous, so one slow panel delays the entire swap.
- With Lua, building a tree of plain tables does not need slicing. What remains useful is *not building at all* until
  first shown, and freeing after hide.

### 2.5 Threads and timers
Everything here runs on the main thread. Qt adds a QML type-loader thread. Timers exist only while incubating, plus one
`singleShot(0)` per late-created Reloadable (reload.cpp:18). Idle cost of this subsystem is zero wakeups.

## 3. Cost

- **A full QML engine per generation, and two alive during reload.** Old and new trees coexist from step 5 to step 12.
- **The popup is a third engine.** `ReloadPopup` builds its own `EngineGeneration`, engine, window and controls on every
  reload (src/ui/reload_popup.cpp:15-33).
- **The reload churn fragments the heap badly enough that Quickshell ships jemalloc by default.** The commit says the
  engine and the reloader "cause large amounts of heap fragmentation that stacks up over time, leading to a perceived
  memory leak" (commit a8506ed; BUILD.md:82-85; CMakeLists.txt:52-54).
- **The QML disk cache is disabled as a side effect of the `qs:` scheme.** launch.cpp:233-242 has the cache setup
  commented out because "the qml engine currently refuses to cache non file (qsintercept) paths". So configs are
  re-parsed and recompiled on every launch and every reload. A design choice made for import syntax costs startup time.
- **Local files are read through Qt's network stack.** Non-synchronous URL schemes go through `QNetworkAccessManager`
  (Qt 6.12.1 qqmltypeloader.cpp:304-341). Each QML file is therefore read twice: once by the scanner, once by the loader.
- **The scanner reads whole directories**, used or not (scan.cpp:61-83).
- **A second JS engine stays resident** for the preprocessor, even if no file uses `//@ if`: it is created on the first
  scanned file (scan.cpp:148, :371-379).
- **Layer-shell windows are built twice on first load.** `WlrLayershell::retrieveWindow` always returns a window and
  creates its platform window (wlr_layershell.cpp:54, surface.cpp:103-126). `ensureQWindow` then compares formats,
  finds a mismatch (it sets `ResetNotification` and 8-bit RGB, which Qt's default does not: proxywindow.cpp:129-140 vs
  Qt 6.12.1 qsgdefaultcontext.cpp:183-208), deletes it and builds another (:145-157). Read from code, not profiled.

## 4. Verdicts

| Component | Verdict | Reason and shape for Minnow |
|---|---|---|
| Config loading (rootwrapper) | **CHANGE** | Keep "bad edit never kills the shell". Also survive a bad *first* load: show the error and keep watching instead of exiting. |
| Generation concept | **CHANGE** | Keep one isolated VM per load; closing a Lua state frees all of it at once. Native objects live outside the VM and are referenced by handle. |
| Reload matching (`Reloadable`, `reloadableId`) | **CHANGE** | One rule everywhere: match by kind + explicit or derived string key + output name. No positional matching. |
| Post-reload phase | **CHANGE** | Keep the idea, generalise it: evaluate the config into a plan, then commit. Nothing maps, spawns or registers during evaluation. |
| PersistentProperties | **CHANGE** | Native key/value store, readable *before* the config runs. Plain data only. Optional save to disk. |
| Singleton | **STRIP** | `require()` already returns one shared table per VM. |
| Scope / ShellRoot | **STRIP** | Exist to carry positional matching. ShellRoot is already optional. |
| QmlScanner + synthetic qmldir | **STRIP** | A Lua module loader knows exactly which files it opened; watch those. |
| `//@ if` preprocessor | **STRIP** | Lua can branch at runtime: `if minnow.has("feature")`. |
| `.qml.json` singletons | **STRIP** | `minnow.json.load(path)`; no colour guessing. |
| URL interceptor + network factory | **STRIP** | Only needed for `qs:`/`root:` URLs, and costs the disk cache. |
| Incubator / controller | **STRIP** | Exists because QML object creation is slow. |
| LazyLoader | **CHANGE** | One concept: a function that builds on first show, with `unload_after`. No async mode, no four overlapping properties. |
| Variants | **CHANGE** | Keep as `minnow.per_output(fn)` and a general keyed `each`. Keys required for tables. |
| BoundComponent | **STRIP** | A Lua function with a props table does this. |
| Retainable / RetainableLock | **STRIP** | Handle keeps last values with `closed = true`; Lua holds the reference as long as it needs it. |
| QsEnginePlugin | **CHANGE** | Static module table, initialised on first `require`. `constructGeneration` and `onReload` hooks have no implementers today. |
| toolsupport (qmlls) | **CHANGE** | Need is central to Minnow's AI goal, mechanism is not: ship LuaLS `---@meta` stubs and write a `.luarc.json`. |
| `Quickshell` global | **CHANGE** | Split by topic (`minnow.paths`, `minnow.outputs`, `minnow.spawn`); drop deprecated aliases. |
| types (box, margins, edges) | **KEEP** | As plain Lua tables with one accepted spelling each. |
| doc.hpp | **STRIP** | Generate docs and stubs from one API description file, not from C++ macros. |
| enginecontext.hpp | **STRIP** | Dead code. |
| Reload popup | **CHANGE** | Keep on failure only, drawn by the core renderer without a second VM. Success: log line. |
| Partial reload (one module) | **LATER** | Requested upstream ([#1363](https://github.com/quickshell-mirror/quickshell/issues/1363)); only worth it if full reload proves slow. |

## 5. Traps

**T1. A reload can unlock the screen.** The new `WlSessionLock` takes the old, locked manager and then applies its own
`locked` value. If the user locked imperatively (`lock.locked = true`, the documented example,
session_lock.hpp:44-46), the fresh object's target is false, so `realizeLockTarget` calls `unlock()`
(session_lock.cpp:34-61, :160-161, :173-184). If the lock is not matched instead, the old lock object is destroyed and
the session stays locked with no surfaces (:25-32). Any file change while locked can trigger this: `git pull`, a theme
generator, a Nix rebuild. Even with persisted state it depends on the `PersistentProperties` being *earlier* in the tree
than the lock. Minnow: never auto-reload while locked, and keep lock state in the native side.

**T2. Lock surfaces are not reused, and the replacement is a protocol error on wlroots.** `updateSurfaces(false)` builds all
new surfaces without the old ones (session_lock.cpp:149), so the later call that passes `old` finds nothing to create
(:158). The new surface then calls `get_lock_surface` while the old one still exists. The protocol calls that a
`duplicate_output` error, and wlroots 0.20.2 posts it (types/wlr_session_lock_v1.c:250-257), which disconnects the client
(inferred, not run). An upstream report describes handover working on Hyprland
([#1402](https://github.com/quickshell-mirror/quickshell/issues/1402)), so compositors differ here. Seaside is
wlroots-based and would take the strict path.

**T3. The reload popup breaks IPC while it is visible.** `currentGeneration()` returns null unless exactly one
generation exists (generation.cpp:331-335), and the popup is a second one (reload_popup.cpp:16). Every
`qs ipc call` then answers `NoCurrentGeneration` (src/io/ipccomm.cpp:137-180). Popup time is 1.55 s on success and
5.25 s on failure (ReloadPopup.qml:26-40), and **hovering it pins it open until closed** (:126-133). Keybinds that call
IPC die for that whole time. Upstream issue [#950](https://github.com/quickshell-mirror/quickshell/issues/950) reports
a crash with the same cause. `greetd` dereferences the same null pointer (src/services/greetd/connection.cpp:201).

**T4. Overlap on hard or unmatched reload.** With no match, new things start before old things stop:
- `SocketServer`: the new one removes and re-binds the path, then the old one's destructor deletes that path, leaving
  the new server unreachable (socket.cpp:121, :182, :211-215).
- Hard reload starts new processes and IPC before the old generation is gone (generation.cpp:167-169).
- Unmatched panels map in step 9, old ones are destroyed later. Both hold an exclusive zone for a moment or the zone drops
  and returns, so tiled windows shift (inferred; depends on the compositor).

**T5. Positional matching gives windows to the wrong owner.** Insert a panel above another in `ShellRoot` and each new
panel takes its neighbour's surface (reload.cpp:60-66). Same type means it is silently reconfigured; different type means
recreated.

**T6. Non-Reloadable children of a Scope are never matched.** The branch meant for them passes the failed cast result
(null) instead of the child (reload.cpp:61, :68), so nested windows there always get `reload(nullptr)` and flicker.

**T7. Late objects lose state.** Singletons first used after load, async loader contents and anything created from a
handler get no predecessor (reload.cpp:13-19). Whether state survives depends on evaluation timing.

**T8. Persisted values beat your edits.** Change `property int size: 30` to `40` inside `PersistentProperties`, save, and it
stays 30, because every old value is copied over (persistentprops.cpp:13-20). Values arrive after `onCompleted`, so the
default state is evaluated first.

**T9. `Variants` matching is greedy and has an index bug.** The first new entry takes its best match even if a later one
fits better, and the index is not advanced for non-map values, so mixed lists can take the wrong instance
(variants.cpp:27-51). Lists changed during creation do not reload (variants.hpp:40-41, documented as a known bug).

**T10. Edits that do not reload.**
- Imported `.js` files are never watched: a directory check added in July 2025 returns before the `.js` branch
  (scan.cpp:270-279, commit 1af08c0).
- Files referenced from a hand-written `qmldir` are not watched
  ([#904](https://github.com/quickshell-mirror/quickshell/issues/904)).
- Writes between the scan and arming the new watcher are missed (scan at rootwrapper.cpp:61, watcher at :185). With no
  debounce, a multi-file save such as `git checkout` reloads on the first file and can miss the rest (inferred).

**T11. Killing only the direct child leaks grandchildren.** Reload SIGKILLs each process (process.cpp:37), so
`sh -c "a | b"` leaves `a` and `b` running (inferred). Use a process group or cgroup, SIGTERM first.

**T12. LazyLoader state bugs.** Setting `activeAsync = false` during loading does nothing (lazyloader.cpp:76-77, :91-95). A
failed load leaves a dangling incubator pointer that the next `item` read uses (:190-200, :33-35).

**T13. Teardown order is the main crash source.** Upstream crash reports in this area include
[#956](https://github.com/quickshell-mirror/quickshell/issues/956) (freed extension used by late objects) and
[#1011](https://github.com/quickshell-mirror/quickshell/issues/1011) (null watcher during reload). Root causes there are
the reporters' analyses; later commits (2d3b3e9, 92cb890) touch both paths. `launch()` also deletes the app before the
root wrapper is destroyed (launch.cpp:319-326).

**T14. No reload tests.** `src/core/test` covers objectmodel, ringbuf, scriptmodel, stacklist and transformwatcher; one
header there is empty. Only window handover is tested (src/window/test/popupwindow.cpp:27-60). Scanner, generation
swap, Variants, LazyLoader and PersistentProperties have none.

## 6. Reload design for Minnow

1. **Evaluate, then commit.** Run the new config in a new Lua state. API calls record a plan (surfaces, processes,
   IPC targets, shortcuts, timers). Any error discards the state; the old config never notices.
2. **Diff the plan by key.** Key = kind + user `id` (or a stable derived name) + output name. Matched: move the native
   surface and update properties. Unmatched old: destroy. Unmatched new: create. Report duplicate keys as an error with
   both source lines.
3. **Swap once.** Point the IPC router and event dispatch at the new state in one step, then close the old state.
   Native objects never hold Lua pointers directly; they hold (generation, callback id), and calls for a dead generation
   are dropped. That removes the class of bugs in T13.
4. **State store.** `local s = minnow.state("launcher", { open = false })` returns saved values immediately. Only nil,
   booleans, numbers, strings and plain tables. Changing a default applies when the user never set the value.
5. **Watching.** Watch directories of files the loader opened (plus files opted in as data). Arm before reading.
   React to close-write and moved-to, wait for a short quiet period, compare hashes, then reload. An idle inotify fd costs
   no wakeups.
6. **Never while locked.** Queue the reload until unlock.
7. **Processes declare reload policy**: `on_reload = "keep" | "restart"`, default restart, always killed as a group.
8. **First-load failure** shows an error surface and keeps watching.
9. **Bytecode cache** is optional and simple, because files are plain paths.

## 7. Lua API notes

- **Implicit rules an AI cannot see.** Whether `reloadableId` matters depends on the parent type: ignored directly
  under `Scope`, required inside a window (reload.cpp:57-71 vs :92-98). Minnow should have one rule and warn at load time
  when a surface has no stable key.
- **Overlapping switches.** `loading`, `active`, `activeAsync` and reading `item` all start loading with different
  blocking behaviour. Offer `panel:show()`, `panel:hide()` and `unload_after`.
- **Published examples that do not work.** The `Quickshell.screens` example uses `variants:` (qmlglobal.hpp:112) and so do
  two in `Reloadable` (reload.hpp:34, :94), but the property is now `model` (variants.hpp:51). The `hasQtVersion` example
  calls `hasVersion(6, 10)` (qmlglobal.hpp:264). These examples are what models copy. Minnow should run every doc example in
  CI.
- **Docs and code can disagree by design.** `QSDOC_*` macros override what the docs say about a type (doc.hpp). Generate
  C++ bindings, LuaLS stubs and the reference from one source so they cannot drift.
- **Hidden globals.** `Quickshell` mixes shell control, paths, icons, clipboard and processes, with aliases
  (`configDir`, `shellRoot`, `shellDir`). One name per thing.
- **Quiet failures.** Bad `Variants` models, duplicate values and missing delegates only log. Raise Lua errors with the
  config's file and line.

Sketch:

```lua
local ui, minnow = require("minnow.ui"), require("minnow")
local state = minnow.state("bar", { expanded = false })   -- survives reload, ready immediately

minnow.per_output(function(output)                         -- runs again on hotplug
  return ui.panel {
    id = "bar",                                            -- reload key, combined with output.name
    output = output,
    edge = "top", height = 32,
    child = ui.text { text = output.name },
  }
end)
```

## 8. Not covered
- Rendering, layer-shell, lock, notification, process and IPC internals were read only where they touch reload.
- No runtime check of T2, T4 (exclusive zone), T10 (missed writes) or T11.
- Upstream issues were read through a summariser; I did not reproduce any.
- Qt's QML engine internals beyond the cited files were not read.
