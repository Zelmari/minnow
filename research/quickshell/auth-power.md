# auth-power: PAM, polkit, greetd, UPower and power profiles

Source: Quickshell commit 9b0f339. All `path:line` references are relative to the Quickshell root unless prefixed.
All files in `src/services/{pam,polkit,greetd,upower}` were read in full, plus the shared helpers they rely on
(`src/core/streamreader.*`, `src/core/retainable.cpp`, `src/dbus/bus.cpp`, `src/dbus/properties.cpp` lines 100-344).

External sources cloned for cross-checking, under `/tmp/claude-1000/s/053150058909/scratchpad/ext-auth/`:
polkit d19a62d (after 128), linux-pam 5179235, greetd 9cba565, upower d7f77cb, swaylock 701a352, soteria, and
NetworkManager's `nm-polkit-listener.c`. References to these are prefixed `ext:`.

Nothing was built or run against Quickshell. Bugs below come from reading the code. Where a runtime effect follows
from the code but was not observed, it says "(by reading)".

## Placement summary

| Component | Where it belongs in Minnow | Verdict |
|---|---|---|
| Battery (UPower) | Optional built-in module, native D-Bus, loaded on first use | CHANGE |
| Power profiles | Optional built-in module, same D-Bus client | CHANGE |
| PAM | Never in the shell process. Small helper executable, started per attempt | CHANGE |
| Lock screen UI | Its own Minnow process, not part of the bar process (recommendation) | CHANGE |
| Polkit agent | Optional module without glib, ideally its own process | CHANGE / LATER |
| greetd | Greeter-only module, or a Lua library over a generic socket API | LATER |

None of the four belongs in the always-loaded core. What the core needs is what they share: one async D-Bus client,
an async Unix socket, a safe way to spawn a helper, and a secret-text input that never puts the password in Lua.

---

## 1. What it does

### 1.1 PAM (`Quickshell.Services.Pam`)
`PamContext` (`src/services/pam/qml.hpp:20-137`):
- Properties: `active` (writable; same as start/abort), `config` (default `login`), `configDirectory` (default
  `/etc/pam.d`), `user` (default: current user), `message`, `messageIsError`, `responseRequired`, `responseVisible`.
- Functions: `start() -> bool`, `abort()`, `respond(string)`.
- Signals: `completed(PamResult)`, `error(PamError)`, `pamMessage()`, plus change signals.
- `PamResult`: Success, Failed, Error, MaxTries. `PamError`: StartFailed, TryAuthFailed, InternalError
  (`conversation.hpp:18-59`).

External interface: Linux-PAM `pam_start_confdir`, `pam_authenticate`, `pam_end` (`subprocess.cpp:93,102,125`). It never
calls `pam_acct_mgmt` or `pam_setcred`, so expired accounts are not checked and credentials are not refreshed. swaylock
does call `pam_setcred(PAM_REFRESH_CRED)` (`ext:swaylock/pam.c`).

### 1.2 Polkit agent (`Quickshell.Services.Polkit`)
- `PolkitAgent` (`src/services/polkit/qml.hpp:25-83`): `path`, `isRegistered`, `isActive`, `flow`, signal
  `authenticationRequestStarted`.
- `AuthFlow` (`flow.hpp:14-178`): `message`, `iconName`, `actionId`, `cookie`, `identities`, `selectedIdentity` (writable),
  `isResponseRequired`, `inputPrompt`, `responseVisible`, `supplementaryMessage`, `supplementaryIsError`, `isCompleted`,
  `isSuccessful`, `isCancelled`, `failed`; `submit(string)`, `cancelAuthenticationRequest()`; signals
  `authenticationSucceeded`, `authenticationFailed`, `authenticationRequestCancelled`.
- `Identity` (`identity.hpp:14-63`): `id`, `string` (the name), `displayName`, `isGroup`.

External interface: `libpolkit-agent-1` and `libpolkit-gobject-1` (`CMakeLists.txt:1-5`). On the wire that is
`org.freedesktop.PolicyKit1` on the system bus, plus the root helper `polkit-agent-helper-1`.

