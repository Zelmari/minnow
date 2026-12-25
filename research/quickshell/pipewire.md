# Quickshell teardown: `src/services/pipewire`

Paths without a prefix are relative to `src/services/pipewire/` in the Quickshell clone (commit 9b0f339).
All 21 source files (4,493 lines including CMake/module.md) were read in full.

`PW:` = PipeWire source, tag 1.6.12 (the version installed on this machine) unless marked `master` (3181412).
`WP:` = WirePlumber master. Both cloned to `/tmp/claude-1000/s/053150058909/scratchpad/ref-pipewire/`.

Nothing was built or run. CPU and RAM were not measured. Wakeup rates are arithmetic from PipeWire's defaults,
cross-checked against rates users reported in public issues.

---

## 1. What it does

External interface: `libpipewire-0.3`, native protocol, over `$PIPEWIRE_RUNTIME_DIR` or `$XDG_RUNTIME_DIR` / `pipewire-0`.
It also depends on WirePlumber behaviour: the `default` metadata object, target linking and suspend policy.
QML module: `Quickshell.Services.Pipewire`. Build switch: optional, needs `libpipewire`.

| Component | User-facing API | PipeWire object behind it |
|---|---|---|
| `Pipewire` singleton (qml.hpp:56) | `nodes`, `links`, `linkGroups` (models); `defaultAudioSink/Source` (read-only); `preferredDefaultAudioSink/Source` (writable); `ready` | registry + `default` metadata |
| `PwNode` (qml.hpp:270) | constant: `id name description nickname isSink isStream type audio`; needs bind: `properties`, `ready` | `PipeWire:Interface:Node` |
| `PwNodeAudio` (qml.hpp:220) | `muted`, `volume` (average), `volumes[]`, `channels[]`. All need bind | node `Props` param, or device `Route` param |
| `PwLink` (qml.hpp:350) | `id target source state`. One per channel | `...:Link` |
| `PwLinkGroup` (qml.hpp:388) | `target source state`. One per node pair, made up client-side | none |
| `PwNodeLinkTracker` (qml.hpp:175) | `node`, `linkGroups` (monitors excluded) | none |
| `PwObjectTracker` (qml.hpp:437) | `objects: []`. Binds everything in the list | `pw_registry_bind` / `pw_proxy_destroy` |
| `PwNodePeakMonitor` (peak.hpp:21) | `node enabled peaks[] peak channels[]` | `pw_stream` capture |
| `PwNodeType`, `PwAudioChannel`, `PwLinkState` | enums + `toString` | n/a |
| Internal: `PwDevice`, `PwMetadata`, `PwDefaultTracker`, `PwConnection`, `PwCore`, `PwRegistry` | not exposed | `...:Device`, `...:Metadata`, core, registry |

Not available at all: moving a stream to another output, card profiles (A2DP/HFP), ports (speakers/headphones),
latency, camera/screen-share detection.

---

## 2. How it works

### 2.1 Connection and event loop
- Lazy: `PwConnection::instance()` is created on first use from QML (connection.cpp:136). A config that never touches audio never connects.
- One `pw_loop`. Its epoll fd goes into Qt's loop through a `QSocketNotifier` (core.cpp:87-90); each activation runs
  `pw_loop_iterate(loop, 0)` once and emits `polled` (core.cpp:127-134). **Single-threaded, no locks, no polling timer.** This is the right shape for Minnow.
- `pw_context_new` is called with null properties (core.cpp:60), so the stock `client.conf` applies. That loads seven modules
  (rt, protocol-native, client-node, client-device, adapter, metadata, session-manager).

### 2.2 Reconnection
- Core error -> `fatalError` -> **queued** to the next loop turn, so the connection is not freed inside its own callback (connection.cpp:110-115).
- Teardown order: defaults, registry (metadata, links, nodes, devices), core (connection.cpp:117-125).
- Retry once immediately, then watch the runtime directory with inotify and retry on *any* change in it (connection.cpp:61-62, 91-99, 127-134).
- No reconnect if `PIPEWIRE_REMOTE` is set (connection.cpp:52).
- If the *first* connect fails there is no retry at all unless `QS_PIPEWIRE_IMMEDIATE_RECONNECT=1` (connection.cpp:26-30).

