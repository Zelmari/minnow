# Quickshell `src/io` teardown (report: io)

Quickshell commit 9b0f339. Paths are relative to the Quickshell root unless they start with `qt:`, which means
qtbase at tag v6.12.1 (copies in `scratchpad/qtsrc-io/`). `#NNN` is an issue on github.com/quickshell-mirror/quickshell.

How far each claim was checked:
- Plain statements with a citation were read in source.
- "(inferred)" means I followed the code by hand but did not run it. There is no C++ compiler on this machine, so
  nothing in Quickshell was executed.
- The SplitParser results come from a line-by-line Python port of the loop (`scratchpad/iotest/split_port.py`).

Read in full: every file in `src/io` and `src/io/test`, plus `src/ipc/ipc.{hpp,cpp}`, `src/ipc/ipccommand.hpp`,
`src/core/reload.{hpp,cpp}`. Read in part: `src/core/generation.cpp`, `src/launch/command.cpp`, the Qt files.


## 0. Where it polls, blocks the UI thread, or spawns too much

**Polling.** The module has no timers of its own; it is all fd-driven. The problem is what it leaves to users. inotify
does not report value changes in `/proc` or most of `/sys`, so CPU, memory, temperature and backlight widgets need a
QML `Timer` plus `FileView.reload()` or a `Process`. The maintainer's stated policy is to avoid backend polling and keep
refresh triggers in the shell (#655). Each such tick costs far more than the read itself (see 3).

**Blocks the UI thread**

| Where | When | Citation |
|---|---|---|
| `text()` / `data()` with `blockLoading` or `blockAllReads` | whole read on the UI thread, or wait for the worker | `src/io/fileview.cpp:401-414`, `564-584` |
| `setText()` with `blockWrites` | whole write, including fsync for atomic writes | `src/io/fileview.cpp:416-434`; `qt:qsavefile.cpp:397` |
| **A second `setText()` / `writeAdapter()` while one is in flight, even with `blockWrites: false`** | waits for the first writer, possibly inside its fsync | `src/io/fileview.cpp:350-355` (comment says "really shouldn't block") |
| Changing `path` during a write | waits for the writer | `src/io/fileview.cpp:469-470` |
| Load completion | full compare of old and new content, UTF-16/UTF-8 conversion, JSON parse, all on the UI thread | `src/io/fileview.cpp:436-461`, `jsonadapter.cpp:27-58` |
| `Process` start | `$PATH` search, 4 pipes, then vfork, which suspends the thread until the child execs | `qt:qprocess_unix.cpp:717-729`, `738-823` |
| `startDetached()` / `execDetached()` | double fork, then a blocking `read()` and `waitpid()` until the grandchild execs | `qt:qprocess_unix.cpp:1395-1405` |
| IPC function call | runs the JS handler synchronously, then flushes the reply | `src/io/ipccomm.cpp:173-178`, `src/ipc/ipc.hpp:123-128` |

**Extra wakeups and spawns**
- A `Process` with no `stdout` or `stderr` parser still opens the pipe, wakes for every write and buffers it all (5.1).
- `watchChanges` also watches the parent directory, so any create, delete or rename beside the file wakes the shell
  (`src/io/fileview.cpp:508-514`). For a file directly in `~`, `/tmp` or `~/.config` that is constant noise.
- Each `reload()` destroys and recreates the inotify instance (`src/io/fileview.cpp:491-505`).
- `qs ipc call` runs the full `quickshell` binary per keypress (`src/launch/command.cpp:442-465`). It loads the Qt
  libraries just to send one message; the cost is not measured here (inferred).


## 1. What it does

### Process (`process.{hpp,cpp}`, `processcore.{hpp,cpp}`)
Wraps `QProcess`: pipes, vfork/exec, pidfd.
- Properties: `running` (rw), `processId`, `command` (list), `workingDirectory`, `environment` (map; `null` removes),
  `clearEnvironment` (flips `null` to mean "copy from system"), `stdout`, `stderr` (a DataStreamParser),
  `stdinEnabled` (`process.hpp:56-134`).
- Functions: `exec(list | {command, environment, clearEnvironment, workingDirectory})`, `signal(int)`,
  `write(string)`, `startDetached()` (`process.hpp:146-191`).
- Signals: `started()`, `exited(exitCode, exitStatus)` and property changes (`process.hpp:220-231`).
- `Quickshell.execDetached()` is a separate copy of the detached path in `src/core/qmlglobal.cpp:300-331`. It accepts an
  `unbindStdout` field that its docs do not mention (`qmlglobal.hpp:189-209`).

### DataStreamParser, SplitParser, StdioCollector (`datastream.{hpp,cpp}`)
- `SplitParser`: `splitMarker` (default `\n`), `read(string)` per chunk.
- `StdioCollector`: `text`, `data`, `waitForEnd` (default true), `streamFinished()`.
- `DataStream` is the socket-side base with a `parser` property.

### FileView (`fileview.{hpp,cpp}`, `FileView.qml`)
Whole-file reads and writes. Uses `QFile`, `QSaveFile`, `QThreadPool`, `QFileSystemWatcher` (inotify).
- Properties: `path`, `preload` (true), `blockLoading`, `blockAllReads`, `blockWrites`, `atomicWrites` (true),
  `printErrors` (true), `watchChanges` (false), `adapter`, `loaded` (`fileview.hpp:167-241`).
- Functions: `text()`, `data()`, `setText()`, `setData()`, `reload()`, `waitForJob()`, `writeAdapter()`.
- Signals: `loaded`, `loadFailed(err)`, `saved`, `saveFailed(err)`, `fileChanged`, `adapterUpdated`, and hidden
  `textChanged` / `dataChanged`.

### JsonAdapter, JsonObject (`jsonadapter.{hpp,cpp}`)
Maps the QML properties declared on the adapter to keys of a JSON file, both ways, through Qt's meta-object reflection.

### Socket, SocketServer (`socket.{hpp,cpp}`)
Unix stream sockets on `QLocalSocket` / `QLocalServer`.
- `Socket`: `connected` (rw), `path`, `parser`, `write(string)`, `flush()`, `error(code)`.
- `SocketServer`: `active`, `path`, `handler` (a component that must create a `Socket`).
- Optional at build time (`src/io/CMakeLists.txt:12-14`).

### IpcHandler (`ipchandler.*`, `ipc.*`, `ipccomm.*`, transport in `src/ipc/`)
Exposes functions, properties and signals to `qs ipc show | call | prop get | wait | listen`.
- `target` (unique name), `enabled`.
- Types: `string`, `int`, `bool`, `real`, `color`, and `void` returns (`src/io/ipc.cpp:13-23`).
- At most 10 arguments, at most one signal argument (`ipchandler.cpp:30-33`, `167-170`).


## 2. How it works

### Process
- **Start gate.** Nothing starts until the old config is fully destroyed: `Process` is a `PostReloadHook`
  (`process.cpp:41`, `180-183`; `generation.cpp:164-169`). This stops two generations running the same helper.
- **`running` is a request.** Setting true stores `targetRunning`; it is cleared at start (`process.cpp:45-49`, `185`).
  If the process is still dying, the request is honoured in `onFinished` (`process.cpp:287`).
- **Stopping is SIGTERM only**, with no escalation (`process.cpp:48`). `exec()` sends SIGTERM and queues the new command
  (`process.cpp:223-236`), so a child that ignores SIGTERM blocks the new command forever, silently.
- **Reload and destroy use SIGKILL** on the direct child only (`process.cpp:31-39`). No process group is set.
- **Environment.** Each start copies the environment saved at launch, then applies changes (`processcore.cpp:17-34`;
  saved at `src/launch/launch.cpp:176`). Children therefore do not see variables Quickshell sets for itself. `undefined`
  values are skipped, `null` removes.
- **Path prefixes.** `file://` and `root://` (config directory) are stripped from the program name, by editing the stored
  `command` in place with no change signal (`process.cpp:187-194`). Arguments are not touched, and `startDetached()` does
  not do it at all (`process.cpp:238-258`).
- **Exit order**: `streamFinished`, `exited`, `runningChanged`, `processIdChanged` (`process.cpp:274-288`). Qt drains the
  pipes before reporting death (`qt:qprocess.cpp`, `_q_processDied`), so output is complete for the direct child. Output
  from a grandchild that outlives it is lost.
- **Failed start** emits only `runningChanged`. No `exited`, no `streamFinished`, no error to the script
  (`process.cpp:290-299`). The log blames a missing binary, but #723 shows the same text for "Too many open files".

### Stream parsers
- `SplitParser` keeps the unfinished tail in a buffer owned by the Process or Socket, and only rescans the last
  `marker - 1` bytes, so long lines do not cost quadratic time (`datastream.cpp:63-99`).
- The leftover is delivered as a final chunk at process exit (`datastream.cpp:101-103`). Sockets never call
  `streamEnded`, so the last unterminated line is dropped on disconnect (`socket.cpp:60-71`).
- `StdioCollector` keeps the previous `text` until the next run finishes, which avoids flicker in repeated commands.

### FileView
- **Threading.** Each load or save is a heap object that is both `QObject` and `QRunnable`, run on Qt's global pool
  (`fileview.cpp:300-340`). Results come back as a queued call (`fileview.cpp:79-89`). Pool threads expire after 30 s idle
  (`qt:qthreadpool.cpp:599`), so polling faster than that pins a thread and polling slower recreates one.
- **Blocking wait** is a mutex locked on the UI thread and unlocked by the worker (`fileview.cpp:67-82`). Qt documents
  cross-thread unlock as an error; use a semaphore or latch.
- **Reads.** Stat first for a precise error code, then read. If the size is 0, read in 4 KiB steps, because `/proc` files
  report size 0 (`fileview.cpp:152-196`). `/sys` files report 4096 and come back shorter, so the buffer is trimmed
  (`fileview.cpp:166-168`). Non-regular files are refused (`fileview.cpp:124`), which also keeps FIFOs from hanging a worker.
- **Writes.** Creates parent directories (`fileview.cpp:229-239`). Atomic mode is a temp file, fsync, rename
  (`qt:qsavefile.cpp:382-425`). `QSaveFile` follows symlinks, so symlinked dotfiles survive (`qt:qsavefile.cpp:89-101`).
- **Same-content writes are skipped** (`fileview.cpp:587`, `595`). This is what ends the watch, reload, write loop.
- **Watching.** Watches the file and its parent, because inotify cannot watch a missing file and rename-over drops the
  file watch (`fileview.cpp:494-546`). The old watcher must be freed with `deleteLater` and disconnected or late events
  crash the engine (comment at `495-496`; commits 20c3da0, 0224fa9, b1fc3e0; related #1104).
- **QML wrapper.** `FileView.qml` duplicates five properties because C++ cannot control QML binding order. Every `text()`
  call rewrites all of them (`FileView.qml:19-52`).

### JsonAdapter
- Loading parses the file and writes each declared property by name. Saving walks all properties and emits indented JSON
  (`jsonadapter.cpp:99-158`).
- Every property change reconnects notifiers for the whole tree, then emits `adapterUpdated` (`jsonadapter.cpp:60-97`).
  With the documented `onAdapterUpdated: writeAdapter()`, one change means one full serialise and one write. Nothing
  coalesces.
- `var` values are compared before writing, because a fresh `QJSValue` always fires a change (`jsonadapter.cpp:174-179`).

### Sockets
- `connected` is also a request. It is cleared on success and kept on failure, but nothing retries (`socket.cpp:51-96`).
- `SocketServer.onReload` stops the matched old server before starting the new one, because both use the same path
  (`socket.cpp:123-130`, fix for #60). All clients are dropped on every reload.
- Setting `active: false` deletes the socket file (`socket.cpp:211-215`).

### IPC
- **Declaration.** After reload, each handler reflects over methods and properties beyond its base class and keeps those
  whose types are supported (`ipchandler.cpp:229-284`). Unsupported ones are dropped with a log warning.
- **Types come from QML annotations.** An unannotated argument is a `QVariant`, so the function is rejected. An
  unannotated return is also `QVariant`, but it is treated as `void`, so its value is silently discarded
  (`ipchandler.cpp:52-53`).
- **Checking is on the server.** The CLI sends strings; the server checks the count, parses each value, and returns the
  signature on failure so the CLI can print it (`ipccomm.cpp:152-171`, `212-231`). Good error design, worth copying.
- **Registry.** One per config generation. The first handler for a target wins, later duplicates wait
  (`ipchandler.cpp:356-386`).
- **Signals.** All go through one global object; each remote listener filters by target and signal name
  (`ipccomm.cpp:381-412`), so listeners survive reloads.
- **Transport.** `QDataStream` binary over `$XDG_RUNTIME_DIR/quickshell/by-id/<id>/ipc.sock`, one command per connection,
  no version field (`src/ipc/ipc.cpp:35-44`, `69-95`). During a reload two generations exist, `currentGeneration()`
  returns null, and calls fail with "Not ready" (`generation.cpp:331-335`).


## 3. Cost

| Item | Cost | Why |
|---|---|---|
| Running `Process` | 4 fds (3 pipes, pidfd) and their notifiers, kept for its lifetime | `qt:qprocess_unix.cpp:525-551`, `760-778` |
| Unread output | grows until the child exits | 5.1 |
| One poll of a small `/proc` file through FileView | object alloc, pool wake, stat, open, 2+ reads, UTF-16 copy, queued event back, content compare, several signals | `fileview.cpp:104-203`, `436-461`, `602-607` |
| The same poll through `Process(["cat", ...])` | all of the above plus vfork, exec, pipes, reap | 2 |
| Loaded FileView | content kept twice, as UTF-8 and UTF-16 (about 3x file size for ASCII) | `fileview.cpp:200-202`, `hpp:49-63` |
| `watchChanges` | one inotify instance and 2 watches per FileView. Instances are limited per user; #1155 has a reporter counting toward that limit | `qt:qfilesystemwatcher_inotify.cpp:205-222` |
| `StdioCollector` with `waitForEnd: false` | buffer copied on every read (quadratic), and `text` converts to UTF-16 on every access | `datastream.cpp:115-122`, `hpp:115` |
| JsonAdapter change | full reflect, serialise, temp file, fsync, rename, inotify wake, reload, compare | 2 |

A user in #1183 reported about 28 GiB peak RSS in a shell where two FileViews reloaded state files on a ~30 s timer, and
that growth stopped when the churn stopped. The cause was not proven upstream.

Qt's vfork means a spawn does not copy the shell's page tables. #655 claims Process "causes a lot of pages to be copied";
that does not match the Qt 6.12.1 source (`qt:qprocess_unix.cpp:717-729`).


## 4. Verdict

| Component | Verdict | Reason and shape for Minnow |
|---|---|---|
| Process, tracked | **CHANGE** | Needed. Three clear functions, `/dev/null` for unused streams, own process group, SIGTERM then SIGKILL, restart with backoff. `posix_spawn` plus pidfd, as Seaside does for spawning (`seaside/src/session_commands.cpp:134-173`). |
| Detached launch | **KEEP** (one function) | Needed for launchers. Drop the duplicate `startDetached` / `execDetached` pair. |
| `running` as a writable property | **STRIP** | A request that looks like state; the source of most Process confusion. |
| SplitParser | **CHANGE** | Make it an `on_line` option. Fix empty lines, cap line length, add a "latest only" mode for fast producers. |
| StdioCollector | **CHANGE** | Becomes the result of an awaitable `run()`. Cap the size. |
| FileView read/write | **CHANGE** | Plain functions, not an object. Small `/proc` and `/sys` reads run inline without a thread. Writes go to one lazily started worker, in order. |
| `blockLoading`, `blockAllReads`, `blockWrites`, `preload` | **STRIP** | Four flags to work around async-by-default. A small sync read and an awaitable write replace them. The authors say they cannot think of a use for one of them (`fileview.hpp:193`). |
| File watching | **CHANGE** | One shared inotify instance for the process, refcounted directory watches, filter by name, act on close-write and moved-to, debounce. |
| sysfs / PSI / uevent watch | **KEEP as new** | Missing in Quickshell and the main reason users poll. `POLLPRI` for sysfs attributes that support it, uevents for hotplug, PSI triggers for pressure. |
| JsonAdapter / JsonObject | **CHANGE** | Keep the idea as a small "store": defaults table, debounced save, unknown keys preserved, parse errors reported. |
| Socket client | **CHANGE** | Keep. Add raw bytes, automatic reconnect with backoff, a drain callback. |
| SocketServer | **LATER** | IPC covers most uses. Add only if someone needs a custom protocol. |
| IPC to the shell | **CHANGE** | Essential for keybinds. Explicit Lua schema, JSON records, tiny separate client, real exit codes. |
| IPC `color` type, 10-argument cap, single signal argument | **STRIP** | Side effects of Qt's meta-call API. |
| IPC signals (`listen`) | **KEEP** | Lets external scripts wait on the shell without polling. |


## 5. Traps

### Process
1. **Unread stdout and stderr are buffered without limit.** Quickshell calls `closeReadChannel()` before `start()`
   (`process.cpp:211-216`), but `start()` resets the closed flags (`qt:qprocess.cpp`, `QProcessPrivate::start`; the same in
   6.6.0, 6.8.0 and 6.10.0). The pipe stays open, and with no parser the handler returns without reading
   (`process.cpp:301-311`), so Qt's buffer grows until the child exits. The docs say the channel is closed
   (`process.hpp:126-130`). It affects any long-running child that logs to stderr. (Confirmed in both sources, not run.)
2. **stdin is never closed either**, for the same reason (`process.cpp:213`). A child that reads stdin to EOF, such as
   `cat` with no arguments, hangs even with `stdinEnabled: false` (inferred). Minnow: open `/dev/null` explicitly.
3. **Pipelines are orphaned.** Only the direct child is killed. `sh -c "a | b"` or a watch script leaves its children
   behind on every reload until they next write. Use a process group.
4. **Children survive a shell crash.** The relaunch execs in the same PID, so helpers from before the crash run beside
   new ones (#1500). Tie them to the shell with a systemd scope or parent-death signal.
5. **The documented loop can fork-storm.** `onRunningChanged: if (!running) running = true` (`process.hpp:45-52`) with a
   missing binary restarts immediately, forever, with no delay (inferred).
6. `signal()` is `kill(pid)` with no guard for pid 0, which would signal the shell's own group (`process.cpp:313-316`).
   I found no path that reaches it, but use a pidfd.
7. Blocked signals are inherited. If Minnow uses `signalfd`, reset the child's mask and handlers, as Seaside does
   (`seaside/src/session_commands.cpp:146-151`).

### SplitParser
8. **Empty lines are mangled.** After a match the index advances twice (`datastream.cpp:67`, `83`), so a delimiter straight
   after another is skipped. `"a\n\nb\n"` yields `"a"` and `"\nb"` instead of `"a"`, `""`, `"b"` (Python port). The tests
   have no such case (`src/io/test/datastream.cpp:20-43`).
9. Attaching a parser with a multi-byte marker to a non-empty buffer compares the buffer with itself and can report a
   false match (Python port: `"3abc12"` with marker `"123"`).
10. With an empty marker, a UTF-8 character split across reads becomes replacement characters (`datastream.cpp:44-51`,
    inferred). Text-only signals also make binary protocols impossible.

### FileView
11. **A failed atomic commit reports success.** Only a log line; `saved()` fires (`fileview.cpp:287-291`). Reported with
    related bugs in #1634; the fix PR #1585 was closed.
12. **Work started from a handler is lost.** `operationFinished` emits first and clears `liveOperation` after
    (`fileview.cpp:366-376`), so `setText()` inside `onLoaded` or `onLoadFailed` never reports back (#1494). "Create the file
    if missing" hits this.
13. After a failed write, `text()` returns the unwritten data and retrying the same text does nothing (#1634).
14. After creating a new file, `loaded` stays false, because existence is checked before the write (`fileview.cpp:227`,
    `443`; #1634).
15. **A quick A, B, A sequence ends as B.** The second call clears `writeData` while waiting (`fileview.cpp:326-329`, `385`), so
    the third compares against the already-saved A and is skipped (inferred).
16. **`reload()` during a load is ignored** (`fileview.cpp:302`). If an editor truncates then writes, the first read can
    return empty and the second event is dropped (inferred). The config reloader guards against this case
    (`generation.cpp:242-245`); FileView does not.
17. **Use after free.** `~FileView` does not cancel or wait for the worker (`fileview.cpp:294-298`), and the worker passes the
    raw view pointer to `qmlWarning` (`93`, `117`, `207`), touching QML objects off the UI thread (inferred). Completions
    during engine teardown also crash (#1082, #1626).
18. Atomic writes fail on `/sys`, so brightness control needs `atomicWrites: false` (#658).
19. A symlink swapped to a new target (Nix, stow) is not noticed: the watch follows the old target, and the directory
    handler ignores files it still has listed (`fileview.cpp:540-546`, inferred). #84 is the same problem for configs.
20. Paths directly under `/` compute an empty parent (#1491). A missing parent directory is never watched.

### JsonAdapter
21. **Lost updates.** Starting a save while one is in flight first applies the older save's content back onto the
    properties (`fileview.cpp:386` to `460`, `702`). Setting `a=1`, `a=2`, `b=5` in one handler can end with `a=1` on disk
    (inferred).
22. **A typo can erase the user's settings.** Invalid JSON only logs a warning and keeps the defaults
    (`jsonadapter.cpp:34-37`); the next change saves those defaults over the file (inferred).
23. Undeclared keys are dropped on save, and keys come out sorted, because Qt's JSON object sorts them.
24. `list<JsonObject>` cannot create typed elements (FIXME at `jsonadapter.cpp:228`), so new entries lose their fields. It
    also crashes (#103), and a null entry that later becomes an object is dereferenced (`233-243`, inferred).
    `list<real>` saves as null (#187).
25. An empty or deleted file changes nothing: old values stay (`jsonadapter.cpp:28`).

### Sockets
26. **The shell crashes when a peer closes** and the `error` handler sets `connected = false`: the nested disconnect clears
    the pointer that `onSocketError` then uses (`socket.cpp:73-83`, #1342, several deterministic reports).
27. **Every server connection leaks.** Accepted sockets are added to `mSockets` and never removed on disconnect
    (`socket.cpp:235-236`; `onSocketDisconnected` at `60-71` deletes only the inner socket). The docs say it is deleted
    (`socket.hpp:112-113`).
28. If reload cannot match the old server to the new one, the old one's destructor deletes the new socket file
    (`socket.cpp:121`, `196-216`; `qt:qlocalserver_unix.cpp:246-249`, inferred).
29. `enableServer` deletes whatever file is at `path`, socket or not (`socket.cpp:182`). Relative paths are worse: Qt
    listens under `/tmp`, while the delete is relative to the working directory (`qt:qlocalserver_unix.cpp:75-80`).
30. With no parser attached, received data is buffered without limit (`datastream.cpp:37-41`).

### IPC
31. **`qs ipc call` exits 0 on failure.** The callback's return code is discarded because the parameter type is
    `std::function<void(...)>` (`src/ipc/ipc.hpp:207-208`, `ipc.cpp:134-135`). Scripts cannot detect "function not found".
32. Arguments past roughly 100 KB hang (#1264). `onReadyRead` opens two nested transactions and only unwinds one on partial
    data (`src/ipc/ipc.cpp:69-75`).
33. The client waits forever for a reply (`ipc.hpp:196`), so a hung shell hangs every keybind.
34. `listen` can lag one event behind: two signals arriving in one read print only the first until more data comes
    (`ipc.hpp:195-201`, inferred).
35. A CLI argument that starts with `[` and ends with `]` is split as a list by the argument parser (#22).
36. Handlers inside lazily created singletons do not exist until something touches them (#642).
37. Handler lifetime against engine teardown caused a run of crashes (#818, #898, #956, #972, #1248).


## 6. Lua API notes

**What is hard to document in the QML API**
- Writable properties that are requests: `running`, `connected`, `active`. Reading back what you just wrote can give the
  old value.
- `loaded` is both a property and a signal on FileView (`fileview.hpp:241`, `338`).
- `text()` is a function that acts like a property (`fileview.hpp:267-269`).
- Six similar signals: `fileChanged`, `textChanged`, `dataChanged`, `loaded`, `adapterUpdated`, `saved`.
- The `null` meaning in `environment` flips with `clearEnvironment`.
- `execDetached({...})` fails unless some file imports `Quickshell.Io` (#230).
- Shell syntax in `command` is the most common beginner mistake; the docs warn about it three times.
- IPC silently drops return values without a type annotation.

**Suggested shape** (names are placeholders)

```lua
-- Run once and wait. Runs in a coroutine, never blocks the UI.
local r = minnow.run({ "uname", "-r" }, { timeout = 5 })
-- r = { ok = true, code = 0, signal = nil, stdout = "...", stderr = "", error = nil }

-- Long-running helper, stopped with the config that started it.
local p = minnow.spawn({ "playerctl", "--follow", "status" }, {
  on_line   = function(line) end,
  latest    = true,         -- only the newest line per frame, for fast producers
  on_exit   = function(r) end,   -- also called when the program cannot start
  restart   = { on = "failure", delay = 1, max_delay = 60 },
})
p:write("text\n"); p:stop()

-- Start an app that outlives the shell.
minnow.launch({ "foot" })

-- Files
local text, err = minnow.fs.read("/proc/loadavg")     -- small, immediate, size-capped
local ok, err   = minnow.fs.write(path, text)         -- atomic, awaited
local w         = minnow.fs.watch(path, function(event) end)

-- Settings file: defaults, validation, debounced save, unknown keys kept
local cfg = minnow.store("settings.json", { volume_step = 5, theme = "dark" })
cfg.volume_step = 10
cfg:on_change("volume_step", function(v) end)

-- Commands callable from keybinds and scripts
minnow.command("volume.set", {
  doc     = "Set output volume",
  args    = { { "level", "number", min = 0, max = 1.5 } },
  returns = "number",
  run     = function(level) return level end,
})
```

Rules that would help both people and AI agents:
1. A string `command` is an error with a message that shows the list form and the explicit `{ "sh", "-c", ... }` form.
2. Every failure reaches the script the same way: `nil, err`, or `r.ok == false` with `r.error`.
3. Unset streams go to `/dev/null`, except stderr, which goes to the Minnow log with the program name.
4. Lua has no type annotations, so IPC needs the explicit schema above. The same table can generate
   `minnowctl list --json`, shell completion and the reference docs.
5. A Lua error inside a command returns the message and a non-zero exit code.

**Implementation notes**
- One event loop. pidfd for exit, non-blocking pipes, one inotify fd, one worker thread started on first use.
- Backpressure comes free from pipes: when a cap is hit, stop reading and the child blocks. Report truncation.
- Reuse Seaside's IPC conventions: JSON records with ids, and hard limits (`seaside/src/ipc_protocol.hpp:14-16`, 64 KiB
  request, 1 MiB record). One client library could then serve both.
- `seaside/src/live_config.cpp:60-131` already handles inotify directory watches with symlink hops and is MIT, so it can
  be reused directly.
- Coalesce poll timers onto shared ticks and stop them when nothing visible uses the value. Offer built-in CPU, memory,
  temperature and backlight sources so scripts do not each poll.


## 7. Not verified
- No Quickshell code was run. Items marked (inferred) need a test before anyone relies on them.
- No timing or memory was measured for anything in this module.
- I did not read Qt's `QDataStream` or all of `QLocalSocket`; the IPC hang explanation follows #1264 plus the code.
- Issue searches covered title and body text, not every comment thread.