The only test is a manual QML dialog (`test/manual/agent.qml`). There are no automated tests for any of the four.

### 1.3 greetd (`Quickshell.Services.Greetd`)
Singleton `Greetd` (`src/services/greetd/qml.hpp:16-95`): `available` (constant), `state`, `user`; `createSession(user)`,
`cancelSession()`, `respond(text)`, `launch(cmd[, env[, quit]])`; signals `authMessage(message, error, responseRequired,
echoResponse)`, `authFailure`, `readyToLaunch`, `launched`, `error`.
States: Inactive, Authenticating, ReadyToLaunch, Launching, Launched.

External interface: the Unix socket in `$GREETD_SOCK`; a native-endian 32-bit length followed by JSON
(`connection.cpp:254-275`, `ext:greetd/man/greetd-ipc-7.scd`).

### 1.4 UPower and power profiles (`Quickshell.Services.UPower`)
- `UPower` singleton (`core.hpp:65-95`): `displayDevice`, `devices` (list model), `onBattery`.
- `UPowerDevice` (`device.hpp:112-`): `type`, `powerSupply`, `energy`, `energyCapacity`, `changeRate`, `timeToEmpty`,
  `timeToFull`, `percentage`, `isPresent`, `state`, `healthPercentage`, `healthSupported`, `iconName`, `isLaptopBattery`,
  `nativePath`, `model`, `ready`.
- `PowerProfiles` singleton (`powerprofiles.hpp:167-235`): `profile` (writable), `hasPerformanceProfile`,
  `degradationReason`, `holds`.

External interface, all on the system bus: `org.freedesktop.UPower` (`EnumerateDevices`, `GetDisplayDevice`,
`DeviceAdded`, `DeviceRemoved`, `OnBattery`), `org.freedesktop.UPower.Device`, and
`org.freedesktop.UPower.PowerProfiles`.

---

## 2. How it works

### 2.1 PAM: a forked child, no exec
- PAM cannot abort a running module except when the module sends a message, so a fingerprint or hardware-key wait
  cannot be cancelled in-process. The authors moved PAM to a child they can kill (`conversation.hpp:61-64`,
  commit e89035b). This is the key design lesson and Minnow needs it too.
- `createSubprocess` makes two pipes, calls `fork()` and runs PAM directly in the child, with **no exec**
  (`subprocess.cpp:21-75`). The child is a copy of the whole shell.
- Protocol: one event byte. `Request` = 3 flag bytes + 32-bit length + text. `Exit` = one code byte (`ipc.hpp:9-27`).
  A response is 32-bit length + text (`ipc.cpp:62-69`).
- The parent watches the read end with a `QSocketNotifier` (`conversation.cpp:49-51`) and handles one event per wakeup.
  No timers, no polling. Idle cost is zero when no attempt is running.
- PAM's own failure delay (`pam_fail_delay`, a sleep inside `pam_authenticate`, `ext:linux-pam/libpam/pam_delay.c:105-148`)
  happens in the child, so the UI does not freeze.
- Cancel = `SIGKILL` + `waitpid` (`conversation.cpp:54-61`).
- `completed` is emitted after the conversation is torn down, so a script can restart from the handler
  (`qml.cpp:198-207`, commit b5c8774).
- If the shell dies, the child gets EOF on its next read and exits (`subprocess.cpp:192-193`). A child blocked inside a
  module (fingerprint) stays until the module returns: there is no `PR_SET_PDEATHSIG` anywhere in `src`.

### 2.2 Polkit: a GObject bridge
- A `PolkitAgentListener` subclass forwards requests to C++ (`listener.cpp:147-202`).
- Registration: look up the logind session for our PID, then `polkit_agent_listener_register`
  (`listener.cpp:96-121`). That second call **blocks the calling thread** on D-Bus
  (`ext:polkit/src/polkitagent/polkitagentlistener.c:493`).
- glib callbacks only arrive if Qt's main loop is the glib one. Nothing in `src` sets up a glib context, so a Qt built or
  run without glib would leave the agent silent (inferred).
