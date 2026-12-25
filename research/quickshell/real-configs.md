# real-configs: what people build with Quickshell

Paths are relative to `/tmp/claude-1000/s/053150058909/scratchpad/rc-clones/` unless they start with `src/`
(Quickshell root). Counts come from a text-based tokenizer; section 7 gives its limits. Nothing was run.

## 0. The sample

| Repo (short name) | Stars* | Commit | Commit date | QML files / lines | Compositors | Native or helper code shipped with it |
|---|---|---|---|---|---|---|
| duxlabs-dev/dux-shell, formerly DankMaterialShell (dux) | 9,492 | 9d24443 | 2026-12-24 | 1,421 / 308,245 (with submodule dux-qml-common bf6906c, 2026-12-23) | niri, Hyprland, Sway, Mango, labwc, others | Go backend `core/` (about 170k non-test lines, generated code included) and a fork of Quickshell, dux-qt-runtime 16ff512 (2026-12-23) |
| noctalia-dev/noctalia v4.7.7, last QML release (noctalia-v4) | 12,884 (whole repo) | 3abfa1f | 2026-05-13 | 418 / 119,441 | niri, Hyprland, Sway, Mango, labwc | Python and shell scripts; its Nix flake uses a Quickshell fork, noctalia-qs (`flake.nix:6`) |
| end-4/dots-hyprland (end4) | 16,941 | cbd6bd0 | 2026-12-06 | 586 / 56,712 | Hyprland | Python and shell scripts |
| caelestia-dots/shell (caelestia) | 13,871 | 6dfba12 | 2026-12-23 | 298 / 42,677 | Hyprland | C++ QML plugin, about 28k lines |
| basecamp/omarchy, `shell/` only (omarchy) | not fetched | 49219b8 | 2026-12-23 | 163 / 64,095 | Hyprland | many `omarchy-*` shell commands in `bin/` |
| ilyamiro/serpantinum | 8,127 | b7a5dbc | 2026-12-24 | 610 / 152,467 | Hyprland, niri, Sway, Mango | separate Rust binary serpantinum-core (packaged, source not read) |
| Axenide/Ambxst (ambxst) | 1,930 | bbef2ed | 2026-12-04 | 234 / 82,270 | several, through axctl | Go backend (about 36k lines, generated code included) and the external `axctl` daemon |
| StatIndet/quickshell (statindet) | 962 | fc1d5fa | 2026-11-12 | 490 / 102,208 | niri | C++ plugins, about 15k lines |
| Rexcrazy804/Zaphkiel (zaphkiel) | 285 | 9ab76fb | 2026-12-24 | 93 / 9,023 | Hyprland, Mango | none |
| doannc2212/quickshell-config (doannc) | 124 | 3477c31 | 2026-12-24 | 30 / 5,648 | Hyprland | none |
| octagonemusic/octashell | 100 | fed8a5a | 2026-09-14 | 37 / 7,668 | Hyprland | none |
| bingo084/quickshell-config (bingo) | 1 | f9c528c | 2026-12-24 | 123 / 14,836 | niri | uses a third-party `Niri` QML plugin |

*GitHub search API, 2026-12-24. Total: 4,503 QML files, 965,290 lines.

Read but not counted: **noctalia v5** (4990542, 2026-12-23) and **k4ditano/pleamar** (1214261, 2026-12-15).