### 2.3 Registry
- Every global is announced; four types are kept: Metadata, Link, Node, Device (registry.cpp:211-239). Ports, clients, modules, factories are dropped, but their events still wake the process.
- Each kept global becomes a `QObject` even if nobody looks at it, and nodes/links/groups each get a second QML wrapper once `Pipewire` is used (qml.cpp:47-71).
- **Two-step ready**: sync 1 = all globals received; that binds `default` metadata; sync 2 = metadata values received; then `ready` (registry.cpp:177-193).
- Link groups: linear search over all groups per link (registry.cpp:257-266).

### 2.4 Why binding is explicit, and what it saves
A registry global carries only a short whitelist of properties. For a node: name, description, nick, `media.class`,
`device.id`, `application.name`, category, role, priorities (PW: impl-node.c `global_keys`). **No volume, mute, state, `media.name` or icon.**

Binding creates a client proxy and a server-side resource. The server then sends the full property set and the parameter list,
and pushes an event for every later change. Quickshell's cost per bound audio node:
1. bind + add listener (registry.cpp:67-71, node.cpp:105-111), plus the parent device if there is one;
2. `info` event -> rebuild the whole property map (node.cpp:215-256);
3. `enum_params(Props)` -> parse volumes (node.cpp:313-342);
4. `core sync` round trip to know it is `ready` (node.cpp:262-275).

After that, each volume change costs an info event, another `enum_params` and a reply. An unbound node costs none of this.
On a machine with many streams, explicit binding saves one property map per node, about two round trips per node at startup, and
**all wakeups from nodes that are not on screen**. The saving is real; the problem is only that the *user* has to manage it.

Mechanics: refcounted (registry.cpp:57-65). `PwObjectTracker.setObjects` refs the new list before unreffing the old one to avoid
unbind/rebind churn (qml.cpp:443-461). `default` metadata is bound automatically (defaults.cpp:64). Peak monitors bind their node themselves (peak.cpp:344). `PwNodeLinkTracker` does not bind anything.

### 2.5 Volume: node Props vs. device Route
This is the hardest part of the module. Two places can hold a volume:

- **Node `Props`** (`channelVolumes`, `mute`): software volume. Correct for app streams and virtual devices.
- **Device `Route`** (`props` inside the active route): the card's volume. Correct for hardware. WirePlumber saves it (`save=true`, device.cpp:231).
  Writing Props on a hardware node instead gives values that disagree with `pavucontrol` and are lost on reboot or VT switch (commit c60871a).

Rule used now (node.hpp:253-257): use the Route if the node has a `device.id`, is not pro-audio, has `card.profile.device`, **and**
the device really has a route for that index. Otherwise use node Props. When the Route is used, reads come from it too and node Props updates are ignored (node.cpp:333-338).

PipeWire's own Pulse server uses a simpler equivalent: card exists and has an active port for this device -> Route, else node (PW: pulse-server.c `do_set_volume`).

**Curve.** PipeWire stores linear gain. Users expect a cubic slider. Read = `cbrt(linear)`, write = `v^3`
(node.cpp:583-586, 524-527; device.cpp:166-169). Pulse uses the same curve, so the numbers match `pavucontrol`. `volumeStep` is already in the cubic domain (PW: acp.c, `1 / n_volume_steps`), so comparing it with cubic values is right.

**Average volume** (node.cpp:431-455): reading = mean of channels; writing = scale all channels by `new / old`. If the old average is 0, all channels get the same value, so **left/right balance is lost once volume reaches 0**. There is no upper clamp; with uneven channels, setting `1.0` pushes the louder channel above 100%.

**Write flow control for devices** (node.cpp:483-519, 544-557):
- After a device write, further writes are held and only the latest is kept until the device answers.
- Changes smaller than `volumeStep` are not sent, because the device would send no reply and the queue would wait forever.
- `mVolumes` (what the UI sees) is updated optimistically even when nothing is sent; `mServerVolumes` holds the true value. Small scroll steps therefore add up until they cross the step.

