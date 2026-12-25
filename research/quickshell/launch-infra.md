# launch-infra: process lifecycle, logging, crash handling, CLI, build and dependencies

Quickshell commit 9b0f339 (v0.3.2-11). Paths are relative to the Quickshell root.

Evidence labels used below:
- **[read]** confirmed by reading the source.
- **[ran]** reproduced by me with Arch's `quickshell 0.3.2-1` binary in an isolated bubblewrap sandbox: no network, own PID
  namespace, private `/tmp` and `/run`, Qt `offscreen` platform, no compositor. 0.3.2 is 11 commits older than the clone;
  the only one of those that touches `src/launch`, `src/crash`, `src/ipc` or logging/paths is 9b0f339 (app id ordering).
- **[issue #N]** reported on github.com/quickshell-mirror/quickshell. I read the report, not a fix.
- **(inferred)** reasoned, not confirmed.

Timings are from one 32-thread desktop with a warm page cache. Use them for ratios, not as targets.

---

## 1. What it does

### 1.1 Command line (`src/launch/parsecommand.cpp`, CLI11)

One binary, `quickshell`, plus a `qs` symlink (`CMakeLists.txt:163-168`), is both the shell and its control client.

| Command | Purpose |
|---|---|
| `qs` | Run a config |
| `qs log [file]` | Decode a binary log; `-t N` tail, `-f` follow, `-r` filter rules |
| `qs list` | Instances of this config; `-a` all, `-j` JSON, `--show-dead` |
| `qs kill` | Ask one instance to quit over IPC |
| `qs ipc show / call / wait / listen / prop get` | Talk to `IpcHandler` objects in the config |
| `qs msg` | Deprecated alias of `ipc call` |

Global options: `-p/--path` (`QS_CONFIG_PATH`), `-c/--config` (`QS_CONFIG_NAME`), `-m/--manifest` (deprecated), `-n/--no-duplicate`,
`-d/--daemonize`, `-v/-vv`, `--log-rules`, `--log-times`, `--no-color`, `--debug PORT`, `--waitfordebug`, `-V`.
Hidden: `--no-detailed-logs` (`parsecommand.cpp:106-107`), `--private-check-compat`.
Instance selection for log/kill/ipc: `-i` id prefix, `--pid`, or by config; `-n/--newest`, `--any-display`.
Note `-n` means "no duplicate" on the root command and "newest" on subcommands.

### 1.2 Config discovery (`src/launch/command.cpp:42-159`)

1. `--path`: a file, or a folder containing `shell.qml`.
2. Otherwise a manifest, if given or if `manifest.conf` exists (deprecated, warns).
3. Otherwise, for each of `$XDG_CONFIG_HOME` then `$XDG_CONFIG_DIRS` (default `/etc/xdg`), look in `<dir>/quickshell/`:
   - if `shell.qml` sits directly there, it is `default` and **every named subfolder in that dir is skipped** (`command.cpp:68-71`);
   - else `<name>/shell.qml`.

The path is made absolute but not canonical (`command.cpp:157`), deliberately, so Nix store changes do not change the identity
(`changelog/v0.3.0.md:3`).

### 1.3 Pragmas (`src/launch/launch.cpp:73-131`)

Settings that must exist before Qt starts are read from `//@ pragma X` comment lines. Scanning stops at the first line starting with
`import`; a pragma after that is ignored silently. Unknown pragmas only warn.
`UseQApplication`, `NativeTextRendering`, `IgnoreSystemSettings`, `RespectSystemStyle`, `DropExpensiveFonts`, `IconTheme`, `AppId`,
`ShellId`, `DataDir`, `StateDir`, `CacheDir`, `Env K = V`, `DefaultEnv K = V`.

### 1.4 Identity and runtime files (`src/core/paths.cpp`)

- **Path id**: MD5 of the config path. **Shell id**: same, unless `ShellId` is set. The shell id names the data/state/cache folders,
  so moving a config without `ShellId` loses its saved data.
- **Instance id**: base36(pid) + base36(launch seconds), digits reversed so the fast-changing digit comes first
  (`launch.cpp:39-57,145`). That is what makes short id prefixes unique.

```
$XDG_RUNTIME_DIR/quickshell/
  by-id/<instance>/   instance.lock  ipc.sock  log.log  log.qslog  [fonts-override.conf]
  by-pid/<pid>            -> by-id/<instance>
  by-shell/<shell>/<inst> -> by-id/<instance>
  by-path/<md5 of path>   -> by-shell/<shell>
  vfs/<shell>/            tooling.lock and QML language-server files
~/.cache/quickshell/crashes/<instance>/   report.txt  log.qslog.log
```

### 1.5 Logging, crash handling, debug, build info

- `core/logging*`: Qt message handler, per-category filters, a text log and a custom binary log, reader and follower.
- `crash/`: signal handler, in-place relaunch, a Qt Widgets reporter window.
- `debug/lint.cpp`: one check. Warns when a visible item has visible children but zero width or height. Useful idea.
- `core/debuginfo.cpp`: version, build flags, GPU list (libdrm), os-release and relevant env vars, for `-V -v` and crash reports.
- `core/streamreader`: transactional reader over a QIODevice (read N bytes / until terminator, roll back if incomplete).
- `build/build.hpp.in`: compile-time version, git revision, distributor, flags.

---

## 2. How it works

### 2.1 From exec to first window

1. The dynamic loader maps about 93 shared objects. `quickshell` has 27 direct `NEEDED` entries (section 3.3).
2. Static constructors run: launch time is stamped (`core/common.cpp`), plugins register through `[[gnu::constructor]]`
   (`core/plugin.hpp:35-39`), QML types register.
3. `main` (`launch/main.cpp:119`): am I the crash reporter? (env `__QUICKSHELL_CRASH_DUMP_FD`) → am I a crash relaunch?
   (`__QUICKSHELL_CRASH_INFO_FD`) → otherwise `runCommand`.
4. Parse args; `-d` forks here, before any thread exists (`command.cpp:511-541`); start logging into two memfds.
5. `launch()` (`launch.cpp:61`): read pragmas → fill `InstanceInfo` → install crash handler → create runtime dirs and symlinks →
   snapshot the environment for child processes (`:176`) → apply env pragmas → optional fontconfig override → icon fallback paths.
6. Construct `QGuiApplication` or `QApplication` (`:286-290`). This connects to Wayland.
7. Move logging to its own thread; copy memfd logs to files (`:292-293`).
8. `QuickshellTracked::init()` must run early to be the first `screenAdded` listener (`:302-304`).
9. Plugin `preinit`, `init`, `registerTypes` (`core/plugin.cpp:24-42`): null-proxy hook, menu and popup hooks, layer-shell types,
   workspace provider.
10. Start IPC socket, then write and lock `instance.lock` (`:316-317`).
11. `RootWrapper` (`core/rootwrapper.cpp:57-198`): scan every QML file, create an engine, compile, instantiate. Windows are created here.
    If the first load fails the process exits with -1 (`:45-47`).
12. `exitDaemon(0)`: tell the waiting parent "ready", point stdio at `/dev/null` (`launch/main.cpp:84-117`).
13. Event loop.

**Measured [ran]**, trivial config, offscreen, six runs: `Launching config` logged 17-19 ms after exec, `Configuration Loaded` at
21-24 ms. Almost all of the fixed cost is before the program does anything. With loader tracing on, `--version` spent 15.4 of 18.5 ms
before the first library constructor. A real compositor, GPU and fonts add to this; I did not measure that.

QML disk caching is off because the `qs:` URL scheme is not a file (`launch.cpp:233-242`). [issue #735] attributes about 25 s of startup in
one large shell to it (reporter's figure).

### 2.2 Daemonising

`pipe()`, one `fork()`, `setsid()` in the child. The parent blocks reading an `int` exit code from the pipe and returns it, so
`qs -d` returns only after the config has loaded. That is a good readiness contract with one hole: see trap T5.
No double fork, no `chdir`, no `sd_notify`.

### 2.3 Instance tracking

`instance.lock` holds a serialised `InstanceInfo` and an `fcntl` write lock for the life of the process (`paths.cpp:354-386`). Others test
it with `F_GETLK`, which also yields the holder's PID (`:388-413`). The kernel drops the lock on any kind of exit, so there are no stale PID files.
This is the best idea in this area.

`collectInstances` splits results into live, live-on-another-display, and dead (`:416-449`). "Display" is just the string
`wayland/$WAYLAND_DISPLAY` or `x11/$DISPLAY` (`command.cpp:592-605`).

### 2.4 How `qs ipc` finds an instance

Hash the config path → open `by-path/<md5>` → check each lock → filter by display → pick the oldest (or newest with `-n`) → connect to
`by-id/<id>/ipc.sock` → send one message.

Wire format: `QDataStream` of a `std::variant`: one tag byte (the index in the C++ type list) plus fields
(`ipc/ipc.hpp:34-87`, `ipc/ipccommand.hpp:14-20`). No version, no length prefix, no handshake. Client and server must be the same build.
The server answers one command per connection, except signal listeners, which keep it (`ipc.cpp:91-94`).

### 2.5 The log format, and why it exists

Commit bdbf5b9: "custom log encoder for smaller log storage. Will be used to store more detailed logs in the future without using as
much disk space". 0fc9865 then recorded all `quickshell.*` categories at DEBUG by default. The goal: a user who hits a bug already has
a full debug log to attach, without asking them to reproduce it with `-vv`.

- `log.log`: text, the same filtered lines as stdout.
- `log.qslog`: binary, everything from internal categories. One version byte, then records. Categories are registered once and referred to by id.
  Times are second-resolution deltas packed with the level into one byte. A message identical to one of the last 256 is stored as a
  2-byte back-reference (`logging.cpp:668-733`).
- Before the runtime dir exists both go to memfds, then get copied with `sendfile` (`:377-548`). `copy_file_range` was tried and failed
  because memfds count as another device (commit 8d19beb).
- `qs log -f` uses inotify for new data and a thread blocked in `fcntl(F_SETLKW)` to learn when the writer dies (`:976-1023`). Neat trick.
- Internal categories ignore Qt's on-disk logging config, because Fedora ships one that hides everything (`:247-249`, commit fb37be7).
- The rule parser is a copy of Qt's own source (`logging_qtprivate.cpp:1-5`). **Do not copy this into an MIT project.**

### 2.6 Crash handler process model (`src/crash/handler.cpp`)

Handled: SEGV, ABRT, FPE, ILL, BUS, TRAP, plus `std::terminate`. On a crash:

1. Unblock all signals. Without this the relaunched process inherits blocked signals (commits 308f1e2, 706d6de).
2. Unwind with cpptrace/libunwind and write raw frames to a memfd.
3. `fork()` a child that re-raises the signal, so the system still gets a core dump, under that child's PID.
4. `fork()` again; the child `execve`s itself as the reporter: resolves symbols, writes `report.txt` with the last 100 log lines within 10 s,
   opens a `QApplication` window with "report" buttons.
5. The original process `execve`s itself: **same PID, new shell**. It reads the config path from a memfd.
   If the crash came within 10 s of launch it exits instead (`launch/main.cpp:67-71`).

[ran]: confirmed. After SIGSEGV, PID 6 was the relaunched shell, PID 13 the core-dump child (zombie), PID 14 the reporter.

---

## 3. Cost

### 3.1 Always-on costs

| Cost | Why | Where |
|---|---|---|
| Every internal debug message is formatted, hashed, compared with up to 256 recent messages and written, even when not shown | Detailed log on by default | `logging.cpp:206-237,281-286,668-733` |
| One extra thread, one wakeup per message, and a `write` per message per file | Queued signal to logger thread, flush each time | `:344-355,539-545,554-557` |
| Log grows in RAM without limit | Files live in `$XDG_RUNTIME_DIR`, which is tmpfs; no cap, no rotation | `:448-449` |
| Old instance dirs are never deleted | No cleanup code exists; they last until logout | [read], [ran] |
| Synchronous stdout flush on the UI thread for shown messages | `Qt::endl` under a mutex | `:223-234` |

The unbounded log has hurt users: 2 GB in about 34 h [issue #1161], 3.3 GB in about 16 h [issue #757]. Both filled `/run/user` and
broke unrelated programs. `--log-rules` does not affect the binary log.

There are 480 `qCDebug`/`qCInfo` call sites and 79 categories (grep count).

Good news: at idle the logger costs nothing. A trivial config showed 0 context switches in 10 s [ran].

### 3.2 Baseline memory [ran]

Empty `ShellRoot`, offscreen, no window, no GPU: RSS 68 MB, PSS 50 MB, anonymous PSS 17 MB. The libraries came from a tmpfs copy, so
shared/file accounting is skewed; treat the anonymous figure as the solid one.

### 3.3 The CLI is as heavy as the shell [ran]

| Command | Median wall time |
|---|---|
| `quickshell --version` | 19.7 ms (55 MB peak RSS for `list --all`) |
| `quickshell ipc call` | about 19 ms |
| `luajit -v` | 0.5 ms |
| `lua -v` | 0.3 ms |
| `true` | 0.2 ms |

Every volume-key press bound to `qs ipc call` maps Qt Quick, Widgets, PipeWire, polkit and GL. This is the cheapest big win in my area.

### 3.4 Dependencies

Runtime, from the Arch binary's `NEEDED` list. All are loaded at every start, whatever the config uses.

| Library | Needed by |
|---|---|
| Qt6Core, Gui, Qml, Quick | Everything |
| Qt6Widgets | Crash window, `QApplication` mode, platform context menus (`wayland/CMakeLists.txt:147-150`) |
| Qt6Network | `QLocalSocket` for IPC and sockets |
| Qt6DBus | Tray, MPRIS, UPower, notifications, Bluetooth, network |
| Qt6WaylandClient, wayland-client | All Wayland protocols |
| EGL, OpenGL, gbm, libdrm | Screencopy buffers; libdrm also for the GPU list in debug info (`core/CMakeLists.txt:1`) |
| xcb | X11 panels |
| libpipewire | Audio |
| pam | Lock screen and other auth |
| polkit-agent, polkit-gobject, gio, gobject, glib | Polkit agent only |
| cpptrace (pulls libunwind, libdwarf) | Crash traces |
| jemalloc | "Masks" heap fragmentation from the QML engine (`BUILD.md:82-85`) |
| libstdc++, libgcc_s, libm, libc | C++ runtime |

Loaded at run time: Qt SVG (recommended, or SVG icons fail), Qt Quick Controls with the Fusion style (forced, `launch.cpp:178-181`), Qt platform plugins, fontconfig.

Build only: CMake ≥ 3.20, ninja, pkg-config, C++20 compiler, CLI11, qtshadertools, spirv-tools, wayland-scanner, qtwaylandscanner,
wayland-protocols ≥ 1.41, Vulkan headers, private Qt headers, git (revision). Dev only: just, clang-format, clang-tidy with a custom plugin, Qt Test.

jemalloc note: [issue #645] reports it did not help on one system and that tcmalloc used about 65% as much memory after several hours. It is a
workaround for QML garbage, not something a Lua shell should assume it needs.

---

## 4. Private Qt API: every use

44 files, 92 `#include <private/...>` lines, 17 distinct headers. Only two files are outside `src/wayland`:
`core/incubator.cpp` and `window/proxywindow.cpp`. CMake modules: `QuickPrivate`, `GuiPrivate`, `WaylandClientPrivate`.

| Purpose | Files | Private piece used |
|---|---|---|
| Stop rendering for a window; force layout before first show (QTBUG-126704) | `window/proxywindow.cpp:233,335,497` | `QQuickWindowPrivate::updatesEnabled`, `polishItems` |
| Build objects in slices between frames | `core/incubator.cpp:30-67` | `QSGRenderLoop` |
| Use a Vulkan image as a texture; fix alpha | `wayland/buffer/dmabuf.cpp:1261-1290` | `QQuickWindowPrivate`, `QVkTexture` |
| Shared-memory buffers | `wayland/buffer/shm.{cpp,hpp}` | `QWaylandShmBuffer`, `QWaylandShm` |
| Layer-shell surfaces | `wayland/wlr_layershell/{shell_integration,surface}.{cpp,hpp}` | `QWaylandShellIntegration`, `QWaylandShellSurface`, `QWaylandWindow`, `QWaylandScreen` |
| Session-lock surfaces | `wayland/session_lock.cpp`, `wayland/session_lock/{session_lock,shell_integration,surface}.*` | same, plus `QWaylandSurface`, `QWaylandShmBuffer` |
| Popup position; menu position | `wayland/popupanchor.cpp`, `xdgshell.hpp`, `platformmenu.cpp` | private xdg-shell bindings |
| Activation tokens | `wayland/activation.cpp:55-71` | `lastInputWindow`, `lastInputSerial`, `lastInputDevice` |
| Map `wl_output` to a screen | `wayland/output_tracking.cpp`, `screencopy/image_copy_capture/image_copy_capture.cpp`, `screencopy/wlr_screencopy/*` | `QWaylandScreen`; the last reads a protected field through a fake subclass (`wlr_screencopy.cpp:172-184`) |
| Get the seat | `toplevel/wlr_toplevel.cpp:87`, `shortcuts_inhibit/proto.cpp:30`, `idle_notify/proto.cpp:43` | `QWaylandDisplay::lastInputDevice` |
| Get the `wl_surface`, and notice when Qt recreates it | `idle_inhibit/{inhibitor,proto}.*`, `shortcuts_inhibit/{inhibitor,proto}.*`, `background_effect/{manager,qml,surface}.*`, `hyprland/surface/{manager,qml,surface}.*`, `hyprland/focus_grab/grab.*` | `QWaylandWindow::surfaceCreated/Destroyed`, `createRegion` |
| Fractional scale conversion | `popupanchor.cpp`, `wlr_layershell/surface.cpp`, `background_effect/qml.cpp`, `hyprland/surface/qml.cpp` | `QHighDpi` |

Also fragile, though not private headers:
- `_q_waylandPopup*` window properties, undocumented Qt internals (`popupanchor.cpp:111-114`, `platformmenu.cpp:34-64`).
- The binary exports its own `wl_proxy_get_listener` to stop Qt dereferencing null (`wl_proxy_safe_deref.cpp`, QTBUG-145022).
- Private Qt CMake property `_qt_internal_qmldir_content` (`cmake/util.cmake:11`).

**What it costs the project.** `BUILD.md:42-43`: it "MUST be rebuilt against each Qt release or crashes via ABI mismatches will occur". CI builds
17 Qt versions × 2 compilers (`.github/workflows/build.yml:9-10`). The session-lock code has separate hacks for Qt < 6.9, 6.9 and ≥ 6.10
(`session_lock/surface.cpp:96-207`), one of which swaps a pointer inside a Qt object. The Arch package I tested was itself built against
6.12.0 with 6.12.1 installed, and warned about it on every launch.

**What it means for Minnow.** Nearly every row exists because Qt owns the Wayland connection and hides surfaces, seats, serials and outputs.
A program that owns its own `wl_display` needs none of them. Any toolkit choice should be tested with one question: *can I get the
`wl_surface`, the seat, the last input serial and the frame callback through public API?*

---

## 5. Verdicts

| Component | Verdict | Reason |
|---|---|---|
| Config discovery | CHANGE | Keep XDG lookup and `-c`/`-p`. Drop the "root file hides all named configs" rule and manifests |
| CLI parsing (CLI11) | CHANGE | Small surface; a hand-written parser in a separate small client is enough |
| Shell binary doubling as client | STRIP | 19 ms and 55 MB per call; ship a tiny client with no UI libraries |
| Daemonise `-d` | STRIP | Compositor autostart or a systemd user unit does it. Keep the "ready" signal idea via `sd_notify` |
| `fcntl` lock for instances | KEEP | Correct after any crash, no stale PIDs, costs nothing |
| Four symlink trees | CHANGE | One directory per named instance; user picks the name, default `default` |
| Display matching | CHANGE | Record it, use it to break ties, never to hide the only match |
| Binary IPC protocol | CHANGE | Newline-delimited JSON with a version field, exit codes, timeout |
| IPC show / call / listen / wait / get | KEEP | The right set of verbs. `show` is what lets an AI agent discover a config's API |
| Binary log + thread | STRIP | Replace with levels, stderr/journald, and a small in-memory ring dumped on crash |
| Log categories and per-category rules | KEEP | Cheap when filtered *before* formatting |
| Crash trace + report file | CHANGE | Minimal handler: write trace, ring and versions to a file, then re-raise. The system makes the core dump |
| Crash reporter window | STRIP | Pulls in Widgets; print the report path, optionally notify on next start |
| In-place relaunch | STRIP | Source of several of the bugs below. Use `Restart=on-failure` |
| Start-up pragmas in comments | CHANGE | A real Lua `minnow.setup{}` call |
| Fontconfig override | LATER | Only if the text stack shows the same problem |
| Debug info (`-V -v`) | KEEP | Cheap, very helpful for bug reports. Read GPU info from sysfs, not libdrm |
| Zero-size lint | KEEP | Extend the idea: a `minnow check` command |
| jemalloc by default | STRIP | Measure first |
| Private toolkit API | STRIP | Hard rule: public API only |
| QML debugger, `.qmlls.ini` sync | STRIP | QML-specific. Lua equivalent is a shipped LuaLS type file |
| Compile-time feature flags | CHANGE | Keep, but load heavy libraries only when a config uses them |

---

## 6. Traps

**T1. A clean quit after a crash relaunch starts another config, then crashes. [ran] [issue #963]**
`checkCrashRelaunch` calls `launch()` and ignores its return (`launch/main.cpp:74`), so `main` continues into `runCommand` (`:126-127`) with
no arguments. I crashed a `-p` config, let it relaunch, then ran `qs kill`: the process began loading `~/.config/quickshell/shell.qml`, aborted with
`Tried to reinitialize QuickshellTracked`, and wrote a second crash report. *Lesson: a relaunch path must be the normal path.*

**T2. Crash reports lose their identity about a quarter of the time. [ran]**
25 SIGSEGVs: 19 good reports; the other 6 had an empty instance id and all overwrote one file, `crashes/report.txt`. Cause (inferred, fits the
evidence): reporter and relaunched shell read the same memfd through descriptors that share one file offset
(`crash/handler.cpp:111`, `crash/main.cpp:211-223`, `launch/main.cpp:37-47`). *Use `pread`, or give each process its own open.*

**T3. `qs ipc call` exits 0 on failure. [ran]**
"Target not found", "Function not found" and "Too many arguments" all exit 0. `IpcClient::connect` takes a `void` callback and returns 0
(`ipc/ipc.cpp:125-136`), discarding the result from `command.cpp:447-466`. Scripts and AI agents cannot detect failure.

**T4. Large IPC messages hang forever. [ran] [issue #1264]**
A 120,000-byte argument hung until my timeout. `onReadyRead` opens two nested transactions (`ipc.cpp:70-72`), so a message split over two reads is
never rolled back and retried. The client waits with no timeout (`ipc.hpp:196`), so a stuck shell also hangs every keybind.

**T5. `qs -d` reports success when the child crashes. [ran]**
With a bad platform the child aborted and the parent exited 0. Only `read() == -1` is an error; end-of-file leaves `ret = 0`
(`command.cpp:534-539`). *Treat EOF as failure.*

**T6. `--no-duplicate` is racy. [ran]** Two simultaneous `qs -n` both ran. The check is at `command.cpp:477`, the lock is taken much later at
`launch.cpp:317`. *Take the lock first; holding it is the check.*

**T7. Fatal log messages get a wrong date. [ran]**
The writer stores an absolute time for fatal messages and for gaps over 65,535 s; the reader adds it to the previous time
(`logging.cpp:693-703` vs `:792-796`). A hand-built file dated 2025 decoded the fatal line as 2081, along with every line after it. Crash reports keep only lines within
10 s of the newest (`crash/main.cpp:99-105`), so a fatal error can drop the rest of its log tail (inferred).
*This is the real cost of a custom format: three separate delta-encoding bugs so far (5f4d7f8, 3690812, this one).*

**T8. The signal stack is too small. (inferred)** The handler's locals total about 49 KB: 8 KB trace buffer, 4 KB frame, 4 KB path, 32 KB environment
(`handler.cpp:70-105`). The alternate stack is `SIGSTKSZ` (`:204`), 13,504 bytes on this machine. The rest lands on whatever heap memory is below. It did work in
my tests.

**T9. `fork()` in a crash handler can deadlock. (inferred)** glibc's `fork` takes the malloc locks when several threads exist
([posix/fork.c](https://github.com/bminor/glibc/blob/glibc-2.42/posix/fork.c)). A crash inside malloc already holds one. Use `_Fork`, or do not fork.

**T10. Relaunching by `execve` keeps the PID and everything attached to it.**
Children of the crashed shell keep running next to new copies [issue #1500]. Zombies are never reaped (`handler.cpp:90` TODO, [ran]). Original arguments are lost
[ran, issue #1208]. The new process inherits the environment after pragmas were applied, so programs launched from the shell now see it, e.g. forced
`QT_QUICK_CONTROLS_STYLE` (`handler.cpp:121-130` vs `launch.cpp:176`) (inferred).

**T11. Forked helpers inherit the crash handler.** A crash in a PAM module started a second shell [issue #1249]. *Reset signal handlers in every forked child, and
set `PR_SET_PDEATHSIG`.*

**T12. Display matching hides the right instance.** Without `WAYLAND_DISPLAY`, `qs ipc` finds nothing [ran, issues #452, #742]. Common from systemd services.

**T13. Config identity by path string.** The same config through a symlink hashes differently, so `ipc -p` misses it (`command.cpp:157,253`) (inferred).
Two configs sharing a `ShellId` share a `by-shell` folder, so either path can select the other's instance (`paths.cpp:222-249`) (inferred).

**T14. No protocol or file versioning.** After an upgrade, a new `qs` talks to an old running shell using C++ type indices and an unversioned lock file. Any change to
those types breaks it silently (inferred).

**T15. Teardown order.** `RootWrapper` is a stack object destroyed after `delete app` (`launch.cpp:319-326`), so UI resources can outlive the
application [issue #950]. *Destroy: script state, windows, renderer, then the display connection.*

**T16. Logger thread races.** Filter tables are changed from any thread without a lock [issue #1285]. `qs log -f` aborts on a half-written record [issue #1489].

**T17. Small ones.**
- Colour codes go to files and pipes: no `isatty` check, only `NO_COLOR` [ran].
- `instanceRunDir()` tests the wrong state variable (`paths.cpp:141`), so a failed directory is reported as usable.
- `gpuInfo()` checks the wrong variable for errors and always opens the render node (`debuginfo.cpp:36,53-56`).
- Plugin order uses `std::sort` with a "depends on" comparison, which is not a valid ordering in general (`plugin.cpp:15-17`).
- `default.nix:111` passes `SERVICE_NETWORKMANAGER`, but the option is `NETWORK` (`CMakeLists.txt:83`), so it does nothing.
- CI builds the tests but never runs them (`.github/workflows/lint.yml:24-31`).

---

## 7. Suggested shape for Minnow

A proposal, not a finding.

**Two binaries.** `minnow` (the shell) and `minnowctl` (plain C++ and libc, no UI libraries). Budget the client at about a millisecond.

**Instance = name.** `minnow -c work` → `$XDG_RUNTIME_DIR/minnow/work/{lock,sock}`. Take the lock first; failing to get it means "already running", exit
non-zero with the PID. Remove the directory on clean exit; reuse it after a crash.

**Protocol.** One JSON object per line over the socket, with `"v":1`. Documented, so any language can use it without the client.
Fixed exit codes: 0 ok, 1 handler error, 2 usage, 3 no instance, 4 no such target or function, 5 timeout. Default timeout 2 s.

**Logging.** Check the level before formatting. Write to stderr, or straight to journald when `JOURNAL_STREAM` is set. Keep the last ~64 KB,
debug included, in a ring buffer in memory and dump it in a crash report or on `minnowctl log`. This keeps Quickshell's goal, debug history
without a rerun, for a fixed cost with no thread and no files.

**Crashes.** Lua errors must never end the process: catch, log with file and line, keep the last good UI. For real crashes: a pre-allocated 64 KB+ signal stack, write
trace + ring + version to `$XDG_STATE_HOME/minnow/crash/`, re-raise. Restarting belongs to a shipped systemd user unit
(`Restart=on-failure`, a start limit, `Type=notify`). For compositor autostart, document one line per compositor.

**Libraries on demand.** Audio, polkit, PAM and screencopy should not be mapped unless a config uses them. PAM and polkit also fit in a small helper process, which
also contains crashes in third-party PAM modules.

**A `minnow check` command.** Load a config headless, run it for a moment, report errors and lints as JSON, exit non-zero on failure. It gives AI agents a feedback loop
that Quickshell lacks.

---

## 8. Lua API notes

- **Pragmas are invisible API.** They are comments, silently ignored below the first `import`, and an unknown one only warns. In Lua, use a real call that must
  come first and rejects unknown keys:
  ```lua
  minnow.setup { name = "bar", app_id = "dev.me.bar", icon_theme = "Papirus" }
  ```
- **State folders keyed by a path hash surprise people.** Require or default a readable `name`, and derive folders from it.
- **Three ids** (shell, path, instance) is two too many. Expose `minnow.instance.name` and `minnow.instance.pid`.
- **IPC handlers should carry their own docs**, so `minnowctl show --json` describes the config to a script or an agent:
  ```lua
  minnow.ipc.handle("volume.set", {
    args = { { "level", "number", "0 to 1" } },
    run = function(level) audio.default_sink:set_volume(level) end,
  })
  ```
- **Exit and reload** should be plain functions, `minnow.quit(code)` and `minnow.reload()`, with documented order: `on_exit` hooks, windows, services.
- **Logging**: `minnow.log.debug/info/warn/error`, plus `print` mapped to `info`. State the levels and where output goes in one place.

---

## 9. Coverage

Read in full: `src/launch`, `src/crash`, `src/debug`, `src/ipc`, `src/build`; in `src/core`: `logging*`, `logcat`, `ringbuf`, `paths`,
`instanceinfo`, `debuginfo`, `streamreader`, plus `common`, `plugin`, `rootwrapper`, `toolsupport`; `src/io/ipccomm.*`; the
root, `src/` and `src/wayland/` CMake files, `cmake/`, `ci/`, `.github/`, the nix files, `BUILD.md`, `HACKING.md`, `CONTRIBUTING.md`, `Justfile`.

Partly read: `core/generation.cpp` (first 330 lines), `core/incubator.cpp` (first 140). Files in section 4 were read around their private API use, not in full.

Not done: startup time or memory with a real compositor and GPU; crash tests with the reporter window visible; other distributions' packages;
the unresolved parts marked (inferred). `CONTRIBUTING.md:12-17` bans AI-written change descriptions and autonomous submissions, so findings here should not be
sent upstream by an agent.