- Each attempt creates a `PolkitAgentSession`, which connects to `/run/polkit/agent-helper.socket` if it exists, and
  otherwise spawns the setuid `polkit-agent-helper-1` (`ext:polkit/src/polkitagent/polkitagentsession.c:620-681`). The
  helper runs PAM as root with service `polkit-1` and reports to polkitd itself. **The shell never decides the outcome.**
- After a wrong password, a new session starts automatically (`flow.cpp:143-147`).
- On config reload the agent is handed to the new generation instead of re-registering (`agentimpl.cpp:67-79`).
- Duplicate identities are filtered by hash (`listener.cpp:163-175`).

### 2.3 greetd: a request/response queue
- The socket is opened when the singleton is first touched (`connection.cpp:34-50`).
- greetd answers requests strictly in order (`ext:greetd/greetd/src/server.rs:69-94`), one reply per request.
- Info and error messages still need an empty reply, or login hangs (`connection.cpp:242-244`, commit f12f0e7: this broke
  fingerprint login).
- An auth error does not clear greetd's session; the client must send `cancel_session`
  (`ext:greetd/greetd/src/context.rs:216-252`).
- If a stale session exists, Quickshell matches greetd's English error text, cancels and retries
  (`connection.cpp:211-220`).
- After `start_session`, greetd gives the greeter 5 seconds to exit, then signals it every second: SIGTERM, or SIGKILL if
  more than 10 seconds have passed since the login *began* (`ext:greetd/greetd/src/context.rs:199-202,294-324`). A slow
  typist's greeter can therefore be killed outright 5 seconds after launch, so exit promptly.

**What has been going wrong here (git log):**

| Commit | Date | Problem |
|---|---|---|
| f12f0e7 | 2025-09-05 | Info messages were never answered; login hung |
| bd62179 | 2026-03-10 | Short socket reads were parsed as whole messages on slow machines |
| 5c4f4c7 | 2026-10-21 | The reply to `cancel_session` was taken as the next login's success |