### 2.6 Defaults
- Object: metadata named `default`. Keys: `default.audio.sink|source` (in use) and `default.configured.audio.sink|source` (user preference). Value: `{"name": "<node.name>"}`, type `Spa:String:JSON` (defaults.cpp:76-113).
- Read the first pair, write the second pair (commit 931aca5). WirePlumber decides the actual default.
- Name and node arrive in either order, so both paths resolve: on metadata (defaults.cpp:115-116) and on node added (defaults.cpp:119-138).
- `defaultAudioSink` can be null for a moment while switching (qml.hpp:95-96).
- Writing needs W+X permission on the metadata object (metadata.cpp:59-61).

### 2.7 Links
- One PipeWire link per channel; groups merge them by (output node, input node) (link.cpp:165-172).
- A group binds only one member link to learn its state (link.cpp:131-140).

### 2.8 Peak monitor
- Opens an F32 capture `pw_stream` with `stream.monitor=true`, `target.object=<serial>`, and `stream.capture.sink=true` for sinks (peak.cpp:93-101).
- No `RT_PROCESS` flag (peak.cpp:125-128). PipeWire then runs the node **on the main loop** (`node.loop.class=main`, `node.async=true`; PW: stream.c:2095-2098). So capture, format conversion, peak scan and QML signals all run on the UI thread, once per audio cycle.
- Per buffer: scan every sample for the per-channel maximum, `cbrt`, divide by node volume if the volume is software, emit up to two signals (peak.cpp:244-321).
- No decay, smoothing, rate limit or frame alignment.

---

## 3. Every PipeWire workaround, with its reason

| # | Workaround | Reason | Where |
|---|---|---|---|
| 1 | `pw_loop_enter/leave` around the connection's life | Newer PipeWire refuses to iterate a loop nobody entered (`-EPERM`, seen in PW `master` loop.c `loop_iterate`; 1.6.12 has no such check); connecting failed | core.cpp:58, 108 |
| 2 | `-ENOENT` core errors ignored | Documented as fatal, but they are not. Authors did not know the cause. It is a race: the client binds or uses an object the server has just removed (PW: impl-core.c `error_no_id`) | core.cpp:149-156 |
| 3 | Fatal error handled on the next loop turn | Destroying the core inside its own callback is unsafe | connection.cpp:110-115 |
| 4 | inotify on runtime dir | No "server is back" event exists | connection.cpp:80-100 |
| 5 | Sync result is the *return value*, not the argument | `pw_core_sync` ignores the passed seq | core.cpp:136-139 |
| 6 | Two syncs before `ready` | Metadata values only arrive after binding, which only happens after sync 1 | registry.cpp:180-190 |
| 7 | Bind device before node | Requests are ordered; route data must arrive before node Props | node.cpp:106-108 |
| 8 | Device Route instead of node Props | Wrong values vs. Pulse; not saved across reboot/VT switch | commit c60871a |
| 9 | *Read* from Route too | Node does not report every device change | commit 95d0af8, node.cpp:333 |
| 10 | Pro-audio profile -> node Props | Pro-audio nodes have no usable routes | commit ea79eac |
| 11 | No `card.profile.device` -> node Props | Bluetooth streams and similar have a device but no route index | commit 41828c4 |
| 12 | Device has no routes at all -> node Props | Some outputs expose a device with no Route param | commit afbc5ff |
| 13 | Cache last route volumes per device | Second node on an already bound device gets no initial event | commit a00ff03, node.cpp:304-311 |
| 14 | One device write in flight, latest wins | Dragging a slider flooded devices | commit 79b22af |
| 15 | Skip changes below `volumeStep` | No reply -> queue stuck forever. First fixed with a constant 0.0001, which was wrong for coarse devices | commits f6ad617, 9662234 |
| 16 | No step reported -> always send | Some routes omit `volumeStep` | commit 25da30d |
| 17 | Route list double-buffered, stale entries dropped after the poll | Route replies come one at a time with no "end of list" | device.cpp:124-161 |
| 18 | Default channel map by channel count | pipewire-pulse stopped sending `channelMap` for some clients | commit 783c953, node.cpp:598-635 |
| 19 | Reject updates where volume count differs from channel count | Users index both arrays together | node.cpp:345-354 |
| 20 | Null metadata key ignored | Key is null when a whole subject is cleared; it crashed | commit 8e40112, defaults.cpp:75 |
| 21 | Use effective, not configured, default for reads | Configured key is often unset; headphones unplug lost the device | commit 931aca5 |
| 22 | Targeted signal disconnects for default nodes | One node can be both default and configured default; blanket disconnect -> use after free | commit 13fe9b0 |
| 23 | Wrapper destroyed before the node | User callbacks fired between the two destructors and touched freed memory (3 crash reports) | commit 91dcb41, qml.cpp:20-28 |
| 24 | Hide `media.category` Monitor/Manager streams from link tracker | Level meters showed up as "apps using the mic" | commit eecc2f8 |
| 25 | `target.object` = serial, falling back to id | Ids are reused; serials are not | peak.cpp:89-90 |
| 26 | Peak divided by software volume | App stream audio is captured after its volume is applied | peak.cpp:279-314 |
| 27 | Peaks zeroed when stream pauses | No more buffers arrive, so the meter would freeze | peak.cpp:184-197 |