### Two projects that already did what Minnow plans
- **Noctalia left Qt.** v5 is C++ on Wayland and OpenGL ES "with no Qt or GTK dependency" (`noctalia-v5/README.md`),
  MIT, with Luau plugins (`noctalia-v5/SCOPE.md`) and TOML config. The team says the old Qt stack used "roughly 300 MB
  of RAM per monitor" and v5 about one-sixth of that; they do not say how they measured
  (https://noctalia.dev/blog/announcing-noctalia-v5, 2026-04-24). It is a finished shell with plugins, not a toolkit.
- **Pleamar is the closest competitor**: a Rust shell toolkit with its own scene language, Luau logic on a separate
  thread, permissions, and documentation and a skill written for AI agents (`pleamar/docs/why.md`,
  `docs/10-luau-logic.md`, `docs/12-agents.md`, `skill/`). BSD-3-Clause. Its author reports the same bar at 81 MB PSS
  against 336 MB in Quickshell, and first frame at 175 ms against 1,876 ms, on an RTX 2060 (`docs/why.md`).
  Those are the author's own numbers.
- **dux stayed on Quickshell but forked it.** What the fork adds is a list of what hurt at scale: opt-in render control
  with partial damage, a QML disk cache, freeing unused render buffers, malloc trim thresholds, an icon index that avoids
  filesystem access, string storage outside the JS heap, and `releaseKeyboardFocus()`
  (`dux-qt-runtime/README.md`, `UPSTREAM.md`).

## 1. Usage tables

Full per-repo tables are in the appendix. Highlights ("repos" is out of 12):

**Quickshell types by instantiation sites**

| Type | Sites | Repos | | Type | Sites | Repos |
|---|---|---|---|---|---|---|
| Process | 861 | 12 | | IconImage | 64 | 10 |
| StdioCollector | 597 | 12 | | PwObjectTracker | 35 | 12 |
| Singleton | 477 | 12 | | ScreencopyView | 25 | 7 |
| FileView | 371 | 12 | | PopupWindow | 24 | 8 |
| Region | 350 | 12 | | HyprlandFocusGrab | 24 | 6 |
| PanelWindow | 202 | 12 | | IdleMonitor | 23 | 7 |
| ScriptModel | 176 | 9 | | SystemClock | 21 | 8 |
| SplitParser | 168 | 12 | | FloatingWindow | 21 | 7 |
| IpcHandler | 166 | 12 | | PamContext | 17 | 10 |
| Variants | 154 | 12 | | NotificationServer | 12 | 11 |
| LazyLoader | 118 | 7 | | WlSessionLock | 11 | 10 |

- `Quickshell.execDetached` adds 609 more spawn sites in 11 repos. Running programs is the most used feature by far.
- `Mpris.players` 11 repos, `UPower.displayDevice` 11, `SystemTray.items` 11 (ambxst gets its tray from axctl),
  Pipewire 12, Bluetooth 9, Networking 6.
- Pipewire's `defaultAudioSink` is used by all 12.

**Qt Quick types.** 38,777 sites over 169 types; 25 types make up 88% of them. The top: Item 4,626, Behavior 3,519,
Rectangle 3,491, NumberAnimation 3,219, Text 2,811, Connections 1,553, Loader 1,548, ColumnLayout 1,523,
RowLayout 1,510, Timer 1,363, Repeater 1,317, MouseArea 1,276. Also common: MultiEffect 243 (11 repos), Canvas 183 (10),
ShaderEffect 154 (6), Shape 119 (9).
- **Ready-made controls are hardly used**: ComboBox 5, ToolTip 7, Slider 19, Switch 34, Button 84. 11 of 12 repos wrote
  their own button, slider or switch.
- What Minnow's renderer needs first: rectangles with radius and border, text, images and icons, flex layout, repeat over
  a list, animated property changes, clipping to rounded corners, shadow and blur, vector paths.

**Windows.** Of 202 literal `PanelWindow` sites, 103 (51%) are anchored to all four edges, so they cover the whole
output. 116 set an input mask, mostly to let clicks through that surface. 188 set exclusion explicitly. Only 24 real
popups exist.

**Timers.** 1,363 in total: 1,053 one-shot and 310 repeating. 52 of the repeating ones are `running: true` with no
condition.

**Spawn sites.** 1,811 parsed: 879 plain argument lists, 594 shell strings, 312 built at run time, 61 script files.
137 of the shell strings start two or more programs.

## 2. Features nobody uses

Not referenced by name in any of the 12 repos:
- **X11 `XPanelWindow`**.
- **`WrapperManager`, `MarginWrapperManager`**, `BoundComponent`, `EasingCurve`, `QuickshellSettings`, `ObjectComparison`.
- **`HyprlandWindow`** (per-surface opacity and `visibleMask`).
- `aboveWindows`, the cross-platform way to pick a layer. People set `WlrLayershell.layer` instead (196 uses).
- Toplevel `setRectangle` / `unsetRectangle` (minimize target hints).
- Notification inline reply (`sendInlineReply`, `inlineReplyPlaceholder`).
- Less-known members: `clearEnvironment`, `elapsedNs`, `forceUnlock`, `comparisonMode`, `physicalPixelDensity`,
  MPRIS `minRate`/`maxRate`/`supportedUriSchemes`.

Used by one or two repos:
- `Wrapper*` widgets (almost all bingo), `ClippingWrapperRectangle`, `SocketServer`, `RetainableLock`,
  `PwNodePeakMonitor`, `PwNodeLinkTracker`, `ColorQuantizer`, `ShortcutInhibitor`, I3/Sway IPC, `WindowManager`
  (ext-workspace), Greetd.
- `GlobalShortcut`: 71 of 73 sites are end4's. Everyone else binds a compositor key to `qs ipc call`, which is why
  `IpcHandler` is in all 12.

Low use does not always mean low value. Polkit (4 repos) and `BackgroundEffect` (3) are newer or specialised, and sway
users are thin in this sample.

## 3. What people shell out to

First number: repos that name the command in QML, JS or their own scripts. This is a wider search than the spawn-site table
in the appendix, which only sees commands written in QML/JS.

| Need | Commands (repos of 12) | What the built-in services lack |
|---|---|---|
| Brightness | brightnessctl 10, ddcutil 6 | No backlight service at all. Every repo has its own brightness code |
| Network | nmcli 9, iw 4 | `Quickshell.Networking` exists, but only 6 repos import it, and at least 4 of those still call nmcli or a script for IP, gateway, DNS, saved password, band or link speed. VPN is not covered (`noctalia-v4/Services/Networking/VPNService.qml`) |
| Session and power | systemctl 10, loginctl 9 | No suspend, reboot, power off, lock-session, or "about to sleep" signal |
| Clipboard | wl-copy 9, cliphist 6, wl-paste 4 | Only `clipboardText`. No images, no history, no change event for other apps' copies |
| Compositor | hyprctl 8, niri 6 (loose match, partly comments), mmsg 4, swaymsg 3 | No niri or Mango support, so five repos wrote or imported a niri client. Hyprland users still call hyprctl for keyboard layout, devices, monitors, reload |
| Theme from wallpaper | matugen 8, gsettings 8, magick 6 | `ColorQuantizer` gives raw colors, not a usable palette, and 2 repos use it |
| Web | curl 9 | Mostly weather. QML has XMLHttpRequest (7 repos); no caching or offline handling |
| Audio | wpctl 7, pactl 5, cava 4 | Port and card profile switching, mono output, spectrum data |
| Files and text | mkdir 9 repos at spawn sites, find 8, cat 8, rm 8, awk 9, grep 7 | No "make directory", "list directory", "delete file", and people do not trust `FileView` for simple reads |
| System stats | top 9 and free 6 (loose match), nvidia-smi 5, df 4, sensors 2 | No CPU, memory, temperature, disk, GPU or network-rate service |
| Notifications | notify-send 8 | A shell cannot raise its own notification through the built-in server |
| Screenshots | grim 4, satty 4, tesseract 5, hyprpicker 3 | No region capture to file |
| Night light, updates | wlsunset 2, hyprsunset 2, checkupdates 4 | Gamma control; package updates belong in plugins |

## 4. Waste a better API would prevent

1. **Polling for things that have events.**
   - doannc starts five shell pipelines every 2 s for CPU, memory, network, battery and temperature: 21 to 24 program
     launches per tick by my reading (`doannc/bar/SystemInfo.qml:22-117`). Battery was available from UPower.
   - Noctalia v4 rereads sysfs lock LEDs every 200 ms, one timer per LED (`Services/Keyboard/LockKeysService.qml:138`),
     lists the clipboard every 5 s "so UI updates" (`Services/Keyboard/ClipboardService.qml:102`), and polls VPN state
     every 5 s (`Services/Networking/VPNService.qml:47`).
   - It also runs 100 ms loops to copy slider values to PipeWire, `running: true`
     (`Modules/Panels/Audio/AudioPanel.qml:129`). I did not check whether hidden panels are unloaded.
2. **Second-by-second clocks.** `SystemClock` is used by 8 repos, but at least ambxst, noctalia, serpantinum and statindet
   also run 1 s timers that make a new `Date`, some to show only the date
   (`statindet/Modules/Keystone/ClockContent/ClockContent.qml:110`, `noctalia-v4/Commons/Time.qml:35`).
3. **MPRIS position.** 8 of 12 repos call `positionChanged()` by hand, mostly from a timer. Quickshell's docs tell them to
   (`src/services/mpris/player.hpp:111-138`). A `position` that ticks only while someone displays it fixes this once.
4. **Timers that start at 1 ms or 10 ms** to get a first reading, then change their own interval
   (`end4/.../services/ResourceUsage.qml:62-93`, `DateTime.qml:28-54`). They wanted "run now, then every N".
5. **Full-screen transparent surfaces.** Half of all panel windows cover the output. Each needs buffers of the full
   output size, and a change on one can cost a large redraw (inferred, not measured). Caelestia's main window is full-screen, with a layer and
   a blur shadow over all of it (`caelestia/modules/drawers/ContentWindow.qml:57-150`). They do it because popups that
   resize, animate and share a background with the bar are hard with separate surfaces.
6. **Offscreen layers for simple shapes.** `layer.enabled` appears 472 times, often only to round image corners or add a
   shadow. Rounded clipping and shadows should be cheap drawing options.
7. **Endless animations.** 241 uses of `Animation.Infinite`. Nothing stops them when the surface is hidden or the monitor
   is off unless the author remembers.
8. **Keeping services alive for nobody.** The large shells each invented consumer counting so polling stops when nothing
   shows the data: dux `Ref.qml` (52 uses), caelestia `ServiceRef` (15), serpantinum `RefCountedService`, noctalia
   `shouldRun`. Small configs do not.
9. **Retry loops for focus and window state**, for example retrying keyboard focus until it sticks
   (`serpantinum/src/quickshell/ShellOverlayWindow.qml:34-75`) or 100 ms loops waiting for a lock
   (`omarchy/shell/plugins/lock/Service.qml:1075`). The API gives no "this surface now has focus / is locked" promise.
10. **Shell strings as an API.** 594 spawn sites go through `sh -c`; four repos wrote their own quoting helpers. Noctalia
    v4 builds 24 `Process` objects from QML source strings (`createQmlObject`); Quickshell has no plain "run this and
    give me the output" function.

**Rules for Minnow's API that follow**
- Services are lazy and counted: they start with the first reader and stop with the last. No user code.
- `every(ms, fn)` runs once at once, then coalesces with other timers, and stops while its surface is hidden or the
  session sleeps, unless asked otherwise.
- `run({argv}, callback)` takes a list, never a shell string, with a timeout and debounce. `run_lines` for streams.
- Clock ticks are aligned to the minute or second shown.

## 5. What these projects had to write themselves

Number of repos with their own version (file name or code match; the matrix is in the appendix):

- **12**: brightness.
- **11**: app search and ranking; wallpaper with a palette; notification store, grouping and history on top of the
  server; basic controls.
- **10**: a network layer (caelestia's is 1,827 lines, `caelestia/services/Nmcli.qml`); system stats; weather;
  icon lookup fixes (window class to icon name, `end4/.../services/AppSearch.qml:15-40`).
- **9**: clipboard history; idle handling; calendar; OSD (octashell has two more as popups); translations; dock or taskbar
  grouping.
- **8**: a settings store with defaults, migration and external-edit reload (`noctalia-v4/Commons/Settings.qml`).
- **7**: settings window; popup manager (only one open, close on outside click, move between bar items); tooltips;
  night light; package updates; audio spectrum; a process wrapper with callback, timeout and debounce
  (`dux-qml-common/DCommon/Common/Proc.qml`).
- **6**: launch counts for ranking; keyboard layout and lock keys; screenshot.
- **4**: a layer that hides differences between compositors.

Five of the eight large shells ended up with a separate native part: dux and ambxst in Go, serpantinum in Rust,
caelestia and statindet in C++. Noctalia then rewrote everything in C++. That is the strongest sign of missing services.

**Should be in the toolkit**: brightness, network (with details and VPN state), session actions and sleep signal,
clipboard history, system stats, compositor layer, app search with launch counts, icon lookup, settings file, popup
manager, basic controls, process helper, timers as above.
**Better as plugins**: weather, lyrics, calendar sync, package updates, wallpaper engines, AI chat, screen recording.

## 6. The five components a Minnow v1 must be able to build

Presence in the sample: bar 12, notification popups 12, launcher 11, OSD 10, lock screen 10 (`WlSessionLock`).
Quick settings panels are in the large shells and bingo.

**1. Bar and taskbar** (workspaces, windows, tray, clock, status icons)
- One surface per monitor, created and destroyed on hotplug; any edge; layer, exclusive zone, margins, namespace.
- Input region per surface; auto-hide; fractional scale.
- Workspace list with focus, occupied and urgent states, and switching: one API over Hyprland, niri, Sway and
  ext-workspace.
- Window list with app id, title, icon, focused; activate, close; grouping by app and pinned apps.
- System tray with icon, activate, scroll, and native drawing of its menu, submenus, checkboxes and radio items.
- Battery, volume, network, Bluetooth, media, keyboard layout; tooltips.

**2. Popout panel** (quick settings, calendar, tray menu)
- Anchored to a bar item, kept on screen, resizes with animation, closes on outside click or Escape, moves between items
  without flicker, takes keyboard only when asked. A surface as large as its content, not the output.
- Sliders, switches, buttons, text field, scrolling list.
- Volume per device and app, brightness, Wi-Fi scan, connect and password, Bluetooth pair and connect, power profile,
  media controls with a live position.

**3. Launcher**
- Exclusive keyboard focus that is reported when it arrives; text input with input-method support.
- Desktop entries with icons, actions and terminal flag; fuzzy search with launch counts; a virtualised list.
- Launch in its own systemd scope (three repos use `uwsm`), with an activation token.
- Extra providers: calculator, clipboard history, emoji, windows. Opened by `minnow ipc`.

**4. Notifications and OSD**
- Notification server with actions, images, markup, urgency, timeouts, replacement, and a kept history.
- A stack that grows and shrinks with animation, pauses on hover, and never takes focus.
- OSD: "volume changed", "brightness changed", "caps lock changed" as events that do not fire at startup (doannc has to
  track a "ready" flag, `doannc/osd/OSD.qml:21,63-69`), on the focused monitor.

**5. Lock screen**
- `ext-session-lock` with one surface per monitor, including monitors plugged in later; confirmation when locked.
- PAM with prompts, errors and fingerprint at the same time as password; hidden password field.
- Lock before sleep, lock on idle, idle inhibit.
- **It cannot run on Seaside today.** A text search of Seaside's source finds no `ext-session-lock`, no
  `ext-workspace`, no idle-notify and no wlr foreign-toplevel management; it has layer-shell and the read-only
  ext-foreign-toplevel-list. On Seaside, workspaces and window activation would need its own IPC.

## 7. Limits of these counts
- Text only. The tokenizer handles comments, strings, template strings and QML inside `createQmlObject`, but it does not
  resolve imports as Qt does. A name that is both a project file and a built-in type is assigned by a rule of thumb.
  Checked against plain grep: Process sites match in every repo except files with embedded QML; PanelWindow, FileView,
  IpcHandler, Variants, NotificationServer and MouseArea totals agree within about 1%.
- A site is one place in the source, not a running object. A `MouseArea` in a list row counts once. Derived types hide
  use: caelestia's windows go through its own `StyledWindow`, so its `PanelWindow` number is too low.
- dux alone is 32% of the QML lines and its settings pages inflate layout counts. Use the "repos" column, not totals.
- 312 spawn sites build their command at run time and have no name. Commands inside Go, Rust and C++ backends are only
  partly seen. "Loose match" rows can include comments or unrelated words.
- Timer intervals set from a variable (425 of 1,363) are listed as dynamic. I read the timers cited above, not all of them.
- Missing-by-name does not prove a member is never reached through a value (for example `AuthFlow`).
- The sample is popular repos plus four small ones, mostly Hyprland and niri. Sway, KDE and X11 users are underrepresented.
  It says what people build and publish, not how many run it.
- Omarchy's star count was not fetched (API rate limit). serpantinum-core and axctl sources were not read.
- No memory, CPU or GPU use was measured here. Cost statements in section 4 come from reading code.

Scripts: `/tmp/claude-1000/s/053150058909/scratchpad/rc-work/` (`count.py`, `tables.py`, `cmds.py`, `presence.py`,
`timers.py`, `unused.py`, `windows.py`, `selfmade.py`).

# Appendix: full tables

## A1. Imports, Quickshell types, Qt Quick types
```

### imports
name                                           tot repos |   dux noct4 caele  end4  omar  serp  ambx  stat  zaph  octa  doan  bing
qs.* (own modules)                              9536  10 |  3581  1253   599  1850   270         697   964    86    33         203
QtQuick                                         4446  12 |  1373   475   276   565   163   609   237   484    91    36    29   108
"relative path/js"                              2194  12 |   558    21     2    20    75  1295    50   102    42    15     8     6
Quickshell                                      1760  12 |   355   253   116   328    66   214   131   141    56    24    16    60
QtQuick.Layouts                                 1326  11 |    47   246   124   280     9   241    96   172    42           9    60
QtQuick.Controls                                 699  12 |    20   214     7   143    20    92    82    83    15     4     2    17
Quickshell.Io                                    670  12 |    84   117    10   105    64   110    79    43    18     6    13    21
Quickshell.Wayland                               376  12 |    81    47    13    52    30    49    33    29    11    13     7    11
Caelestia.Config                                 246   1 |               246                                                      
QtQuick.Effects                                  240  11 |    24    26    14    12     8    71    37    22     8    14           4
Caelestia.Scheme                                 187   1 |               187                                                      
Quickshell.Widgets                               167  10 |    49    21    10    20                37     2     3     3     3    19
Quickshell.Hyprland                              149  10 |     9     1    11    81    17     5     1           9    13     2      
Caelestia.I18n                                   120   1 |               120                                                      
QtQuick.Shapes                                   112   9 |    29     8    14     6     8    24     1    21           1            
QtQuick.Window                                   109   7 |    26     6           4     1    57          14           1            
Qt5Compat.GraphicalEffects                        98   2 |                      68                      30                        
Quickshell.Services.Pipewire                      60  12 |     1     6     4    11     9     6     4     2     7     2     2     6
Quickshell.Services.Mpris                         56  11 |    14     1     3     5     2    12     7     3     5           1     3
Quickshell.Services.UPower                        55  11 |     7     7     7    10     2     7     1     2     6     1           5
Caelestia                                         46   1 |                46                                                      
Quickshell.Services.Notifications                 44  12 |     4     3     2     6     1     1     8     5     8     1     3     2
Quickshell.Bluetooth                              43   9 |     3     4     7    14     1     6           1           1           6
QtCore                                            42   6 |    24           4     1           4           5                       4
Caelestia.Components                              38   1 |                38                                                      
Quickshell.Services.SystemTray                    37  11 |     7     2     3     5     1    10           2     4     1     1     1
M3Shapes                                          36   2 |                17                            19                        
QtQuick.Controls.Material                         28   2 |                       3                      25                        
QtQml                                             26   8 |     2     2     1     4           3     4                 1           9
Caelestia.Services                                23   1 |                23                                                      
QtQuick.Templates                                 21   3 |     7     3    11                                                      
Qt.labs.folderlistmodel                           21   6 |     8     4           3           2           3           1            
QtMultimedia                                      20   5 |     5     4     1                 6     4                              
Quickshell.Networking                             19   6 |           1                 4     6           1           1           6
Caelestia.Models                                  18   1 |                18                                                      
Caelestia.State                                   13   1 |                13                                                      
Qt.labs.synchronizer                              13   1 |                      13                                                
QtQuick.Particles                                 13   2 |                                  11                 2                  
Quickshell.Services.Pam                           12  10 |     1     2     1     1     1     1     1     2     1                 1
QtQml.Models                                      12   6 |           2           1     2           1     3                       3
Clavis.Niri                                       12   1 |                                              12                        
Caelestia.Multimedia                              11   1 |                11                                                      
Caelestia.Blobs                                    9   1 |                 9                                                      
org.kde.kirigami                                   8   1 |                       8                                                
Clavis.Files                                       7   1 |                                               7                        
Clavis.Runtime                                     7   1 |                                               7                        
Quickshell.WindowManager                           5   2 |     3     2                                                            
QtQuick.Dialogs                                    5   1 |                                         5                              
Quickshell.I3                                      4   2 |     3     1                                                            
Quickshell.Services.Polkit                         4   4 |     1                 1     1     1                                    
Clavis.WeatherMap                                  4   1 |                                               4                        
QtPositioning                                      3   2 |                       1                       2                        
Clavis.WindowPreview                               3   1 |                                               3                        
QtQuick.Controls.Basic                             3   1 |                                                     3                  
Caelestia.Shaders                                  2   1 |                 2                                                      
org.kde.syntaxhighlighting                         2   2 |                       1                 1                              
Clavis.Cava                                        2   1 |                                               2                        
Clavis.Lyrics                                      2   1 |                                               2                        
Clavis.Keyboard                                    2   1 |                                               2                        
QtLocation                                         2   1 |                                               2                        

### qs
name                                           tot repos |   dux noct4 caele  end4  omar  serp  ambx  stat  zaph  octa  doan  bing
Process                                          861  12 |    96   114    26    90   163    93   137    75    24    13    25     5
StdioCollector                                   597  12 |    75   118    23    38   101    57    95    53     1     5    19    12
Singleton                                        477  12 |   155    67    19    68     6     4    41    67    20     2     7    21
FileView                                         371  12 |    78    46     9    17    63    77    35    20     4     1     5    16
Region                                           350  12 |   108    31     8    20    19    41    25    62     3     2     2    29
PanelWindow                                      202  12 |    32    19     2    32    23    23    23    21     1    13     8     5
JsonObject                                       189   4 |          29         112                45           3                  
ScriptModel                                      176   9 |    72     1    33    48     2                 6     9     3     2      
SplitParser                                      168  12 |    23    15     3    22    38     8    20    17     8     1     1    12
IpcHandler                                       166  12 |    54    31     1    30     2    19     5     8     4     4     7     1
Variants                                         154  12 |    48    11    15    12    18     7     9    19     2     8     3     2
LazyLoader                                       118   7 |    92           3     7           8           1     3     4            
Scope                                            115  11 |    18     1    14    36     1    13     2     8     3           9    10
GlobalShortcut                                    73   3 |                 1    71     1                                          
ClippingRectangle                                 71   4 |    37                                  29           1                 4
IconImage                                         64  10 |    17    13     8    12                 3     2     1     4     3     1
JsonAdapter                                       39   6 |     1    13           2                20           2     1            
PwObjectTracker                                   35  12 |     1     6     1     3     8     2     3     2     4     2     2     1
ScreencopyView                                    25   7 |     6           4     8     1           3     1                       2
PopupWindow                                       24   8 |     2     4           5     2           1     2     6                 2
HyprlandFocusGrab                                 24   6 |     3           2     7     2                       5     5            
IdleMonitor                                       23   7 |     8     3     1           2     2           4                       3
FloatingWindow                                    21   7 |     2     1     3     1     1           1    12                        
SystemClock                                       21   8 |    11           1     1                       3     1     1     1     2
ShellRoot                                         18  11 |     1     1     1     1     3     2     1     2     3     1           2
PamContext                                        17  10 |     3     1     2     2     2     2     1     2     1                 1
QsMenuOpener                                      15  10 |     3     1     1     1     2     2     1     1     2                 1
WrapperRectangle                                  14   1 |                                                                      14
NotificationServer                                12  11 |     1     1     1     1     1     1           1     2     1     1     1
TransformWatcher                                  12   4 |                 3           1                 6                       2
WlSessionLock                                     11  10 |     1     1     1     1     1     1     1     1     2                 1
WlSessionLockSurface                              11  10 |     1     1     1     1     1     1     1     1     2                 1
PersistentProperties                              10   4 |                 4           1                       1                 4
Socket                                             9   3 |     2                       5           2                              
IdleInhibitor                                      7   6 |           1     1     1           2           1                 1      
ShortcutInhibitor                                  5   2 |     4                                         1                        
ElapsedTimer                                       5   3 |                 2                             1                       2
QsMenuAnchor                                       4   4 |     1                 1                             1           1      
PolkitAgent                                        4   4 |     1                 1     1     1                                    
WrapperMouseArea                                   4   2 |                 1                                                     3
WlrLayershell                                      4   1 |                                                     4                  
ColorQuantizer                                     3   2 |     1                 2                                                
PwNodePeakMonitor                                  3   1 |                             3                                          
SocketServer                                       3   1 |                             3                                          
WrapperItem                                        3   1 |                                                                       3
I3IpcListener                                      2   2 |     1     1                                                            
MprisPlayer                                        2   1 |     2                                                                  
PwNodeLinkTracker                                  2   2 |           1                                   1                        
ClippingWrapperRectangle                           2   1 |                 2                                                      
HyprlandWorkspace                                  2   1 |                 2                                                      
HyprlandMonitor                                    1   1 |                 1                                                      
RetainableLock                                     1   1 |                                   1                                    
Toplevel                                           1   1 |                                                                       1
ShellScreen                                        1   1 |                                                                       1

### qt
name                                           tot repos |   dux noct4 caele  end4  omar  serp  ambx  stat  zaph  octa  doan  bing
Item                                            4626  12 |  1106   401   190   300   264  1160   379   619    75    67    19    46
Behavior                                        3519  12 |   366   291   428   295    97   942   556   327    40   106    40    31
Rectangle                                       3491  12 |   640   359    10   286   131   971   328   418   105   109    88    46
NumberAnimation                                 3219  12 |   346   182    48    91   127  1300   477   404    92   110     8    34
Text                                            2811  12 |    45     2     1     9   383   651   699   577    82    66   117   179
Connections                                     1553  12 |   467   229    62    96    75   265   136   180     4     7     4    28
Loader                                          1548   9 |   443    95   109   136    30   554    77    88                      16
ColumnLayout                                    1523  11 |    43   430   147   144    14   218   179   235    23          11    79
RowLayout                                       1510  11 |    68   343   109   176    11   211   221   213    43          22    93
Component                                       1425  12 |   470   154   116    51    48   404    57   110     2     4     1     8
Timer                                           1363  12 |   349   162    42    58   180   277   110   109    26     9     8    33
Repeater                                        1317  12 |   418   127    35    93    80   273   101   115    16     8    10    41
MouseArea                                       1276  12 |   258   152    44    92   117   186   226   103    24    27    36    11
Column                                           918  11 |   532    10    15    40   168    46    47    43          14     1     2
Row                                              782  11 |   402    14     8    38    81    74    68    49          15    32     1
ColorAnimation                                   709  12 |    38   158     1     4    19   211   126    54    19    31    34    14
QtObject                                         425  11 |   104    42    23    46    34    46    53    62           2     9     4
GradientStop                                     414  10 |    43    35    23     8    25   212    19    28     7    14            
SequentialAnimation                              413  12 |    32    12    57    15    16   199    15    33    21     9     2     2
Image                                            266  12 |    44    21     5     1    25    62    49    33    11     4     4     7
Binding                                          263   8 |   134    11    11          25    41     5    32                       4
MultiEffect                                      243  11 |    29     8    15     5     8    93    29    23     9    20           4
HoverHandler                                     238  10 |    56    20     1          46    35    30    38           1     1    10
Transition                                       221   9 |    20     4    59    24          28    13    32    38                 3
Translate                                        215  10 |    36     6    13     2    11   104    26    12           1           4
Canvas                                           183  10 |     5    11           5     6   112    10    27     1           1     5
PauseAnimation                                   176  11 |    22     3    12     1     2   106     7    15     4     1     3      
ParallelAnimation                                165  10 |    13     8    27    11     1    49     5    29    19     3            
Shortcut                                         162   6 |    35    19                      90     3    13                       2
ShapePath                                        158   9 |    48     7    23     6    11    29     5    27           2            
ShaderEffect                                     154   6 |    21    22     3                87    10    11                        
ListModel                                        130   9 |    19    30     2          10    43    10     9           2           5
PropertyAction                                   130   9 |    10     3    51    16          13     2     9    24           2      
Gradient                                         129  10 |     8     9     4     3     4    76     6     9     3     7            
FocusScope                                       122   7 |    87     4     1           1     3     5    21                        
GridLayout                                       122  10 |    14    29     4    12     3    20     1    31     4                 4
PathLine                                         120   8 |    20    44    24     2    20     4     1     5                        
State                                            120   8 |     8     3    35    13           4    16    15    26                  
Shape                                            119   9 |    36     8    17     5     8    19     1    24           1            
ListView                                         113  12 |     8     1     6     7    10    22    26    18     7     3     4     1
TextMetrics                                      104   9 |    17     3    19     5    20    23     2     8                       7
Flow                                             102   7 |    53    10           9           5    18     5                 2      
PropertyChanges                                   89   8 |    10     1    23     8           4    16     1    26                  
ScriptAction                                      85   9 |     5     2     9     6    10    37     4    11           1            
Grid                                              85   8 |    48     2           1     9    14     3     5           3            
PathSvg                                           84   5 |    26          11           3    28          16                        
Button                                            84   4 |                       8                64     6                       6
Flickable                                         79  11 |     2     5     2     1    13    14    24    10     5           1     2
TapHandler                                        77   9 |    29     6     5           8     7     7    11           1           3
DelegateChoice                                    70   3 |                23    45     2                                          
OpacityMask                                       67   2 |                      39                      28                        
ShaderEffectSource                                65   7 |    23     7     4           1    15    11     4                        
Scale                                             64   8 |     8     2     2           7    22     8     5          10            
WheelHandler                                      63   9 |    21    11           2     8     6     4     8           1           2
PropertyAnimation                                 62   6 |           6     1    17    12          25           1                  
ScrollBar                                         53   9 |     2     7     1     3    13    10    13     1                       3
PathArc                                           53   4 |     5    32    12                 4                                    
TextInput                                         53   9 |     3     7           2     4     6    22     5           1     3      
FrameAnimation                                    52   9 |    15           4     3     7    15     1     5     1                 1
Popup                                             45   8 |     3    20           3     4     3     7     3                 2      
Instantiator                                      43   9 |    12    11     2     1     4     3     4     3                       3
AnchorChanges                                     39   4 |           2    13     9                      15                        
FontMetrics                                       37   5 |    16     1                 7     9                                   4
TextField                                         34   9 |     1     1     1     4     3          14     5           3           2
RotationAnimation                                 34   8 |     1     1     2     7     1    12     3     7                        
Switch                                            34   6 |                 1     2          23     6     1                       1
DragHandler                                       29   6 |    13                 3     1     3     1     8                        
PathAngleArc                                      29   7 |     9           1     4     3           3     7           2            
SpringAnimation                                   27   5 |           3                      20     1     1           2            
Matrix4x4                                         27   2 |                16                11                                    
DropArea                                          25   6 |     5     2           4           3     7     4                        
FolderListModel                                   21   6 |    10     2           2           3           3           1            
Slider                                            19   7 |           2     2     2           2           4     6                 1
IntValidator                                      18   5 |     6     1                       1     7     3                        
Rotation                                          17   5 |     4           1           1     6           5                        
GridView                                          17   9 |     2     1           1     2     3     2     4           1     1      
FontLoader                                        16   5 |     7     1     1                 6           1                        
LinearGradient                                    16   5 |     2     3     2           1     8                                    
ScrollView                                        16   6 |           1           3     3           7     1                 1      
SwipeView                                         13   3 |                       7                       2     4                  
ParticleSystem                                    13   2 |                                  11                 2                  
ImageParticle                                     13   2 |                                  11                 2                  
Emitter                                           13   2 |                                  11                 2                  
AngleDirection                                    13   2 |                                  11                 2                  
TextEdit                                          12   4 |     5                             1     5     1                        
TextArea                                          12   4 |     1           1     4                 6                              
AnimatedImage                                     11   7 |     2     1     2     1           1     1           3                  
StackView                                         11   7 |     1           2     2           1     2     1     2                  
VideoOutput                                       11   4 |     1           1                 6     3                              
BusyIndicator                                     11   4 |           3     1                             6                       1
Action                                            11   1 |                      11                                                
Wander                                            11   1 |                                  11                                    
RotationAnimator                                  10   3 |     4                       2           4                              
MediaPlayer                                       10   4 |     2     1                       5     2                              
Synchronizer                                      10   1 |                      10                                                
SmoothedAnimation                                 10   3 |                       5                       4     1                  
StackLayout                                        9   4 |           4                             2     2     1                  
DelegateChooser                                    9   3 |                 3     5     1                                          
ProgressBar                                        9   4 |                 1     4                       3                       1
AnchorAnimation                                    9   3 |                 1     5                       3                        
ListElement                                        9   3 |                       1           5     3                              
Control                                            8   3 |     6     1                                                           1
ButtonGroup                                        8   3 |           5     2                             1                        
RegularExpressionValidator                         8   4 |                                   2     3     2                       1
ToolTip                                            7   5 |     2                 1     2           1     1                        
PathPolyline                                       7   4 |     2           2     2                 1                              
TabButton                                          7   3 |                 1     4                       2                        
DropShadow                                         7   2 |                       3                       4                        
AudioOutput                                        6   4 |     1     1                       2     2                              
PathMove                                           6   3 |     1     4     1                                                      
```

## A2. Quickshell singleton, enum and attached members (module names from import lines removed)
```

### member
name                                           tot repos |   dux noct4 caele  end4  omar  serp  ambx  stat  zaph  octa  doan  bing
Quickshell.execDetached                          609  11 |    99   151    15   143    30   122    14    14     7     3          11
Quickshell.screens                               484  12 |   134   125     3    26    32    79    22    42     2     8     3     8
Quickshell.env                                   445  12 |   120    52     7     1   114    58    53    17     8     7     5     3
WlrLayershell.namespace                          206  10 |    39    19     2    31    31    29    17    21          10     7      
WlrLayershell.layer                              196  11 |    40    16     5    19    23    24    24    21          13     7     4
ExclusionMode.Ignore                             150  12 |    10    18     4    17    22    21    21    19     3     4     7     4
WlrLayershell.keyboardFocus                      148  11 |    36     7     3    15    22    12    22    14           8     7     2
WlrLayer.Overlay                                 139  11 |    35     6     4    17    17    15    13     9          12     7     4
UPower.displayDevice                             136  11 |     4     2    23     6    14    71     1     1     9     1           4
WlrKeyboardFocus.None                            123  11 |    48     6     3     3    18     8    19    10           3     3     2
NotificationUrgency.Critical                     101   8 |    16           1    11     2          53     6                 9     3
Quickshell.shellDir                               83   5 |     4    76                 1           1     1                        
Quickshell.iconPath                               77  11 |    12     6    17    18     5     3     4     4           5     2     1
DesktopEntries.heuristicLookup                    76   8 |    29    26     2     5     2     6           5           1            
Bluetooth.defaultAdapter                          73   9 |     1     1     7    27     1    33           1           1           1
ToplevelManager.toplevels                         66   8 |    24    20           5     3     5     3     4                       2
WlrLayer.Top                                      62  10 |    25    10     1     1     3     3     9     8     1     1            
WlrKeyboardFocus.Exclusive                        60  10 |    15     3     2     3    11     4     8     8                 4     2
WlrLayershell.exclusionMode                       55   6 |     9    19     4                 3          16           4            
DesktopEntries.applications                       54   9 |     4     7     1     3     7    27           1           2           2
PowerProfiles.profile                             54   7 |    11           5    17     2     6                11                 2
ToplevelManager.activeToplevel                    53   8 |    12    19           5     4     6     1     2     4                  
Hyprland.dispatch                                 53   7 |    12     1     1    19     7     6                 7                  
DesktopEntries.byId                               52   7 |     3    22           3     5    15                       3           1
Quickshell.shellPath                              47   4 |                 3    31                                   4           9
Hyprland.toplevels                                45   6 |    21     7     1           8     7     1                              
Hyprland.focusedMonitor                           39   7 |     7     1     1    15     8     3                       4            
WlrKeyboardFocus.OnDemand                         39   8 |    10     4     2    13     1     2           2           5            
Hyprland.workspaces                               39   8 |    10     7     1     4     3    11                       2     1      
Mpris.players                                     39  11 |     1     4     1    11     4     8     2     4     2           1     1
SystemTray.items                                  37  11 |     8    13     3     4     1     2           1     2     1     1     1
PowerProfile.PowerSaver                           35   8 |     8     6     4    10     2     3                 1                 1
Pipewire.defaultAudioSink                         35  12 |     1     2     1     4     3     1     2     4     3     2    11     1
MprisPlaybackState.Playing                        32   7 |    11     7           3           4     4           2           1      
Pipewire.nodes                                    32  10 |     3     3     2     2    12     2     2     1     2                 3
PowerProfile.Balanced                             32   7 |     5     8     2    13           2                 1                 1
PowerProfile.Performance                          31   8 |     7     6     4     8     2     2                 1                 1
UPowerDeviceState.Charging                        29  10 |     6     1     3     1     1    10           1     4     1           1
FileViewError.FileNotFound                        29   7 |    12           1     6           2           6     1                 1
Intersection.Subtract                             28   4 |    16     9     1                             2                        
Hyprland.monitorFor                               27   5 |     2           1    10     9                             5            
NotificationUrgency.Normal                        25   6 |     5                 2     1          10     6                 1      
Pipewire.defaultAudioSource                       25  10 |     1     1     1     4     8     1     1     4     3                 1
Hyprland.monitors                                 24   5 |     9           1           2    11                       1            
QsWindow.window                                   24   4 |                13     6           4                 1                  
Edges.Bottom                                      21   5 |     2                10     2                 3                       4
Quickshell.clipboardText                          21   5 |     1           1    13                       2                       4
WlrLayer.Bottom                                   21   9 |     3     2     1     2     3     5     1     1     3                  
Hyprland.focusedWorkspace                         21   4 |     8           1                 7                 5                  
UPowerDeviceState.FullyCharged                    21   7 |     1     1     4           3    10           1                       1
Edges.Top                                         20   4 |     2                13     2                 3                        
MprisLoopState.Track                              20   5 |     3           4                       9     2                       2
Networking.wifiEnabled                            20   5 |           2                 3     6           2                       7
WlrLayershell.exclusiveZone                       19   2 |    18                                                     1            
Networking.devices                                19   5 |                             3     9           3           1           3
BackgroundEffect.blurRegion                       18   3 |     8     3                                                           7
Hyprland.refreshToplevels                         18   6 |     6     2     2           4     2                       2            
Hyprland.refreshWorkspaces                        18   5 |     6     2     3           4                             3            
UPower.onBattery                                  18   4 |     1           5          11                 1                        
Pipewire.ready                                    18   4 |     1    15                                   1                       1
Bluetooth.devices                                 17   5 |     3           5     4     2                 3                        
WlrLayer.Background                               17   7 |     6     2     1           1     3     1     3                        
PamResult.Success                                 17  10 |     3     1     2     2     2     2     1     2     1                 1
MprisLoopState.Playlist                           17   5 |     2           2                       9     2                       2
MprisPlaybackState.Stopped                        16   3 |     6                             9                                   1
BluetoothDeviceState.Connecting                   16   5 |     4     2     4                             3                       3
Hyprland.refreshMonitors                          16   4 |     5           2           7                             2            
MprisLoopState.None                               16   6 |     3           2     1                 6     3                       1
ExclusionMode.Normal                              16   5 |                       1     2     1     8     4                        
BluetoothDeviceState.Disconnecting                15   5 |     1     4     4                             3                       3
SystemClock.Minutes                               14   3 |    10                 1                       3                        
SystemClock.Seconds                               13   7 |     7           1     1                             1     1     1     1
UPowerDeviceState.Discharging                     13   6 |     2                       3     4           1     2                 1
NotificationUrgency.Low                           13   4 |     6                       3                 1                 3      
WindowManager.windowsets                          11   2 |     5     6                                                            
Pipewire.preferredDefaultAudioSink                11  10 |     1     1     1     1     2     1     1     1     1                 1
PowerProfiles.hasPerformanceProfile               11   4 |     3                 2           5                                   1
Networking.connectivity                           11   3 |                             6                 4                       1
BluetoothAdapterState.Enabled                     11   1 |                                                                      11
Edges.Left                                        10   4 |     2                 3     2                 3                        
Edges.Right                                       10   4 |     2                 3     2                 3                        
UPowerDeviceState.PendingCharge                   10   8 |     1     1     3     1     1                 1           1           1
FileViewError.toString                            10   3 |     4                                         4                       2
Pipewire.preferredDefaultAudioSource              10  10 |     1     1     1     1     1     1     1     1     1                 1
QsMenuButtonType.None                             10   5 |           3           2     1                 3     1                  
Hyprland.activeToplevel                           10   3 |                 1                 7                             2      
WlrLayershell.Overlay                              9   1 |     9                                                                  
UPower.devices                                     9   5 |     2     4           1                       1                       1
WifiSecurityType.Open                              9   4 |                             1     1           3                       4
Intersection.Intersect                             8   3 |     3                                         2                       3
Status.Passive                                     8   4 |                 3     2     2                 1                        
DeviceType.Wifi                                    8   4 |                             1     3           2                       2
DeviceType.Wired                                   8   4 |                             1     3           2                       2
BluetoothAdapterState.Blocked                      8   2 |                                               3                       5
RegionShape.Ellipse                                7   1 |     7                                                                  
PamResult.Error                                    7   4 |     3           2     1     1                                          
I3.workspaces                                      7   2 |     3     4                                                            
Intersection.Xor                                   7   4 |           3     1                 2                       1            
BluetoothDeviceState.Connected                     7   1 |                 7                                                      
NetworkConnectivity.Full                           7   3 |                             5                 1                       1
WifiSecurityType.Owe                               7   4 |                             1     1           3                       2
PowerProfiles.degradationReason                    6   3 |     2           2                                                     2
QsMenuButtonType.RadioButton                       6   6 |     1     1           1                       1     1                 1
PamResult.MaxTries                                 6   3 |     3           2                                                     1
PamResult.Failed                                   6   3 |     3           2                                                     1
Quickshell.processId                               6   2 |     5                             1                                    
Bluetooth.adapters                                 6   4 |     1                 1                       3           1            
I3.dispatch                                        6   1 |     6                                                                  
Quickshell.inhibitReloadPopup                      6   3 |           2                       2                 2                  
Quickshell.reload                                  6   3 |                       1           4           1                        
PwNodeType.AudioSource                             6   2 |                       1                                               5
Networking.wifiHardwareEnabled                     6   2 |                                               1                       5
Hyprland.usingLua                                  5   2 |     2                             3                                    
Pipewire.linkGroups                                5   2 |                       2     3                                          
Intersection.Combine                               5   2 |                                   1           4                        
ConnectionState.toString                           5   2 |                                               3                       2
QsMenuButtonType.CheckBox                          4   4 |     1                 1                       1     1                  
WlrLayershell.margins                              4   2 |     3                                   1                              
UPowerDeviceState.Unknown                          4   3 |     2                                         1                       1
FileViewError.Success                              4   1 |     4                                                                  
UPowerDeviceType.Battery                           4   3 |           1                                   1                       2
ExclusionMode.Auto                                 4   2 |           3                                         1                  
WifiSecurityType.Sae                               4   3 |                                   1           1                       2
PopupAdjustment.None                               3   2 |     2                 1                                                
PerformanceDegradationReason.None                  3   3 |     1           1                                                     1
PerformanceDegradationReason.LapDetected           3   3 |     1           1                                                     1
UPowerDeviceState.Empty                            3   2 |     2                                         1                        
MprisPlaybackState.Paused                          3   1 |     3                                                                  
UPowerDeviceType.BluetoothGeneric                  3   2 |     2                                                                 1
UPowerDeviceType.Headphones                        3   2 |     2                                                                 1
UPowerDeviceType.Headset                           3   2 |     2                                                                 1
UPowerDeviceType.Keyboard                          3   2 |     2                                                                 1
UPowerDeviceType.Mouse                             3   2 |     2                                                                 1
UPowerDeviceType.Speakers                          3   2 |     2                                                                 1
Quickshell.iconFile                                3   1 |     3                                                                  
PwNodeType.VideoSource                             3   2 |     2                 1                                                
UPowerDeviceType.LinePower                         3   2 |           2                                                           1
PopupAdjustment.Slide                              3   2 |                       1     2                                          
PopupAdjustment.SlideX                             3   2 |                       2                       1                        
ConnectionFailReason.NoSecrets                     3   3 |                             1                 1                       1
ConnectionFailReason.WifiAuthTimeout               3   3 |                             1                 1                       1
WifiSecurityType.Wpa2Eap                           3   2 |                             2     1                                    
WifiSecurityType.WpaEap                            3   2 |                             2     1                                    
Networking.connectivityCheckEnabled                3   3 |                             1                 1                       1
NetworkConnectivity.Limited                        3   2 |                             2                 1                        
WlrLayershell.cursorShape                          3   1 |                             3                                          
WifiSecurityType.WpaPsk                            3   3 |                                   1           1                       1
WifiSecurityType.Wpa2Psk                           3   3 |                                   1           1                       1
Quickshell.statePath                               3   2 |                                         1                             2
Quickshell.hasThemeIcon                            3   1 |                                               3                        
BluetoothDeviceState.toString                      3   2 |                                               1                       2
WifiSecurityType.toString                          3   2 |                                               2                       1
ConnectionState.Disconnected                       3   2 |                                               2                       1
Quickshell.iconThemeRevision                       2   1 |     2                                                                  
SystemClock.Hours                                  2   1 |     2                                                                  
PerformanceDegradationReason.HighTemperature       2   2 |     1           1                                                      
WindowManager.screenProjection                     2   1 |     2                                                                  
WlrLayershell.releaseKeyboardFocus                 2   1 |     2                                                                  
UPowerDeviceState.PendingDischarge                 2   2 |     1                                         1                        
UPowerDeviceType.toString                          2   2 |     1                                                                 1
UPowerDeviceType.Touchpad                          2   2 |     1                                                                 1
UPowerDeviceType.Pen                               2   2 |     1                                                                 1
UPowerDeviceType.GamingInput                       2   2 |     1                                                                 1
UPowerDeviceType.Phone                             2   2 |     1                                                                 1
UPowerDeviceType.Tablet                            2   2 |     1                                                                 1
UPowerDeviceType.MediaPlayer                       2   2 |     1                                                                 1
UPowerDeviceType.Wearable                          2   2 |     1                                                                 1
BluetoothAdapter.Blocked                           2   1 |           2                                                            
BluetoothDevice.Disconnecting                      2   1 |           2                                                            
BluetoothDevice.Connecting                         2   1 |           2                                                            
SystemTray.Passive                                 2   1 |           2                                                            
BluetoothDeviceState.Disconnected                  2   2 |                 1                             1                        
PamError.toString                                  2   1 |                 2                                                      
PopupAdjustment.ResizeY                            2   1 |                       2                                                
Networking.backend                                 2   2 |                             1                 1                        
NetworkBackendType.NetworkManager                  2   2 |                             1                 1                        
ConnectionFailReason.WifiNetworkLost               2   2 |                             1                                         1
Networking.canCheckConnectivity                    2   2 |                             1                 1                        
NetworkConnectivity.Portal                         2   2 |                             1                 1                        
Networking.checkConnectivity                       2   2 |                             1                 1                        
UPowerDevice.Charging                              2   1 |                                         2                              
Quickshell.dataPath                                2   1 |                                         2                              
BluetoothAdapterState.Enabling                     2   2 |                                               1                       1
BluetoothAdapterState.Disabling                    2   2 |                                               1                       1
ConnectionState.Connecting                         2   1 |                                               2                        
PopupAdjustment.Flip                               2   2 |                                                     1           1      
Greetd.state                                       2   1 |                                                     2                  
UPowerDeviceState.toString                         2   1 |                                                                       2
BluetoothAdapterState.Disabled                     2   1 |                                                                       2
PwNodeType.AudioOutStream                          2   1 |                                                                       2
Quickshell.springCoefficients                      1   1 |     1                                                                  
```

## A3. External commands at spawn sites in QML/JS
```
total sites 1811
Counter({'argv': 879, 'shell-string': 594, 'dynamic': 312, 'shell-script-file': 52, 'script-file': 9})
cmd                                tot repos |   dux nocta caele  end4 omarc serpa ambxs stati zaphk octas doann bingo
mkdir                               100   9 |    16    21          12     8    19     8    13           2     1      
brightnessctl                        27   9 |           2     3     3     1           5           4     1     4     4
awk                                  14   9 |     3     1           2     1     1     1           1           3     1
rm                                   80   8 |    14    16           9     6    26     6     1           2            
cat                                  54   8 |    11     9     3     1          10    12                 3     5      
find                                 21   8 |     4     3           1     4           6     1                 1     1
hyprctl                              48   7 |    11     5     4    15     6     5                             2      
wl-copy                              41   7 |          15     2     5     4    10           3           2            
grep                                 37   7 |     6     1           3     1    14     5                       7      
nmcli                                37   7 |          12     3    12     1                 5                 2     2
systemctl                            31   7 |     8     6           5           1           4     6                 1
xdg-open                             44   6 |     1    10           1          16    15                             1
python3                              37   6 |           9                 5    19           2                 1     1
curl                                 27   6 |           4           4     7     2     9           1                  
script:dynamic                       22   6 |           1                      13     1     4     1     2            
cut                                  12   6 |     2     2                       5     1                 1     1      
head                                  9   6 |     1                 1     1     1     1                       4      
ddcutil                              17   5 |           4     3     3                 4     3                        
cp                                   14   5 |     5     1                       5     2     1                        
ls                                   10   5 |     1                 5                 1                       2     1
which                                 6   5 |           1           1     1           1     2                        
notify-send                          28   4 |     3           2    17                       6                        
niri                                 18   4 |     6                             5           4                       3
wpctl                                13   4 |     3     8           1     1                                          
test                                 10   4 |     4     2           1                 3                              
readlink                              9   4 |     1                       6     1                                   1
sed                                   9   4 |           4           2           1                             2      
pkill                                 6   4 |     1     1           2     2                                          
tr                                    6   4 |     1                       3     1     1                              
wl-paste                              4   4 |           1           1     1     1                                    
qs                                   18   3 |           1          16     1                                          
loginctl                             14   3 |           6           7                             1                  
cliphist                             12   3 |           7                                               3           2
pactl                                11   3 |     7                       1                                         3
mmsg                                 11   3 |           4                       5                 2                  
flatpak                              10   3 |     3                 6                 1                              
mv                                    8   3 |     1                             5     2                              
touch                                 7   3 |     5                             1     1                              
sleep                                 4   3 |     1                 2     1                                          
dirname                               4   3 |                       1                 1                 2            
udevadm                               4   3 |                                   2                       1           1
nm-connection-editor                  3   3 |     1                                   1                             1
cava                                  3   3 |     1                 1                                               1
wc                                    3   3 |     1                 1                 1                              
base64                                3   3 |           1                             1                             1
easyeffects                          12   2 |                       3                 9                              
umbriel                              11   2 |     5                             6                                    
pkexec                               10   2 |     7                       3                                          
getent                               10   2 |     9     1                                                            
asdbctl                               7   2 |           4     3                                                      
swaymsg                               5   2 |     1                             4                                    
hostname                              5   2 |     1                                   4                              
bluetoothctl                          5   2 |           2                             3                              
grim                                  5   2 |                       3           2                                    
khal                                  4   2 |     3     1                                                            
magick                                4   2 |                       3     1                                          
hyprpicker                            4   2 |                       3                       1                        
whoami                                4   2 |                       2                 2                              
busctl                                4   2 |                             2                                         2
ln                                    4   2 |                             1     3                                    
kill                                  3   2 |     2                 1                                                
identify                              3   2 |           1           2                                                
stat                                  3   2 |           1                 2                                          
reboot                                3   2 |                       1                             2                  
pavucontrol                           3   2 |                                         2                             1
--                                    2   2 |     1                                         1                        
labwc                                 2   2 |     1     1                                                            
null                                  2   2 |     1                                                           1      
pgrep                                 2   2 |     1                       1                                          
basename                              2   2 |     1     1                                                            
ps                                    2   2 |     1                       1                                          
git                                   2   2 |     1     1                                                            
systemd-inhibit                       2   2 |           1                                         1                  
nvidia-smi                            2   2 |           1                                                           1
fprintd-list                          2   2 |                       1     1                                          
lscpu                                 2   2 |                       1                                               1
sort                                  2   2 |                             1                                   1      
lsblk                                 2   2 |                                   1                                   1
df                                    2   2 |                                   1                                   1
blueman-manager                       2   2 |                                         1                             1
tail                                  2   2 |                                         1                             1
gsettings                             2   2 |                                               1                 1      
kitty                                 2   2 |                                                                 1     1
dms                                  42   1 |    42                                                                  
serpantinum-core                     37   1 |                                  37                                    
kwriteconfig6                        25   1 |                                                                25      
warp-cli                             10   1 |                      10                                                
pidof                                 9   1 |                       9                                                
dms-greeter                           8   1 |     8                                                                  
ffmpeg                                8   1 |                                   8                                    
tmux                                  8   1 |                                         8                              
ambxst                                8   1 |                                         8                              
tailscale                             7   1 |                             7                                          
omarchy-dock                          7   1 |                             7                                          
gpurecording                          6   1 |                                                     6                  
setpriv                               5   1 |                             5                                          
omarchy-models                        5   1 |                             5                                          
owe                                   5   1 |                             5                                          
axctl                                 5   1 |                                         5                              

single-repo, <5: mixer(dux:4), wpexec(dux:4), wlr-randr(nocta:4), file(end4:4), killall(end4:4), ydotool(end4:4), omarchy-shell(omarc:4), --cache-dir(serpa:4), jq(serpa:4), xdg-mime(stati:4), sudo(dux:3), true(dux:3), id(dux:3), script:-c(nocta:3), omarchy-voice(omarc:3), omarchy-camera(omarc:3), omarchy-tailscale-bridge(omarc:3), chmod(omarc:3), script:lock.sh(serpa:3), script:search_control.sh(serpa:3), python(bingo:3), script:gtk.sh(dux:2), wireplumber(dux:2), uname(dux:2), efibootmgr(dux:2), gh(dux:2), QQ(dux:2), rfkill(nocta:2), fc-list(nocta:2), xmllint(caele:2), ping(caele:2), trans(end4:2), omarchy-powerprofiles-set(omarc:2), omarchy-battery-limit(omarc:2), omarchy-audio-output-set-default(omarc:2), omarchy-audio-sink-availability(omarc:2), omarchy-brightness-display(omarc:2), omarchy-network-wifi(omarc:2), omarchy-network-band(omarc:2), omarchy-network-status(omarc:2), omarchy-network-qr(omarc:2), omarchy-sudo-passwordless(omarc:2), omarchy-hyprland-workspace-layout-current(omarc:2), omarchy-default-agent(omarc:2), omarchy-theme-bg-boot-intro(omarc:2), flock(omarc:2), omarchy-launch-floating-terminal-with-presentation(omarc:2), omarchy-bar(omarc:2), script:reboot.sh(serpa:2), script:poweroff.sh(serpa:2), script:art_fetch.sh(serpa:2), script:settings.sh(serpa:2), zenity(ambxs:2), poweroff(zaphk:2), debian(dux:1), script:qt.sh(dux:1), -H(dux:1), dcal(dux:1), dsearch(dux:1), uwsm(dux:1), --firmware-setup(dux:1), pw(dux:1), --user-agent(dux:1), shuf(dux:1), plugged(dux:1), service(dux:1), tee(dux:1), od(dux:1), chpasswd(dux:1), connection(nocta:1), nproc(nocta:1), fastfetch(nocta:1), gnome-calendar(nocta:1), fprintd-verify(nocta:1), quickshell(caele:1), caelestia(caele:1), script:least-busy-region-venv.sh(end4:1), secret-tool(end4:1), script:random_konachan_wall.sh(end4:1), recognize-music.sh(end4:1), __VAR__(end4:1), hyprlock(end4:1), hyprsunset(end4:1), checkupdates(end4:1), omarchy-battery-low(omarc:1), script:probe.sh(omarc:1), omarchy-update-available(omarc:1), omarchy-audio-input-set-default(omarc:1), omarchy-audio-output-sink(omarc:1), omarchy-bluetooth(omarc:1), omarchy-network-suggest-timezone(omarc:1), omarchy-disk-speedtest(omarc:1), dropbox-cli(omarc:1), timedatectl(omarc:1), omarchy-display-text-size(omarc:1), omarchy-monitor-state(omarc:1), omarchy-audio-mv7plus(omarc:1), omarchy-battery-status(omarc:1), omarchy-powerprofiles-list(omarc:1), script:disk-recovery-key.sh(omarc:1), omarchy-network-speedtest(omarc:1), omarchy-tailscale-send(omarc:1), omarchy-network-password(omarc:1), omarchy-security-passwordless-login(omarc:1), omarchy-reminder(omarc:1), omarchy-capture-screenrecording(omarc:1), xkbcli(omarc:1), omarchy-agent-account-add(omarc:1), omarchy-bar-text-color(omarc:1), omarchy-theme-remove(omarc:1), script:list.sh(omarc:1), script:poster.sh(omarc:1), gdbus(omarc:1), omarchy-menu-keybindings(omarc:1), udisksctl(omarc:1), fc-match(omarc:1), omarchy-theme-bg-set(omarc:1), omarchy-hw-display(omarc:1), inotifywait(omarc:1), omarchy-runs-hyprsunset(omarc:1), omarchy-launch-app(omarc:1), omarchy-menu-timezone(omarc:1), omarchy-region(omarc:1), omarchy-agent(omarc:1), had_history(omarc:1), omarchy-hyprland-session-lock-stranded(omarc:1), omarchy-system-wake(omarc:1), omarchy-brightness-keyboard(omarc:1), xdg-terminal-exec(omarc:1), omarchy-hw-laptop-closed(omarc:1), pw-play(serpa:1), serpantinum-audio(serpa:1), script:location.sh(serpa:1), script:location_manual.sh(serpa:1), script:weather.sh(serpa:1), xdg-user-dir(serpa:1), script:pam_without_fingerprint.sh(serpa:1), script:suspend.sh(serpa:1), script:equalizer.sh(serpa:1), script:bluetooth_panel_logic.sh(serpa:1), script:exit.sh(serpa:1), lspci(serpa:1), compgen(serpa:1), bash(serpa:1), ski(serpa:1), faillock(ambxs:1), HL_INITIAL_WORKSPACE_TOKEN(ambxs:1), gio(ambxs:1), mkfifo(ambxs:1), gradia(ambxs:1), disown(ambxs:1), script:lock_snapshot.sh(stati:1), script:themeset_system_color_scheme.sh(stati:1), date(zaphk:1), uptime(zaphk:1), script:session.sh(zaphk:1), script:download_emojis.sh(octas:1), script:set.sh(doann:1), awww(doann:1), top(doann:1), free(doann:1), sensors(doann:1), websocat(bingo:1), matugen(bingo:1), qrencode(bingo:1), iw(bingo:1), pacman(bingo:1)
```

## A4. Commands named anywhere in QML, JS or shipped scripts (repos of 12)
```
audio              wpctl 7, pavucontrol 6, pactl 5, pw-dump 2, easyeffects 2, pw-cli 1, pamixer 0
brightness         brightnessctl 10, ddcutil 6
network            nmcli 9, iw 4, nm-connection-editor 3, rfkill 3, iwctl 0
bluetooth          bluetoothctl 4, blueman-manager 2
session/power      systemctl 10, loginctl 9, poweroff 8, systemd-inhibit 3
clipboard          wl-copy 9, cliphist 6, wl-paste 4
screenshot/record  tesseract 5, grim 4, satty 4, hyprpicker 3, wf-recorder 3, gpu-screen-recorder 3, slurp 2, swappy 2, hyprshot 0
compositor         hyprctl 8, niri 6, mmsg 4, swaymsg 3
night light        wlsunset 2, hyprsunset 2, gammastep 0
wallpaper/theme    matugen 8, gsettings 8, magick 6, ffmpeg 6, awww 2, swww 1, mpvpaper 1, wallust 1
media              playerctl 4, cava 4, mpc 0
sysinfo            top 9, free 6, nvidia-smi 5, uptime 5, df 4, sensors 2, lscpu 2, upower 1
updates            pacman 7, checkupdates 4, flatpak 4, yay 3, paru 3
web                curl 9, wget 1
notify             notify-send 8
open/run           xdg-open 9, uwsm 3, gtk-launch 2
input              wtype 4, ydotool 1, xkbcli 1
text               find 11, awk 10, jq 8, sed 8, grep 8, python3 8
calendar           khal 2, vdirsyncer 0
calc/launch        qalc 3, fzf 1
monitoring         udevadm 4, inotifywait 1

brightnessctl        ['ambx', 'bing', 'caele', 'doan', 'end4', 'noct4', 'octa', 'omar', 'stat', 'zaph']
nmcli                ['ambx', 'bing', 'caele', 'doan', 'dux', 'end4', 'noct4', 'omar', 'stat']
systemctl            ['ambx', 'bing', 'caele', 'dux', 'end4', 'noct4', 'omar', 'serp', 'stat', 'zaph']
wl-copy              ['bing', 'caele', 'dux', 'end4', 'noct4', 'octa', 'omar', 'serp', 'stat']
cliphist             ['bing', 'dux', 'end4', 'noct4', 'octa', 'stat']
hyprctl              ['ambx', 'caele', 'doan', 'dux', 'end4', 'noct4', 'omar', 'serp']
grim                 ['end4', 'omar', 'serp', 'stat']
slurp                ['end4', 'omar']
matugen              ['ambx', 'bing', 'doan', 'dux', 'end4', 'noct4', 'serp', 'stat']
ddcutil              ['ambx', 'caele', 'end4', 'noct4', 'omar', 'stat']
curl                 ['ambx', 'bing', 'dux', 'end4', 'noct4', 'octa', 'omar', 'serp', 'zaph']
cava                 ['bing', 'dux', 'end4', 'noct4']
checkupdates         ['bing', 'dux', 'end4', 'omar']
wpctl                ['ambx', 'dux', 'end4', 'noct4', 'omar', 'serp', 'stat']
pactl                ['bing', 'dux', 'end4', 'omar', 'serp']
hyprsunset           ['end4', 'omar']
wlsunset             ['ambx', 'noct4']
gpu-screen-recorder  ['ambx', 'omar', 'serp']
nvidia-smi           ['ambx', 'bing', 'caele', 'noct4', 'omar']
magick               ['dux', 'end4', 'noct4', 'omar', 'serp', 'stat']
```

## A5. Timers
```
bucket       one-shot repeat |   dux nocta caele  end4 omarc serpa ambxs stati zaphk octas doann bingo (repeat only)
<=50ms            115     25 |           3     2     3     3     5     3     3     2                 1
51-250ms          175     33 |     2     9           1     3     6     5     6                       1
251-999ms         140     25 |           3     3     1     4     1     2     2     9                  
1s                 85     52 |     1     9     1     1     6     9    12     9     2     1           1
>1-5s             137     40 |           4     2          18     4     5     3                 2     2
>5-30s             45     22 |           3     1           6     6     1     3                       2
>30-60s             7     14 |           3                             4     4     1                 2
>1-60min            3     20 |           2     2           3     3     3     3     1                 3
>1h                 0      0 |                                                                        
dynamic           346     79 |    34    12     6     5     7    11           4                        
totals one-shot 1053 repeat 310
{'dux': (312, 37), 'noctalia-v4': (114, 48), 'caelestia': (25, 17), 'end4': (47, 11), 'omarchy': (130, 50), 'serpantinum': (232, 45), 'ambxst': (75, 35), 'statindet': (72, 37), 'zaphkiel': (11, 15), '
Counter({'other/indirect': 236, 'clock': 46, 'spawns process': 14, 'reads file': 14})

        50 spawns omarc services/BackgroundIntro.qml:477 run[-] { if ( ! root . cover & & ! root . themeToken ) stop ( ) else if ( ! frameStatus . running ) frameStatus . run
      1000 spawns zaphk Data/Time.qml:23 run[true] proc . running = true
      2000 spawns doann bar/SystemInfo.qml:109 run[true] { cpuProc . running = true memProc . running = true netProc . running = true batteryProc . running = true temp
      4000 spawns omarc network/Panel.qml:1207 run[root . opened] { if ( bandProc . running ) return bandProc . command = [ "omarchy-network-band" ] bandProc . running = true }
      5000 spawns omarc audio/Panel.qml:685 run[root . opened] { if ( ! sinkAvailabilityProc . running ) sinkAvailabilityProc . running = true if ( ! sourceAvailabilityProc 
      5000 spawns ambxs services/EasyEffectsService.qml:218 run[root . available & & ! SuspendManager . isSuspending] { bypassStateProcess . running = true ; activePresetsProcess . running = true ; }
      5000 spawns stati Services/UiPreferences.qml:741 run[true] { if ( ! systemThemeWriter . running & & ! root . systemThemeWriteQueued ) themePoller . running = true ; }
     15000 spawns nocta Networking/NetworkService.qml:169 run[ProgramCheckerService . nmcliAvailable & & ( root . ethernet] connectivityCheckProcess . running = true
     30000 spawns bingo hardware/GpuMonitor.qml:76 run[gpuState . pciId = = = ""] gpuDiscovery . run ( )
     60000 spawns nocta Cards/ProfileCard.qml:99 run[true] uptimeProcess . running = true
     60000 spawns zaphk Data/Resources.qml:91 run[Dat . Globals . notchState = = "FULLY_EXPANDED" & & Dat . Gl] { uptime . running = true ; }
   1800000 spawns zaphk Data/Weather.qml:27 run[true] { proc . running = true }
Timing . pollFast spawns dux Services/CalendarDankBackend.qml:109 run[root . enabled & & ! root . connected & & ( root . preferred] { root . _rediscoverMisses + + ; if ( ! discoverProcess . running ) 
popupWindowRoot . hasPendingOps ? 1000 : spawns serpa network/NetworkPopup.qml:1491 run[popupWindowRoot . visible & & popupWindowRoot . activeMode =] { if ( ! btProfilePoller . running ) btProfilePoll
         1 reads  end4 services/ResourceUsage.qml:62 run[true] { fileMeminfo . reload ( ) fileStat . reload ( ) const textMeminfo = fileMeminfo . text ( ) memoryTotal = Numb
        10 reads  end4 services/DateTime.qml:28 run[true] { fileUptime . reload ( ) ; const textUptime = fileUptime . text ( ) ; const uptimeSeconds = Number ( textUpti
       200 reads  nocta Keyboard/LockKeysService.qml:138 run[root . shouldRun & & fileView . isWanted] fileView . reload ( )
      1000 reads  zaphk Data/Resources.qml:65 run[Dat . Globals . notchState = = "FULLY_EXPANDED" & & Dat . Gl] { cpuInfo . reload ( ) ; memInfo . reload ( ) ; }
      2000 reads  bingo services/HardwareService.qml:25 run[true] { uptimeFile . reload ( ) ; root . cpu . refresh ( ) ; root . gpu . refresh ( ) ; root . memory . refresh ( ) 
      2000 reads  bingo services/TrafficService.qml:106 run[true] netDev . reload ( )
     15000 reads  caele utils/SysInfo.qml:113 run[true] fileUptime . reload ( )
     30000 reads  serpa info/SystemInfo.qml:31 run[root . uptimeConsumers > 0] uptimeFile . reload ( )
    900000 reads  caele lock/WeatherInfo.qml:23 run[true] Weather . reload ( )
root . cpuUsageIntervalMs reads  nocta System/SystemStatService.qml:352 run[root . shouldRun] { cpuStatFile . reload ( ) ; updateCpuTemperature ( ) ; }
root . cpuFreqIntervalMs reads  nocta System/SystemStatService.qml:365 run[root . shouldRun] cpuInfoFile . reload ( )
root . loadAvgIntervalMs reads  nocta System/SystemStatService.qml:375 run[root . shouldRun] loadAvgFile . reload ( )
root . memIntervalMs reads  nocta System/SystemStatService.qml:385 run[root . shouldRun] { memInfoFile . reload ( ) ; zfsArcStatsFile . reload ( ) ; }
root . networkIntervalMs reads  nocta System/SystemStatService.qml:412 run[root . shouldRun] netDevFile . reload ( )
```

## A6. Panel windows
```
repo           ['PanelWindow', 'anchored to all 4 edges', '4-edge + mask', 'with input mask', 'transparent', 'sets exclusion']
dux            [32, 22, 14, 21, 31, 32]
noctalia-v4    [19, 7, 2, 9, 17, 19]
caelestia      [2, 0, 0, 1, 2, 0]
end4           [32, 11, 4, 18, 29, 29]
omarchy        [23, 19, 7, 11, 23, 23]
serpantinum    [23, 15, 9, 14, 20, 22]
ambxst         [23, 10, 8, 19, 23, 22]
statindet      [21, 12, 10, 17, 21, 21]
zaphkiel       [1, 0, 0, 0, 1, 0]
octashell      [13, 1, 1, 2, 13, 9]
doannc         [8, 4, 0, 2, 7, 7]
bingo          [5, 2, 0, 2, 3, 4]
total [202, 103, 55, 116, 190, 188]
```

## A7. Self-written features (F = file name match, c = code match)
```
capability                       n   dux noct cael end4 omar serp ambx stat zaph octa doan bing
brightness service               12    F    F    F    F    F    F    F    F    F    F    c    F
app search / fuzzy ranking       11    F    F    F    F    F    F    F    F         F    F    F
wallpaper + palette              11    F    F    F    F         F    F    F    F    F    F    F
notification store/groups        11    F    F    F    F         F    F    F    F    F    F    F
custom slider/switch/button      11    F    F    F    F    F    F    F    F    F         F    F
own network service              10    F    F    F    F    c    F    F    F              c    F
system stats                     10    F    F    F    F    c    F    F         F         F    F
weather                          10    F    F    F    F    c    F    F    F    F              F
icon lookup overrides            10    F    F    c    c    c    c    c    F         c         F
clipboard history                 9    F    F         F    F    F    F    F         F         F
idle manager                      9    F    F    F    F    c    F    F    F                   F
calendar view/service             9    F    F    F    F         F    F    F    F    F          
OSD                               9    F    F    F    F    F    F    F                   F    F
translations                      9    F    F    F    F    F    F    F    F                   F
dock/taskbar grouping             9    F    F    F    F    F    F    F    F                   F
settings store + schema           8    F    F    F    F         F    F    F    F               
night light                       7    F    F         F    F    F    F    F                    
settings window                   7    F    F    F    F         F    F    F                    
popup / panel manager             7    F    F    F    F         F    F                        F
tooltip                           7    F    F         F    F         F    F                   F
audio spectrum                    7    F    F    F    F         F         F                   F
package updates                   7    F    F         F         F    F    F                   F
process wrapper w/ callback       7    F    c              c    F    F    c                   F
app usage / frecency store        6    F    c    F              c    F    F                    
keyboard layout / locks           6    F    F         F    F    F         F                    
screenshot / region pick          6    F         F    F         F    F    F                    
multi-compositor layer            4    F    F                   F    F                         
toast                             4    F    F    F         F                                   
lyrics                            4    F         F              F         F                    
mic/camera privacy                3    F              F         F                              
```