The last one (issue [#1266](https://github.com/quickshell-mirror/quickshell/issues/1266)) made the UI report "ready to
launch" without a password. It was not a bypass, because greetd itself refuses to start the session. All three are
framing or request-matching mistakes: the client did not track which reply belonged to which request.

### 2.4 UPower and power profiles
- Constructing the singleton connects to the system bus and, if the service is not running, asks D-Bus to start it once
  (`core.cpp:28-55`, `powerprofiles.cpp:57-99`).
- Then `GetAll` once per object, and `PropertiesChanged` after that (`device.cpp:79-97`, `dbus/properties.cpp:161-191,312-335`).
  No polling in Quickshell.
- `devices` only lists a device after its first `GetAll` returns (`core.cpp:131-135`). `displayDevice` exists immediately
  but may not be `ready`.
- UPower itself polls batteries every 30 s, every 5 s while estimating, and every 1 s for 5 s after a plug event
  (`ext:upower/src/up-constants.h:29-33`, `ext:upower/src/up-device-battery.c:185-230`).

---

## 3. Cost

### Libraries
Measured by me on this machine: `dlopen` of each library in a fresh Python process, reading `/proc/self/smaps_rollup`,
3 runs, steady to within a few percent. This is load cost only, before any use, and libraries Python had already loaded
are not counted.

| Library | Private dirty | RSS added | Load time |
|---|---|---|---|
| libpam | 32 KB | ~0.2 MB | ~0.3 ms |
| libsystemd (sd-bus) | 60 KB | ~0.4 MB | ~0.5 ms |
| libdbus-1 | 84 KB | ~0.6 MB | ~0.6 ms |
| libpolkit-agent-1 | 240 KB | ~2.7 MB | ~1.8 ms |
| Qt6DBus (with QtCore, ICU) | 1056 KB | ~12 MB | ~4-5 ms |

- **What polkit drags in** (`ldd`): polkit-gobject, gio, gobject, gmodule, glib, libsystemd, zlib, libmount, libblkid,
  libffi, pcre2. Using GDBus also adds glib worker threads (inferred), and forces the event loop to cooperate with glib.
- If Minnow uses Pango for text, glib and gobject are already loaded and the extra cost is mostly gio and the loop
  integration. Seaside already links `pangocairo`, `glib-2.0`, `gio-unix-2.0` and `libsystemd`
  (`/home/zelmari/Projects/seaside/meson.build:78-86`).
- All four modules are ON by default and linked statically into the one binary (`CMakeLists.txt:77-80`,
  `src/services/pam/CMakeLists.txt:23`), so users pay the link and load cost even if they never use them.

### PAM fork
- `fork()` copies the page tables of the whole shell, and while the child lives every page the shell writes is
  duplicated. A fingerprint prompt can keep the child alive for as long as the screen is locked, so this is not brief.
- A separate small executable avoids both costs.

### Wakeups
- PAM, polkit, greetd: none when idle.
- UPower: one signal per object per UPower refresh. Quickshell subscribes to **every** device plus the display device plus
  the service, even if the script only reads one number (`core.cpp:57-72,137-156`).
- A battery object always updates `UpdateTime`, so it signals on every poll (`ext:upower/src/up-device-battery.c:398-412`).
  The display device returns early when nothing changed (`ext:upower/src/up-daemon.c:325-333`). **Subscribing only to the
  display device therefore gives fewer wakeups**, and none on a full battery on mains power.
- `QDBusInterface`-style constructors look up the name owner at construction, which appears to be a blocking round trip on
  the main thread at startup (inferred from Qt's `initOwnerTracking`).

---

## 4. Verdicts

| Component | Verdict | Reason |
|---|---|---|
| PAM in a killable child | KEEP the idea | The only way to cancel fingerprint and hardware-key waits |
| PAM by fork without exec | CHANGE | Copies the shell, unsafe after threads, leaks fds. Use a small helper binary |
| PAM linked into the shell | STRIP | PAM modules are arbitrary `.so` files; keep them out of the shell |
| `configDirectory` | STRIP | Breaks `include` lines and vendor configs (see traps). Ship `/etc/pam.d/minnow` instead |
| `user` for PAM | STRIP | A lock screen only ever checks the current user; login is greetd's job |
| Polkit agent via libpolkit-agent | CHANGE | Replace with plain D-Bus + helper socket; no glib |
| Polkit identities, prompts, cancel | KEEP | All needed for a correct dialog |
| Polkit `cookie` in the script API | STRIP | Internal secret-ish token with no script use |
| Polkit agent overall | LATER, optional | Working standalone agents exist; not needed for a first bar |
| greetd | LATER, optional | Only runs in a login greeter, never in the desktop session |
| Battery via UPower | CHANGE | Subscribe to the display device only; full device list on request |
| Full UPower device list | KEEP, lazy | Useful for mouse and headset batteries; cost only when asked for |
| Raw energy, native path, etc. | LATER | A battery indicator does not need them |
| Power profiles | CHANGE | Cheap and popular, but must follow daemon restarts and failed writes |
| Profile holds list | LATER | Rarely shown |

### What a battery indicator needs
From `/org/freedesktop/UPower/devices/DisplayDevice`: `IsPresent`, `Percentage`, `State`, `TimeToEmpty`, `TimeToFull`,
`IconName`, and `WarningLevel`. Quickshell does **not** expose `WarningLevel` (absent from `device.hpp`), so every config
invents its own low-battery threshold, even though UPower already computes Low, Critical and Action. `BatteryLevel`
(coarse levels for some mice) and the charge thresholds are missing too; thresholds are a requested feature
([#1294](https://github.com/quickshell-mirror/quickshell/issues/1294), title only seen).

Reading `/sys/class/power_supply` directly would drop the daemon dependency, but Minnow would then have to poll and redo
UPower's time estimates and multi-battery totals. UPower is the better default.

---

## 5. Security review and traps

### 5.1 PAM

1. **Fork failure can kill the whole user session (by reading).** If `fork()` fails, `createSubprocess` logs and falls
   through to `return -1` (`subprocess.cpp:42-43,74`). The caller only treats `0` as failure (`conversation.cpp:42-47`),
   so `childPid` becomes -1. The next abort or internal error runs `kill(-1, SIGKILL)` (`conversation.cpp:57,66`), which
   [signals every process the user may signal](https://man7.org/linux/man-pages/man2/kill.2.html). The notifier is also
   attached to fd 0 in this state, because `fdIn` is still 0, so end-of-file on stdin would trigger it straight away.
   Fork fails under process limits or low memory, so it is rare but severe. Worth reporting upstream.
   *Minnow: use pidfds, and never pass an unchecked pid to `kill`.*
2. **PAM runs in a forked copy of a multithreaded process.** Quickshell has a logging thread
   (`src/core/logging.cpp:349-353`) and others. After `fork` in a multithreaded program the child may only safely call
   [async-signal-safe functions until exec](https://man7.org/linux/man-pages/man2/fork.2.html). This child allocates,
   uses iostreams and loads PAM modules, so a deadlock is possible.
3. **File descriptors leak both ways.** The pipes are made with `pipe()`, not `O_CLOEXEC` (`subprocess.cpp:30`), and the
   child never closes inherited descriptors. The PAM child holds the shell's Wayland, D-Bus and GPU descriptors. Programs
   the shell launches during an attempt can inherit the password pipe.
4. **Passwords are never cleared.** A search of `src` for `explicit_bzero`, `mlock` and `DUMPABLE` finds nothing. Copies
   left behind: the QML text field, the JS string, the `QString`, the temporary `std::string` (`conversation.cpp:75`), and
   in the child a stack buffer, a `std::string` and a `strdup` (`ipc.cpp:52-59`, `subprocess.cpp:192-196`). The child's
   copies die with it; the parent's stay in the heap and can reach swap or a core dump. swaylock locks the pages and
   clears the buffer after use (`ext:swaylock/password-buffer.c`, `comm.c`).
5. **A second Enter answers the next prompt.** `respond()` does not clear `responseRequired` (`qml.cpp:121-127`), so a
   double press writes two answers and the second is consumed by the next prompt, for example an OTP prompt. It also means
   the UI has no "checking..." state. greetd's client does clear it (`connection.cpp:79`).
6. **Writing to a dead child may kill the shell.** Nothing in `src` handles `SIGPIPE`. If a PAM module crashes the child
   just before a response is written, the write raises SIGPIPE. Qt ignores it process-wide only after certain writes of
   its own (inferred), so the result depends on what ran earlier.
7. **Interrupted reads count as fatal.** `readBytes`/`writeBytes` treat EINTR as failure (`ipc.cpp:19,34`). swaylock
   retries.
8. **Unbounded stack buffer.** The message length sizes a stack array directly (`ipc.cpp:52`). Pasting a very large text
   into a password field would crash the child. PAM's own limit is 512 bytes (`ext:linux-pam/libpam/include/security/_pam_types.h:247-248`).
9. **`configDirectory` replaces the search path instead of adding to it.** With a custom directory, `include` and
   `substack` lines and the `other` fallback are looked up only there (`ext:linux-pam/libpam/pam_handlers.c:308-330`).
   Quickshell also always passes a directory, so configs in the vendor directory (`/usr/lib/pam.d`) are never found, and it
   refuses to start if the file is not in the named directory (`qml.cpp:38-45`).
10. **Default service `login`.** It runs the console login stack, which can include modules that make no sense for a lock
    screen. A dedicated service file is safer.
11. **Abort skips PAM's failure delay.** Killing the child during the delay allows an immediate retry. Rate limiting must
    come from PAM (`pam_faillock`) or the shell.
12. **Unlocking is a script decision.** `completed(Success)` is only a signal; a script bug can unlock on failure.

**Suggested PAM design for Minnow**
- `minnow-auth`: a small executable linking only libpam, spawned (not forked) when an attempt starts, gone when it ends.
- `posix_spawn` with one `SOCK_SEQPACKET` socketpair; every other fd closed; everything `CLOEXEC`.
- In the helper: core dumps off, `PR_SET_PDEATHSIG`, locked buffer, clear after use, a length cap (PAM's limit is 512 bytes).
- In the shell: password held in a native buffer owned by the input widget, cleared on submit, cancel and timeout.
- State machine with explicit `prompt` and `checking` states; an answer is accepted only once per prompt.
- Fail closed: a Lua error, a helper crash or a timeout never unlocks. Better, `lock:unlock()` requires the success
  object that only the native auth code can create.
- Run the lock screen as its own Minnow process, so a bug in the user's bar cannot take the lock screen down.

Note: a search of Seaside for `session_lock` finds nothing, so it does not appear to implement `ext-session-lock-v1`
yet. A Minnow lock screen could not work on it until that is added.

### 5.2 Polkit

1. **The request queue does not queue.** Activating a request pops it from the queue (`agentimpl.cpp:137-138`), and a new
   request is activated whenever the queue length becomes 1 (`:109-113`), without checking for an active flow. A second
   request therefore replaces the first dialog. When either flow completes, `finishAuthenticationRequest` tears down
   whichever is current (`:168-181`), and a request can be destroyed without ever being answered. The daemon calls the
   agent with no timeout (`ext:polkit/.../polkitbackendinteractiveauthority.c:2700`), so the waiting app can hang. This
   contradicts the module docs (`module.md:27-29`). (by reading)
2. **Endless retry when the helper fails without prompting (by reading).** Any failure immediately starts a new session
   (`flow.cpp:143-147`), with no delay or limit. A helper that fails at once (locked account, broken PAM config, missing
   privileges) gets restarted in a loop. If starting it fails synchronously, `completed` fires inside `initiate()`
   (`ext:polkit/.../polkitagentsession.c:671-675,701-702`) and the retry becomes unbounded recursion.
3. **Changing identity reports a false failure.** Cancelling the old session synchronously emits `completed(false)`, which
   sets `failed`, emits `authenticationFailed` and starts a session; `setSelectedIdentity` then starts another
   (`flow.cpp:41-50,143-147`).
4. **Retrying frees the session inside its own callback** (`flow.cpp:99,146`). In libpolkit before 128 this pattern can
   be a use-after-free, fixed in
   [polkit 6f3cec7](https://github.com/polkit-org/polkit/commit/6f3cec7f1cfd2b0a686ce53e97e5351c80fe4f32).
5. **The success signal arrives after the flow is gone.** `isCompleted` changes first, which clears `agent.flow`
   (`flow.cpp:129-136`, `agentimpl.cpp:174-176`); `authenticationSucceeded` is emitted afterwards. A handler bound to
   `agent.flow` has probably lost its target by then (inferred). `AuthFlow` is declared retainable (`flow.hpp:16`) but is
   destroyed with plain `deleteLater`, so retaining it for a closing animation does not work.
6. **Leaks one `GTask` per request.** Created at `listener.cpp:161`, completed at `:217-227`, never unreferenced.
7. **Registration has no retry.** polkit allows one agent per session
   (`ext:polkit/.../polkitbackendinteractiveauthority.c:2849-2857`). If another agent is running, Quickshell logs a warning
   and `isRegistered` stays false (`agentimpl.cpp:101-104`); scripts get no reason.
8. **Docs mismatches:** the default path is documented as `/org/quickshell/Polkit` (`qml.hpp:35`) but is
   `/org/quickshell/PolkitAgent` (`qml.cpp:18`); docs mention `@@state`, `@@message` and `@@iconName` on `PolkitAgent`,
   which are not there (`qml.hpp:43-44,69`).

**Doing it without glib is proven.** NetworkManager's nmcli registers over D-Bus and speaks to the helper itself
(`ext:nm/src/libnmc-base/nm-polkit-listener.c:244-272,437-487`), and [soteria](https://github.com/imvaskel/soteria) does
the same in Rust with zbus. Neither may be copied into Minnow without checking licences (GPL-2.0-or-later, Apache-2.0).
What is needed:
- `RegisterAuthenticationAgentWithOptions` on `org.freedesktop.PolicyKit1`, with a `unix-session` subject. Take the session
  ID from logind; a shell started as a systemd user service is not inside a session, so fall back to the user's graphical
  session, as libpolkit does (`ext:polkit/src/polkit/polkitunixsession-systemd.c:459-476`).
- Export `BeginAuthentication(action, message, icon, details, cookie, identities)` and `CancelAuthentication(cookie)`.
  Keep the `BeginAuthentication` reply pending until done.
- Accept these calls only from the current owner of `org.freedesktop.PolicyKit1`.
- Re-register when polkitd restarts (watch the name owner).
- Helper: connect to `/run/polkit/agent-helper.socket`, send `username\n` then `cookie\n`; if there is no socket, spawn
  `polkit-agent-helper-1 username` and send `cookie\n`. Support both: on this machine the helper is not setuid, so only the
  socket works.
- Read lines: `PAM_PROMPT_ECHO_OFF`, `PAM_PROMPT_ECHO_ON`, `PAM_ERROR_MSG`, `PAM_TEXT_INFO` (text is C-escaped), then
  `SUCCESS` or `FAILURE`. Answers are one line: reject newlines, cap at 510 bytes
  (the helper reads into a 512-byte buffer that must also hold the newline and terminator).
- The process that opened the socket must stay alive until `SUCCESS`, and run as the same user as the agent
  (`ext:polkit/src/polkitbackend/polkitbackendauthority.c:1215-1240`).
- Limit retries and add a short delay when a session fails without having prompted.

### 5.3 greetd

1. **Socket errors are never seen.** `onSocketError` exists (`connection.cpp:158`) but is never connected; only `connected`
   and `readyRead` are (`:45-46`). If the connection fails or drops, `createSession` just records the wish (`:133-137`)
   and the greeter waits forever with no error. `available` only means the variable is set, and is a constant (`qml.hpp:19`).
2. **A late reply can still hit the wrong session (by reading).** For info messages the empty reply is sent *after* the
   script's handler runs (`connection.cpp:240-244`), with no check that the session is still the same. If the handler
   cancels and starts a new login, the empty reply answers the new session's first prompt.
3. **Retrying inside `authFailure` is ignored.** The state is still Authenticating when the signal fires (`:222-224`), so
   `createSession` returns early (`:108`) and the session is then cancelled.
4. **Missing change signal.** `launch()` sets `Launching` without emitting `stateChanged` (`:92`).
5. **Inactive is announced twice** after an auth error (`:131` and `:231`).
6. **Stale-session recovery depends on greetd's exact English text** (`:213`).
7. Passwords go through `QString`, `QJsonObject` and `QByteArray`, never cleared. They are censored in debug logs
   (`:258-267`), a good habit to copy.

*Minnow: one pending request at a time, each with its own completion handler. That single rule removes traps 2 and 3 and
the bug fixed in 5c4f4c7.*

### 5.4 UPower and power profiles

1. **No reaction to daemon restarts.** Neither service watches the bus name. PR
   [#1624](https://github.com/quickshell-mirror/quickshell/pull/1624) (open when checked) reports `PowerProfiles` staying dead
   when the daemon appears after startup. UPower has the same shape (`core.cpp:44-54`).
2. **Failed profile changes are not rolled back.** The new value is shown before the write (`powerprofiles.cpp:124-125`),
   and an error is only logged (`dbus/properties.cpp:286-292`), so the UI can show a profile that is not active.
3. **Removed devices leak.** `onDeviceRemoved` drops the device from the lists but never deletes it (`core.cpp:117-129`), so
   each headset reconnect leaves an object and its D-Bus subscription behind.
4. **Units are inconsistent.** `percentage` is 0-1 (`device.cpp:114-116`) but `healthPercentage` is 0-100 (the raw
   `Capacity`, `device.hpp`). The docs do not say so for either.
5. **The sign of `changeRate` is documented wrongly.** Quickshell says positive when charging; UPower's docs say positive
   when discharging, and its Linux backend takes the absolute value
   (`ext:upower/src/linux/up-device-supply-battery.c:475-486`). Use `state` for direction.
6. **`PerformanceDegradationReason.toString(None)` returns "Invalid"** (`powerprofiles.cpp:34-40`).
7. **One unknown profile name rejects the whole list** (`powerprofiles.cpp:180-186`). Skip unknown entries instead.
8. **UPower can be slow after resume** ([#210](https://github.com/quickshell-mirror/quickshell/issues/210)): the maintainer
   attributes it to UPower. A script cannot fix it.
9. **Desktops without a battery** still have a display device; check `IsPresent`.

---

## 6. Lua API notes

What makes the QML API hard to document or generate:
- Prompt state is spread over four separately changing properties plus a signal. If two prompts have the same text and
  flags, only `pamMessage` fires (`pam/qml.cpp:215-235`), so handlers on the property signals miss the second prompt.
- PAM, polkit and greetd do the same thing with three vocabularies: `responseVisible` / `responseVisible` /
  `echoResponse`, `respond` / `submit` / `respond`, `error` as a signal in two and a flag in the other.
- `active = true` starts a side effect; the order of `error` then `completed(Error)` must be memorised.
- Percentages have two scales, and `onBattery` reads like a signal handler name in QML.

One conversation shape for all three:

```lua
local auth = minnow.auth.start {
  service = "minnow",                       -- /etc/pam.d/minnow
  on_prompt = function(p)                   -- called once per prompt
    -- p.text, p.secret (hide input), p.message, p.is_error
    label.text = p.text
    input:focus()
  end,
  on_result = function(r)                   -- called exactly once
    -- r.status: "ok" | "failed" | "locked_out" | "cancelled" | "error"
    -- r.reason: text for "error"
    if r.status == "ok" then lock:unlock(r) end
  end,
}
input.on_submit = function() auth:answer(input) end   -- passes the native buffer, not a string
auth:cancel()
```

- `auth.state` is one of `"prompt"`, `"checking"`, `"done"`. Answering outside `"prompt"` is an error with a clear message.
- **Passwords must not become Lua strings.** Lua strings are immutable and garbage collected, so they cannot be cleared.
  The input widget owns the buffer and exposes only its length and changes. `answer()` may accept a plain string only when
  `p.secret` is false.
- Polkit: `minnow.polkit.agent { on_request = function(req) ... end }`, where `req` uses the same `on_prompt` and
  `on_result`, plus `req.message`, `req.action_id`, `req.icon` and `req.users`. Queueing is internal.
- greetd: `greeter.login { user = ..., on_prompt = ..., on_result = ... }`, then `greeter.launch { cmd = {...}, env = {...} }`.

Battery and profiles:

```lua
local bat = minnow.battery                  -- subscribes on first use
bat.present, bat.percent                    -- boolean, 0-100
bat.state                                   -- "charging" | "discharging" | "full" | "empty" | "pending" | "unknown"
bat.time_left                               -- seconds, or nil when unknown
bat.warning                                 -- "none" | "low" | "critical" | "action"
bat:on_change(function(b) ... end)

minnow.power_profile.set("balanced", function(ok, err) ... end)
```

- Use `nil` for unknown instead of UPower's 0, one percent scale everywhere, and string values instead of integer enums.
- Say in the docs which daemon each module needs, and give `available` plus a reason when it is missing.

## Not verified
- No bug here was reproduced at runtime.
- I did not read the shared D-Bus property header fully, the session-lock module or the crash handler (other agents' areas).
- GitHub issue searches were cut short by API rate limits; polkit and PAM issues were not searched on the tracker.
- The memory table is library load cost only, not the cost of a running D-Bus client or agent.
- Whether Qt ignores SIGPIPE in a given Quickshell run, and whether glib-less Qt silences the polkit agent, are inferences.