---

## 4. Cost

### 4.1 Idle (no meter)
- No timers. Wakes only on PipeWire events. Good.
- Every global event on the system wakes the process, including ports and clients that are ignored. Starting one app's audio = a short burst.
- Wasted work found:
  - Every `info` with the params flag re-requests Props, even if a different param changed (node.cpp:314-327). PipeWire's own tools compare flags first (`pw_node_info_merge`, `params[i].user`; PW: manager.c, pw-dump.c).
  - Property map rebuilt in full on any property change (node.cpp:215-256), and copied again on every QML read (qml.cpp:344-351).
  - Each bind adds another `synced` connection that is never removed (node.cpp:264). Opening and closing a mixer grows the list.
  - `PwDevice::polled` rescans routes on **every** loop iteration once the staging list is non-empty; it is never cleared after use (device.cpp:148-162). With a peak meter running, that is every audio cycle, per bound device.
- During an outage, every change in `$XDG_RUNTIME_DIR` builds and destroys a full `pw_context`, reloading config and modules (connection.cpp:127-134, core.cpp:42-93).

### 4.2 Dependencies (file sizes on this machine, disk not RSS)
- `libpipewire-0.3.so` 851 KB, linking only libc and libgcc. Small and clean.
- Modules from default `client.conf` total about 731 KB: session-manager 162, client-node 149, protocol-native 227, client-device 68, metadata 55, adapter 35, rt 35. `module-rt` is the only one of these that links libdbus.
- `libspa-audioconvert.so` 913 KB, only needed for a stream (peak meter).
- `libpulse.so` 335 KB + `libpulsecommon` 531 KB, but it drags in libsndfile, FLAC, Vorbis, Opus, mpg123, LAME, xcb, dbus. **Heavier than libpipewire.**
- `libwireplumber` 652 KB plus GLib/GObject. Not needed.
- Trim: `client.conf` lets a client switch modules off through context properties: `module.rt`, `module.client-device`, `module.session-manager`, `module.adapter`, `module.client-node` = `false`. Without a meter, only protocol-native and `module.metadata` are needed; the metadata module holds the client-side protocol code for the `default` object (PW: module-metadata.c:328). *(Read from config and source; not tested.)*
- No audio thread is started just by connecting in 1.6.12: data loops start only when a node asks for one (PW: context.c:281-292, 583, 777), and Quickshell's meter uses the main loop.

### 4.3 The peak meter
Wakeups on the UI thread = sample rate / quantum. PipeWire defaults: 48000 Hz, quantum 1024, max 2048, min 32 (PW: settings.c).

