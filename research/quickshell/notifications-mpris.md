# Notifications and MPRIS

Source: Quickshell 9b0f339, `src/services/notifications` and `src/services/mpris`, all files read in full. Also read because
these depend on them: `src/dbus/properties.*`, `src/core/{retainable,imageprovider,iconimageprovider,model}.*`,
`src/core/reload.cpp`, and the reload paths in `src/core/{rootwrapper,generation}.cpp`.

Path shorthand below: `N/` = `src/services/notifications/`, `M/` = `src/services/mpris/`.

Compared against: Desktop Notifications spec 1.3 (18 Aug 2024,
https://specifications.freedesktop.org/notification/latest-single/), MPRIS 2.2
(https://specifications.freedesktop.org/mpris/latest/), and the current upstream sources of Qt 6.10, Chromium, Firefox, mako,
dunst and playerctl. Nothing was run or traced. Call counts and byte sizes are derived from the code, not measured.
"QS #n" is an issue or PR in github.com/quickshell-mirror/quickshell.

---

## Part A: Notifications

### A1. What it does

**`NotificationServer`** (`N/qml.hpp:24-141`). A QML element, but backed by one process-wide C++ singleton (`N/server.cpp:62-65`).
- Nine capability booleans plus `extraHints`. Only `body` defaults to true (`N/server.hpp:17-28`).
- `keepOnReload` (default true), `trackedNotifications` (a model), signal `notification(n)`.

**`Notification`** (`N/notification.hpp:66-237`)
- `id`, `tracked` (writable), `lastGeneration`, `expireTimeout`, `appName`, `appIcon`, `summary`, `body`, `urgency`, `actions`,
  `hasActionIcons`, `resident`, `transient`, `desktopEntry`, `image`, `hasInlineReply`, `inlineReplyPlaceholder`, `hints`.
- `expire()`, `dismiss()`, `sendInlineReply(text)`, signal `closed(reason)`.

**`NotificationAction`** (`N/notification.hpp:239-274`): `identifier`, `text`, `invoke()`.

**External interface**: session bus name `org.freedesktop.Notifications`, object `/org/freedesktop/Notifications`. Methods `Notify`,
`CloseNotification`, `GetCapabilities`, `GetServerInformation`. Signals `NotificationClosed`, `ActionInvoked`, and the non-spec
KDE signal `NotificationReplied`. `ActivationToken` is declared in the XML but nothing ever emits it
(`N/org.freedesktop.Notifications.xml:46`; no matching signal in `N/server.hpp:58-65`).

### A2. How it works

**Arrival** (`N/server.cpp:177-220`)
1. `Notify` runs on the main thread. If `replaces_id` is known, the existing object is updated in place and no `notification`
   signal fires; only property-change signals do.
2. Otherwise a new object is created and the QML handler runs synchronously, inside the D-Bus call.
3. If the handler did not set `tracked = true`, the object is deleted at once and `NotificationClosed(id, Dismissed)` is queued.
   It is queued so it reaches the client after the `Notify` reply; it used to arrive first (commit 4df562d).

**"Tracked" is really the close reason.** `isTracked()` is `mCloseReason == 0`, and a new notification starts as `Dismissed`
(`N/notification.hpp:209`, `N/notification.cpp:234`). Setting `tracked = false` closes it.

**Close order** (`N/server.cpp:100-113`): `closed` signal, remove from model, remove from id map, D-Bus `NotificationClosed`, then
`retainedDestroy()`. If QML holds a `RetainableLock`, the C++ object (with its image) lives until the lock is released
(`src/core/retainable.cpp:64-79`). This exists so exit animations have something to draw.

**Images** (`N/notification.cpp:136-170`, `N/dbusimage.cpp`)
1. Raw pixels are copied into a `QByteArray` owned by the notification, then removed from `hints`.
2. The `image` property becomes `image://qsimage/<handle>/<n>`. `<n>` increments on each replacement because Qt's image cache
   otherwise shows the old picture (commit cdaff29).
3. With no raw data, `image-path` is used: `file:` URLs unchanged, anything else as `image://icon/<value>`.
4. Raw pixels are freed only when the notification object is destroyed or replaced without image data.

**App icon** (`N/notification.cpp:128-134`): `app_icon`, else the icon of the `desktop-entry` hint's desktop file. That lookup starts the
desktop-entry database, whose constructor scans synchronously the first time (`src/core/desktopentry.cpp`, `DesktopEntryScanner(this).run()`).

**Reload** (`N/server.cpp:67-94`, `N/qml.cpp:15-30`)
- The C++ singleton, bus name and id counter survive. Once the old QML generation is fully destroyed
  (`src/core/generation.cpp:164-169`), the new server element calls `switchGeneration`.
- `keepOnReload` true: every notification is marked `lastGeneration`, untracked, and re-emitted through `notification`. The new
  handler must set `tracked` again.
- `keepOnReload` false: each gets `NotificationClosed(Expired)` and is deleted.

**Another daemon owns the name** (`N/server.cpp:115-134`): two log warnings, then retry whenever the owner disappears. Nothing is
exposed to QML, so a config cannot tell that it is receiving nothing. It never asks to replace the owner or allows being replaced.

### A3. Against the spec

| Topic | Spec 1.3 | Quickshell | Result |
|---|---|---|---|
| `expire_timeout` | ms; -1 = server decides, 0 = never | Raw int copied (`N/notification.cpp:115`), documented as **seconds** (`N/notification.hpp:83`). No timer exists. | Docs wrong by 1000x; -1 and 0 undocumented; expiry left entirely to config |
| Critical urgency | Should not auto-expire | Not handled | Left to config |
| Unknown `replaces_id` | Return value equals `replaces_id` | Allocates a new id (`N/server.cpp:187-193`) | Deviates (mako does the same, dunst follows the spec) |
| Id uniqueness | Unique within the **session** | Counter restarts at 1 per process (`N/server.hpp:76`) | Bug, see A6 |
| `CloseNotification` on unknown id | Return a D-Bus error | Silent success (`N/server.cpp:136-142`) | Minor |
| Image priority | image-data, image-path, app_icon, icon_data | `icon_data` ranks above image-path (`N/notification.cpp:137-139`) | Minor |
| Rowstride | Distance between rows, may include padding | Read, compared, discarded | Bug, see A6 |
| `ActivationToken` | Sent before `ActionInvoked` | Never sent | Clicked notifications cannot raise their app on Wayland (QS #1351) |
| `default` action | Invoked by clicking the notification | Ordinary entry in `actions` | Config must know the convention (QS #67) |
| Markup | Filter unsupported tags | Passed through raw; docs tell users to set `PlainText` (`N/qml.hpp:44-46`) | Left to config |
| Server version | A version string | Empty: `applicationVersion()` is read (`N/server.cpp:172`) but never set anywhere in `src` | Bug (QS #890) |
| Sound hints | Only if `sound` advertised | Not advertised; hints available raw | Fine |

**Inline reply** is a KDE extension, not in the spec. Quickshell treats the action's label as the placeholder
(`N/notification.cpp:188`). In KDE and Chromium the label is the button caption and the placeholder comes from the hint
`x-kde-reply-placeholder-text`. On replacement `hasInlineReply` is never reset: a repeat reply action logs a false "duplicate"
warning, its text is not updated, and dropping the action leaves the flag set (`N/notification.cpp:182-192`).

**Persistence** is only an advertised flag. Nothing is stored on disk and there is no history: it is whatever the config keeps
tracked, with no count or memory limit.

### A4. Cost

- **Idle: close to nothing.** No timers. The server is created only when a config instantiates `NotificationServer`.
- **Images dominate.** One raw image exists up to three times: the raw `QByteArray`; a full-size 32-bit CPU copy in Qt's pixmap
  cache (Qt converts RGB888/RGBA8888 to premultiplied ARGB32 and keeps it unless `QSG_TRANSIENT_IMAGES` is set, which Quickshell does not
  do); and the GPU texture. The requested size is ignored (`N/dbusimage.cpp:66-72`), so an icon drawn at 48 px still costs full size.
  Example: a 640x640 RGBA image is 1.6 MB per copy, so about 4.9 MB while shown. The raw copy stays for as long as it is in history.
- **Per notification:** a `QObject` with 14 bindable properties, a `QObject` per action, and a hints map.
- **Bus:** all signals are broadcast, so every client listening for them wakes and checks the id. dunst sends to the original client only.

### A5. Verdicts

| Component | Verdict | Reason |
|---|---|---|
| Notification server | KEEP | Core feature, near-zero idle cost |
| Start only when used | KEEP | Costs nothing if the config has no notifications |
| Nine capability booleans, `extraHints` | CHANGE | Derive from what Minnow really does. Wrong flags break clients (A6) |
| `tracked` opt-in | CHANGE | Forgetting one line silently discards everything. Keep by default |
| Expiry | CHANGE | Do it in the core: one timer for the nearest deadline |
| Image handling | CHANGE | Validate, scale once to display size, drop the raw bytes |
| Name conflict | CHANGE | Expose the state and the owner to the config |
| Reload | CHANGE | Core owns the list; do not re-announce old notifications as new |
| Activation token | CHANGE (add) | Needed for click-to-focus on Wayland |
| `Retainable` / `RetainableLock` | STRIP | Exit animations should hold a snapshot in the UI layer, not lock the object |
| `lastGeneration`, `keepOnReload` | STRIP | Unnecessary once the core owns the list |
| Raw `hints` table | KEEP | Cheap once images are removed; needed for `value`, `x-*` hints |
| Inline reply | LATER | Needs text input with keyboard focus in a popup |
| History on disk | LATER | Can be a documented Lua recipe |
| Sound | LATER | Do not advertise it until it exists |

### A6. Traps

1. **Any app can crash the shell with a bad image.** Bad sample size, channels or rowstride only log a warning, and width x height is
   never checked against the data length (`N/dbusimage.cpp:28-51`), so Qt reads past the buffer. A wrong struct shape makes libdbus abort
   (QS #1635, #1313, #1065; fix proposed in #1636).
2. **The rowstride check is backwards for RGB.** `createImage` passes no stride (`N/dbusimage.cpp:17-26`), so Qt assumes rows padded to 4
   bytes. Tightly packed RGB whose `width*3` is not a multiple of 4 passes the check and renders sheared; padded RGB (normal
   gdk-pixbuf output) triggers the warning but renders correctly. The last row may legally omit its padding.
3. **Ids restarting at 1 misroute clicks.** After a shell restart a new notification can reuse an id Chrome still remembers, and Chrome
   then acts on the click (QS #1557). Seed ids from the clock.
4. **Chromium needs both `body` and `actions`**, otherwise it does not use the server at all (`OnGetCapabilitiesResponse` in
   `notification_platform_bridge_linux.cc`). Quickshell's defaults advertise only `body`.
5. **Type tolerance.** The `urgency` hint should be a byte, but mako also accepts uint32 and int32 and names Chromium as a sender.
6. **Image files can be temporary.** Chromium passes icon paths in a per-notification temp directory. Load at arrival, not at draw time.
7. **A config with no server keeps the name.** Removing `NotificationServer` and reloading leaves the singleton owning the bus name with
   no handler, so every notification is swallowed as `Dismissed` (from code: `N/server.cpp:199-212`).
8. **Two `NotificationServer` elements conflict.** The second overwrites the first's capabilities and re-emits its notifications as
   last-generation (`N/qml.cpp:15-30`).
9. **Reload repeats popups.** A handler that ignores `lastGeneration` shows every kept notification again.
10. **`trackedChanged` is declared but never emitted** (`N/notification.hpp:190`), so bindings on `tracked` never update.
11. **Replacement has crashed in Qt's grouped property update** (QS #1398; same crash site for MPRIS in #1459). Qt-specific, but the lesson
    carries over: apply all fields first, then notify once.
12. **Async image loading races** (inferred): the handle table is an unlocked global map (`src/core/imageprovider.cpp:16`), read from Qt's
    loader thread while the main thread can free the pixels.

### A7. Smallest correct behaviour for Minnow

1. **Name.** Request it only if the config registers a handler, and queue for it: the bus then hands it over the moment the current owner
   exits, with no watcher. Expose `active` or `blocked` plus the owner's name and PID, and log one clear line.
2. **Notify.** Validate, store, reply with the id, then run Lua on the next loop turn. Slow Lua then never blocks the sending app, and
   signals always follow the reply.
3. **Ids.** Seed from the clock. Known `replaces_id`: update in place, restart expiry, fire one `changed` event. Unknown: create under
   that same id, as the spec requires.
4. **Expiry.** -1 uses a configurable default per urgency, 0 never expires, critical never expires by default. One shared timer for the
   nearest deadline, none when nothing is pending. Expiry hides the popup; with history on, the item stays listed and is not closed on
   the bus until dismissed, except `transient` ones.
5. **Images.** Check signature, positive sizes, 8-bit samples, channels, `rowstride >= width*channels`, and
   `length >= rowstride*(height-1) + width*channels`. On failure fall back to `image-path`, then `app_icon`. Scale straight from the
   message buffer to the largest size needed and keep only that: 96x96 RGBA is 36 KB, against 1.6 MB per copy above.
6. **Actions.** Separate `default` from the button list. On invoke: `ActivationToken` (if a click serial is available), `ActionInvoked`,
   then `NotificationClosed` unless `resident`. Send to the original client only.
7. **Capabilities.** `body`, `body-markup`, `actions`, `icon-static`; `persistence` only when history is on. Always send a non-empty version.
8. **Body text.** Parse the five spec tags, strip others, never load remote images.
9. **Limits.** Cap history (for example 100 items) and drop the oldest.
10. **Reload and exit.** The list survives reload and is not re-announced. On clean exit send `NotificationClosed` for everything open.

Seaside note: it creates `wlr_xdg_activation_v1`, but `request_activation` (`src/scene_bridge.cpp`, near line 3196) only flags the window as
wanting attention. Activation tokens from Minnow will highlight an app there, not focus it.

### A8. Lua API notes

Confusing today: `tracked` means "keep or close"; `image` is a loadable URL while `appIcon` is a raw name, path or URL; the doc line for `image`
sits on `summary` (`N/notification.hpp:90-91`); close is spelled `dismiss`, `expire` or `tracked = false`; two retention systems.

```lua
minnow.notifications.setup {
  timeout = { low = 4, normal = 8, critical = false },  -- seconds; false = never
  history = 100,                                         -- 0 = no history
}
minnow.notifications.on("added",   function(n) end)   -- never fires for a reload
minnow.notifications.on("changed", function(n) end)   -- replaced by the app
minnow.notifications.on("closed",  function(n, reason) end) -- "expired" | "dismissed" | "app"
minnow.notifications.list()     -- newest first, survives reload
minnow.notifications.status()   -- { state = "blocked", owner = "mako", pid = 1234 }

n.id; n.app_name; n.summary; n.body; n.urgency  -- "low" | "normal" | "critical"
n.icon, n.image                 -- both ready to pass to an image widget, or nil
n.actions                       -- { {id="reply", label="Reply"} }, without "default"
n:activate()                    -- the default action; n.can_activate tells if there is one
n:invoke("reply"); n:dismiss()
```
All durations in seconds, all enums as strings, absent values `nil`. No unit or sentinel for an agent to guess.

---

## Part B: MPRIS

### B1. What it does

**`Mpris`** singleton: `players`, a model of `MprisPlayer` (`M/watcher.hpp:45-57`). No "active player" (QS #1265).

**`MprisPlayer`** (`M/player.hpp:87-502`)
- Identity: `identity`, `desktopEntry`, `dbusName`.
- State: `playbackState`, `isPlaying`, `position`, `length`, `rate`, `minRate`, `maxRate`, `volume`, `shuffle`, `loopState`, `fullscreen`.
- Ten `canXyz` flags and five `xyzSupported` flags.
- Track: `metadata` (raw), `uniqueId`, `trackTitle`, `trackArtist`, `trackAlbum`, `trackAlbumArtist`, `trackArtUrl`.
- `play`, `pause`, `stop`, `togglePlaying`, `next`, `previous`, `seek`, `raise`, `quit`, `openUri`.
- `trackChanged`, `postTrackChanged`.

**External interface**: `org.mpris.MediaPlayer2` and `.Player` at `/org/mpris/MediaPlayer2`, plus `org.freedesktop.DBus.Properties`.
TrackList and Playlists are not implemented; the authors found no player to test with (`M/player.hpp:85-86`).

### B2. How it works

**Discovery** (`M/watcher.cpp:22-108`)
- Watches bus names starting `org.mpris.MediaPlayer2`, then lists existing names with a blocking call.
- Each player gets four D-Bus proxy objects. Qt's proxy constructor looks up the name's owner with a blocking call, so discovery
  can stall the UI thread briefly.
- A player joins `players` only after `GetAll` on the Player interface succeeds. If that fails there is no retry and nothing is shown.
- The watcher survives reload and is never torn down once used (`M/watcher.cpp:110-113`).

**Position is computed, not polled** (`M/player.cpp:174-185`)
- `position = last known + (now - when it was learned) * rate`. Reading it costs no D-Bus call.
- The base is refreshed on `Seeked`, on track change, and on every `PlaybackStatus` update.
- There is no reactive update while playing. The docs tell users to **emit `positionChanged()` themselves**, from a 1-second `Timer` for
  labels or a per-frame `FrameAnimation` for sliders (`M/player.hpp:111-138`). Users find this surprising (QS #111).

**What the re-queries cost.** Nothing polls D-Bus on a timer. Position is fetched in short bursts:

| Event | D-Bus requests |
|---|---|
| Playing player appears | 2 `GetAll` + 4 `Get Position` + 1 `Get Metadata` |
| Play or pause | 3 `Get Position` (value change, status update, 100 ms later) |
| Track change | 1 `Get Position`, then 1 `Get Metadata` at the next status update |

**Track change** (`M/player.cpp:263-320`): fires if `mpris:trackid`, `xesam:url` **or** `xesam:title` differs. `uniqueId` then increments. All
three are needed because of the player quirks below.

**Art**: `trackArtUrl` is the raw `mpris:artUrl`. Loading, caching and HTTPS are left to Qt's `Image`.

### B3. Player quirks

| Player | Quirk | Source |
|---|---|---|
| Several | No position or `Seeked` on track change | `M/player.cpp:311-312` |
| YouTube (browser) | Position corrected some time after the status change, hence the 100 ms re-query | `M/player.cpp:379-381` |
| Jellyfin | Track id and URL do not change between tracks | `M/player.cpp:292-302` |
| Jellyfin | Length arrives only when playback starts, with no signal | `M/player.cpp:383-388` |
| Firefox | `trackid` is a constant; position and length are whole seconds | `MPRISServiceHandler.cpp` |
| Chromium | Title, artist, album, length and art each send a separate `Metadata` update, so one track change arrives in pieces | `system_media_controls_linux.cc` |
| Chromium | `trackid` is an object path; the `Seek` fallback was "entirely broken" | commit 5a038f0 |
| Firefox, Chromium | Art is a local temp file, replaced or deleted at the next change | both files above |
| Spotify | `trackid` sent as a string such as `spotify:track:...`, not a valid object path | playerctl's string fallback; KDE bug 396083 |
| Spotify | Position always read 0 in reports from 2018 and 2022; current builds not checked | KDE bugs 396083, 451500 |
| Spotify | Length reported as an unsigned integer; art is an `https:` URL | Spotify community 7351268; KDE bug 396083 |
| Amberol | Length sent as a string | Amberol issue 380 |
| Radio players | `CanPause` false, so Quickshell's toggle does nothing; `playerctl play-pause` works | QS #342 |
| playerctld | Registers as a player itself, mirroring the active one: shows up as a duplicate | playerctl source; no filter in `M/` |

### B4. Cost

- **Idle: only the players' own signals.** No timers, no D-Bus polling.
- **The documented slider pattern is the expensive part.** Emitting `positionChanged()` every frame keeps the window redrawing at the
  display's refresh rate for as long as music plays.
- **The 1-second timer is cheap but imprecise.** It is not aligned with the track's own seconds, so a label can skip or repeat one.
- **Per player:** four proxies with a name watcher each, 23 mirrored properties, and the whole metadata map stored twice
  (`bpMetadata` and `bMetadata`, `M/player.hpp:444,464`).
- **HTTPS art** needs a network and TLS stack in the shell process.

### B5. Verdicts

| Component | Verdict | Reason |
|---|---|---|
| Player discovery | KEEP | Signal-driven. Make it fully async and filter playerctld |
| Computed position | KEEP | Right model: no polling |
| Manual `positionChanged()` | CHANGE | Core should schedule updates only when the shown value changes |
| Track change on id, URL or title | KEEP | Hard-won; merge bursts into one event |
| Re-query after status or track change | KEEP | Hard-won; merge into one immediate and one delayed query |
| Active player | CHANGE (add) | Every config needs it. Playing first, then most recent activity, as Seaside does |
| Play, pause, next, previous, seek, title, artist, album, art, length | KEEP | What media widgets use |
| Volume, shuffle, loop | KEEP | Cheap: same `GetAll` |
| Art loading | CHANGE | Scale to display size, small cache, `https:` optional |
| `rate` | CHANGE | Used internally for position; read-only in Lua |
| `raise`, `quit` | LATER | Easy to add |
| `openUri`, `fullscreen`, URI schemes, MIME types, min/max rate | STRIP | Not shell features; a generic D-Bus call covers them |
| `trackArtists`, `postTrackChanged`, five `Supported` flags | STRIP | Deprecated or replaced by `nil` and one event |
| TrackList, Playlists | STRIP | Upstream found no player using them |

### B6. Traps

1. **Seeking fails for string track ids.** Quickshell wraps any id in an object path (`M/player.cpp:209-210`). Qt blanks an invalid path and
   refuses to send it, but the local position is updated anyway (`:216`), so the slider shows a place the player never went to. Use
   `SetPosition` only with a valid path that is not `.../NoTrack`; otherwise use relative `Seek`.
2. **Pausing briefly shows an old position.** While paused, elapsed time is always zero (`M/player.cpp:178-182,222`), so `position` falls back to the
   last fetched value, possibly minutes old, until the re-query returns. Fold elapsed time into the base before changing status.
3. **Rate changes rewrite the past.** The new rate is applied to all time since the last sync, because `Rate` has no re-sync hook
   (`M/player.hpp:487`). Same fix as 2.
4. **Wall clock used for elapsed time** (`M/player.cpp:179,221`). Clock corrections and suspend shift the position. Use `CLOCK_MONOTONIC`.
5. **`positionChanged` fires twice per sync, the first time with a wrong value.** The property notifies before the timestamp is updated
   (`M/player.cpp:228-229`, `M/player.hpp:446`).
6. **Types vary.** Qt converts loosely, which hides this. With sd-bus Minnow must accept length as `x`, `t`, `i`, `u`, `d` or `s`, track id as
   `o` or `s`, and artist as `as` or `s`.
7. **Album artist disappears when there are several.** It is a list read as a string (`M/player.cpp:89`); Qt converts only one-item lists.
8. **An invalid `loopState` can abort the shell.** The range check warns but does not return (`M/player.cpp:405-407`), and the converter calls
   `qFatal` (`:497`). Whether QML lets such a value through was not tested.
9. **Direct owner handover is missed.** If a name moves between processes with no gap, Qt emits only `serviceOwnerChanged`, which
   Quickshell does not connect, so state stays stale until the next change.
10. **Position is not clamped to length**, so it can run past the end if a player sends nothing.
11. **Writes are assumed to succeed.** Volume, shuffle and loop change locally first and are not reverted on error.
12. **`next()` on a paused player** should leave it paused by the spec; do not add `Play`.

### B7. Smallest correct behaviour for Minnow

1. **Discovery.** Subscribe to name changes under `org.mpris.MediaPlayer2`, then `ListNames`, all async, and only while the config uses MPRIS. Skip
   `playerctld`. Follow owner changes and send commands to the unique name.
2. **Per player.** One `GetAll` per interface, then `PropertiesChanged` and `Seeked`. Re-fetch invalidated properties. Retry once on failure.
3. **Position.** Store base, monotonic time, rate and status. On any change to status, rate or track, fold elapsed time in first, then
   re-query now and once more after about 100 ms. Clamp to length. If a player answers
   0 with no track change or `Seeked` while the computed position is well past the start, keep the computed one (Spotify, B3).
4. **Updates while playing.** The widget states its precision. A label wakes at the next whole second of the track; a slider wakes when it
   would move one pixel (a 240 s track on a 200 px slider: every 1.2 s). No timer when paused, hidden or unbound.
5. **Track change.** Compare id, URL, title. Collect updates for a few tens of ms, then fire one event with all fields. Later art or length
   changes fire `changed`, not a new track.
6. **Art.** Load local files at once, since browsers delete them. Keep the old image until the new one is ready. Decode at display size.
   For `https:`, use an optional helper with a small disk cache, not a network library in the main process.
7. **Toggle.** Playing and pausable: `Pause`. Playing but not pausable: `Stop`. Otherwise `Play`.
8. **Active player.** Playing first, then latest status or metadata activity, then name. Seaside's media keys use the same rule
   (`src/media_playback.cpp`, `dispatch`), so the bar and the keys would normally agree. Its sd-bus code is MIT and can be reused.

### B8. Lua API notes

Confusing today: emitting a property's change signal by hand; `length` returning `position` when unknown (`M/player.hpp:141-143`); `volume` returning 1.0
when unsupported; two track-change signals, neither meaning "all data is here"; fifteen flags to check.

```lua
local p = minnow.media.active()     -- or nil
minnow.media.players()              -- list, most relevant first
minnow.media.on("changed", function(p) end)  -- any field, active player, or players added/removed
minnow.media.on("track",   function(p) end)  -- once per track, fields already updated

p.name; p.status                    -- "playing" | "paused" | "stopped"
p.title; p.artist; p.album; p.art   -- nil when the player does not say
p.length; p.volume                  -- seconds / 0..1, or nil if unsupported
p:position()                        -- always current; costs no D-Bus call
p.can.seek; p.can.next; p.can.previous; p.can.toggle
p:toggle(); p:next(); p:previous(); p:seek_to(30); p:seek_by(-5)

ui.label  { text  = minnow.media.position_text("%m:%S") }  -- wakes once per second while visible
ui.slider { value = minnow.media.progress() }              -- wakes once per pixel of movement
```
The last two are the important ones: progress bars are where agents would otherwise write a per-frame timer.

---

## Not verified
- Nothing was executed; crash claims rest on the code plus the upstream issues cited.
- Spotify, Jellyfin, Amberol and radio-player behaviour comes from comments and bug reports. The Spotify reports date from 2018 and 2022; test a current build.
- PR #890 says an empty server version makes Chrome reject the server. Current Chromium source does not show that; the missing `actions`
  capability does have that effect.
- QS issue details come from their opening posts, not their comment threads.