| Quantum in effect | Wakeups/s on UI thread, per meter |
|---|---|
| 2048 | 23 |
| **1024 (default)** | **47** |
| 256 (typical game/call) | 188 |
| 64 (low-latency audio) | 750 |

The app with the lowest latency sets the quantum; Quickshell sets no limit of its own.
Independent check: users report one log line per buffer at "about 45 lines/s"
([quickshell #1196](https://github.com/quickshell-mirror/quickshell/issues/1196)) and 199 in five seconds
([PR #1147](https://github.com/quickshell-mirror/quickshell/pull/1147)).

CPU per cycle: PipeWire's in-process converter, then one pass over 1024 x channels floats, two or three heap-allocated vectors, a `dynamic_cast`, then up to two QML signals. **The scan is trivial; the cost is the wakeup plus the script and repaint it triggers**, up to 47 repaints/s at default settings. Not measured.

Hidden cost: the stream does not set `node.passive`. In PipeWire a non-passive link makes its peer run (PW: context.c `collect_nodes`). So **an open meter keeps the sound card running in silence** and stops WirePlumber's idle suspend (5 s default, WP: suspend-node.lua:133). PipeWire's Pulse server sets `node.passive` when a client asks not to block suspend (PW: pulse-server.c:2139-2140). *(Derived from source, not measured.)*

Cheaper design available: `stream.monitor=true` already turns on PipeWire's peak resampler (PW: stream.c:2190), which outputs peaks instead of samples when the stream asks for a lower rate. Quickshell asks for no rate, so it receives the full 48 kHz.

---

## 5. What a slider and a mixer need at minimum

**Volume slider + mute for the default output:** five proxies, zero idle wakeups.
1. core, 2. registry, 3. `default` metadata, 4. the default sink node, 5. its device.
Per unbound sink, keep a small plain struct: id, serial, name, description, class, device id.
No links, ports, clients or property maps. Rebind 4 and 5 when `default.audio.sink` changes.

**Mute key / OSD only:** the same five.

**Per-app mixer:** the above, plus one bound node per `Stream/Output/Audio`, **only while the mixer is visible**.
- Bind is needed for volume, mute, `media.name` and icon. `application.name` and `node.name` are already in the global, so the list can be drawn before binding. Quickshell does not expose that; `application.name` is only in `properties`, which needs a bind.
- Streams normally use node Props, so no device is bound.
- **Links are not needed** unless the UI shows which output each app is using.
- "Move app to output X" = write `target.object` (serial) for the stream's id on `default` metadata; PipeWire's Pulse server writes it together with the older `target.node` (PW: pulse-server.c:4891-4897). Quickshell cannot do this: it always writes subject 0 (metadata.cpp:74).

**Mic-in-use indicator:** count `Stream/Input/Audio` nodes that are not monitors. No bind for presence; bind for running state.

---

## 6. Verdict

| Component | Verdict | Reason |
|---|---|---|
| Native libpipewire client in one loop | **KEEP** | One fd, one thread, no polling, tiny dependency |
| Context setup | **CHANGE** | Switch off unused modules; add stream modules only for a meter |
| Reconnect | **CHANGE** | Always on, including first connect. Only `id == core && res == -EPIPE` is fatal. Check for the socket name before building a context |
| Registry | **CHANGE** | Plain structs for audio nodes only; `QObject` pair per global is waste. Links only on request |
| Refcounted binding | **KEEP** the mechanism, **CHANGE** who drives it | Bind while something is subscribed; user never sees it |
| `PwObjectTracker` | **STRIP** | Exists because binding leaks into the user API |
| Volume/mute with Route + Props | **KEEP** logic (rewritten) | Hard-won; every row in section 3 is a real bug report |
| Per-channel `volumes[]` | **KEEP**, secondary | Needed for balance; most configs use one number |
| Average volume | **CHANGE** | Remember balance across 0; clamp to a documented maximum |
| Default sink/source | **KEEP** | Core feature. One property with read = effective, set = preferred |
| Property map | **CHANGE** | Extract the few useful fields; raw lookup by key on request |
| `links`, `linkGroups`, `PwNodeLinkTracker` | **LATER** | Patchbay use only. `stream.output` covers mixers |
| Peak monitor | **CHANGE** | Low-rate peaks, passive, frame-aligned, opt-in |
| Move stream, card profile, ports | **LATER** (move stream early) | Quickshell lacks them; users shell out to `pactl`/`wpctl` |
| Video nodes | **LATER** | Only for a camera/screen-share indicator |
| Channel-name enum (40 values) | **STRIP** | Use strings `"FL"`, `"FR"`, `"AUX0"` |

---

## 7. Traps

### Bugs in Quickshell, confirmed by reading
1. **Crash when PipeWire dies while nodes are tracked.** `PwRegistry::reset` nulls the registry proxy, then destroys nodes; that updates `nodes`, re-runs QML bindings, and `PwObjectTracker` binds a not-yet-destroyed node through the null registry (registry.cpp:142-162, 67-71). Reported from a real Bluetooth profile switch, [omarchy-pkgs #1261](https://github.com/omacom/omarchy-pkgs/pull/1261). Unfixed in this commit.
2. **Any non-ENOENT error resets everything** (core.cpp:153-160), whichever object it concerns. PipeWire also sends `-ESTALE` for the same bind race when an id was reused (PW: context.c:935, impl-core.c:59-63), which Quickshell treats as fatal. PipeWire's own programs quit only on `id == PW_ID_CORE && res == -EPIPE`.
3. **Devices are never removed** (registry.cpp:242-255 has no device branch). Each USB or Bluetooth reconnect leaks one; a reused id replaces the map entry and orphans the old object.
4. **Peak meter fails on AUX channels.** Stream negotiates FL/FR, node reports AUX0, no match, buffer dropped, critical log line per buffer (peak.cpp:286-300). One user got a 3 GB log that filled `/run/user/1000` ([#1196](https://github.com/quickshell-mirror/quickshell/issues/1196), open).
5. **Link tracker gives up on the first monitor**: `return` where `continue` was meant (qml.cpp:216). The list keeps the previous node's links and no signal fires.
6. **Link group re-tracking does not ref the new link** (link.cpp:180-184). State stops updating, and the later `unref` underflows the counter (registry.cpp:62-65), so that link never binds again.
7. **A playback stream can be set as default sink**: `testFlags(AudioSink)` also matches `Audio|Sink|Stream` (defaults.cpp:142).
8. **`objectsChanged` is not emitted on assignment** (qml.cpp:443-461).
9. **Volume wait can still hang**: a write that changes nothing (clamped, or route changed meanwhile) gets no reply; there is no timeout (node.cpp:508-509). *(inferred)*
10. **Null metadata key means "all keys cleared"** but is ignored, so stale defaults stay (defaults.cpp:75).
11. **Bad `card.profile.device` still sets route 0** (node.cpp:233-240).
12. **Virtual sink peaks read too high** *(inferred)*: Quickshell divides by node volume (peak.cpp:282), but sink monitor ports carry the raw signal unless `monitor.channel-volumes=true` (PW: audioconvert.c:4070, pipewire-props(7)).

### PipeWire facts Minnow must handle
- Ids are reused. Key saved references on `object.serial` or `node.name`.
- Objects vanish at any time. Lua must hold handles that go dead safely, never raw pointers. Quickshell users get segfaults from stale nodes in repeaters ([omarchy #12658](https://github.com/omacom/omarchy/pull/12658)).
- `media.class` needs prefix matching. Exact matching (node.cpp:134-150) misses `Audio/Source/Virtual` (PW: manager.c:971), so virtual mics become `Untracked` with no `audio`. `Stream/Input/Video` is missed too.
- A capture stream without `stream.monitor=true` can switch a Bluetooth headset to call mode (WP: autoswitch-bluetooth-profile.lua:303).
- Metering a mic opens the mic: the source runs, and other shells may show an "in use" indicator.
- WirePlumber can restart alone. Core stays up; metadata and device nodes disappear and return.
- `node.description` can change after creation; Quickshell treats it as constant (qml.hpp:282).
- First-start race: Minnow may start before PipeWire on systems without socket activation.

---

## 8. Lua API notes

### What confuses people in the QML API
- "Invalid unless bound" is repeated on seven properties (qml.hpp:225-240, 306, 363, 398). An unbound volume silently reads `0`; a write logs an error; a write after bind but before `ready` is dropped silently (node.cpp:473).
- `isSink` is documented as "accepts audio input" but is **true for playback streams**, which output audio (node.hpp:132, qml.hpp:287-289).
- The doc comments for `AudioSink` and `AudioSource` have their media classes swapped, and both say `Video/...` (node.hpp:113-122). An AI agent will copy that.
- Two default properties, four concepts: `defaultAudioSink` is read-only, `preferredDefaultAudioSink` is what you set.
- `peak` is cube-rooted, sent only on change, with no decay. One user found it "read hot, decayed almost instantly and froze on silence" ([kashw2/nixos #680](https://github.com/kashw2/nixos/pull/680)).
- Volume scale (cubic) is not stated in the docs.

### Suggested shape (sketch, names open)
```lua
local audio = require("minnow.audio")

-- Default output. Handle follows the current default; never nil once ready.
audio.output.volume            -- 0.0..1.0, cubic, same number as pavucontrol; nil if no device
audio.output.muted
audio.output:set_volume(0.5)   -- clamps to audio.max_volume (default 1.0)
audio.output:change_volume(0.05)
audio.output:set_muted(true)

audio.outputs()                -- list of devices
audio.set_default_output(dev)  -- sets the preference; WirePlumber decides

-- Per-app mixer. Binds while subscribed, unbinds when the widget goes away.
audio.streams:subscribe(function(list)
  for _, s in ipairs(list) do print(s.app, s.title, s.icon, s.volume) end
end)
stream:move_to(dev)

-- Meter. Costs wakeups while alive, so it must be created and is stopped with its widget.
local m = audio.meter(audio.output, { fps = 30, decay = 0.8 })
```
Rules worth documenting on the first page:
- Units, range and curve on every number.
- Dead handle: reads return `nil`, writes return `false, "gone"`. Never a crash.
- Before ready: writes are queued, not dropped.
- Say what each call costs ("subscribing to streams binds each one").

---

## 9. Suggested Minnow implementation

1. One `pw_loop` fd in Minnow's epoll loop. Enter once per connection. **Seaside already does this** in MIT C++23, including `default` metadata, errors and null-key handling: `/home/zelmari/Projects/seaside/src/session_pipewire.cpp`. Best starting point.
2. Connect on first `require("minnow.audio")`. Before each retry check that the socket exists; back off.
3. Fatal only on `-EPIPE` for the core id. Log and drop everything else.
4. On teardown: mark all handles dead first, then destroy proxies, then notify Lua once.
5. Merge info with `pw_node_info_merge` and re-read only params whose flags changed.
6. Route rule: device has an active route for this node's `card.profile.device` -> Route, else Props. Cubic both ways.
7. Volume writes: one in flight, latest wins, skip below step, **plus a timeout (about 250 ms)**. Commit to the server value when a drag ends.
8. Meter: `stream.monitor=true`, `node.passive=true` for outputs and streams, stream rate near the display rate, main loop, decay in C++, publish at most once per frame and only while visible. This does not remove the per-cycle wakeup, since PipeWire still schedules the node each cycle; it removes most of the script and paint work. Match channels by index, and log mismatches once.

## 10. Not verified
- No measurement of CPU, RSS or wakeups for any of this.
- Module trimming (4.2), the `node.passive` effect (4.3) and items marked *(inferred)* come from reading source, not from running it.
- Behaviour on PipeWire older than 1.6 was not checked.
- WirePlumber was read only where cited (master, not the installed 0.5.21).
- GitHub issue and PR details come from fetched summaries, not from reproducing the bugs.
