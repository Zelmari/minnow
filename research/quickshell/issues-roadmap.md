# Quickshell in practice: complaints, numbers, requests, direction

Data fetched 2026-12-24. Quickshell clone at 9b0f339 (v0.3.2-11).
Bare numbers such as [#1052](https://github.com/quickshell-mirror/quickshell/issues/1052) are Quickshell issues or PRs. Other projects are prefixed: omarchy, dux (Dux Desktop, formerly DankMaterialShell), dqr (dux-qt-runtime), noctalia, caelestia.

## How this was done, and its limits

- Read through the GitHub API: 1,390 issues (884 open), 208 pull requests (89 open, 79 merged, 40 closed unmerged), 1,791 comments. 884 + 89 = the 973 "open" shown on the repository page.
- **Crash reports are counted apart.** 967 issues (646 open) carry the crash label or use the crash-reporter template. The other 423 (238 open) were classified by hand, one main theme each, so those counts are judgement calls.
- I read titles and labels for everything, plus the body and comments of the threads cited here. I did not read every crash thread. Crash causes come from keyword matches and from 511 parsed `report.txt` attachments.
- The older tracker (git.outfoxxed.me) is reachable, but issues are disabled there and the link redirects to GitHub. Nothing older could be recovered.
- Not covered: Reddit (unreachable from here, and searches returned no usable threads), Discord and Matrix.
- Pages marked (via summary) were read through a summarising fetch tool, so wording is second-hand.
- Almost all numbers in section 2 are user reports from one machine. None were reproduced here.

## 1. Complaints by theme

### 1a. Crash reports (967, 646 open)

Reports per month in 2026: Jan 51, Feb 38, Mar 53, Apr 53, May 28, Jun 32, Jul 32, Aug 72, Sep 126, Oct 111, Nov 117, Dec 34 so far. The rise follows Omarchy 4.0 (14 Aug 2026) shipping Quickshell by default. That means more users, not necessarily worse code (inferred). 184 reports have no description. 519 of the 646 open ones have no reply.

What the user was doing (keyword match, overlapping, approximate):

| Trigger | Reports |
|---|---|
| Reload, config edit, update, theme change | 188 |
| Monitor plug, DPMS, dock, scale | 141 |
| Suspend or wake | 106 |
| Lock or unlock | 92 |
| Audio or Bluetooth device change | 90 |
| Launcher or menu | 58 |
| Tray | 31 |
| Network | 26 |
| Low VRAM, games, local LLMs | 20 |

Where it died (511 stack traces, one bucket each):

| Top of stack | Traces |
|---|---|
| Other Qt Quick / Gui / Core frames | 193 (38%) |
| Creating QML objects (incubator, Repeater, delegates) | 134 (26%) |
| JS engine or binding evaluation | 80 (16%) |
| No Qt near the top | 33 (6%) |
| GTK3 platform theme (libgdk) | 16 |
| Fonts | 16 |
| Audio or multimedia libraries | 14 |
| Qt Wayland client | 13 |
| GPU driver or Qt RHI | 12 |

**Read this with care.** Dying inside Qt does not mean Qt is at fault. In the traces the maintainer diagnosed, the cause was often a Quickshell C++ object freed while QML still pointed at it: [#863](https://github.com/quickshell-mirror/quickshell/issues/863), [#879](https://github.com/quickshell-mirror/quickshell/issues/879), [#477](https://github.com/quickshell-mirror/quickshell/issues/477), [#567](https://github.com/quickshell-mirror/quickshell/issues/567), [#597](https://github.com/quickshell-mirror/quickshell/issues/597). The lesson for Minnow is about object lifetime across the script boundary, not only about avoiding Qt.

Clearest examples:

- All outputs disappear: [#919](https://github.com/quickshell-mirror/quickshell/issues/919), [#984](https://github.com/quickshell-mirror/quickshell/issues/984), [#1133](https://github.com/quickshell-mirror/quickshell/issues/1133), [#1340](https://github.com/quickshell-mirror/quickshell/issues/1340). Lock and mixed-DPI outputs: [#1155](https://github.com/quickshell-mirror/quickshell/issues/1155), [#1206](https://github.com/quickshell-mirror/quickshell/issues/1206).
- Delegate creation: [#1164](https://github.com/quickshell-mirror/quickshell/issues/1164), [#1014](https://github.com/quickshell-mirror/quickshell/issues/1014). Reload with live IPC handlers: [#956](https://github.com/quickshell-mirror/quickshell/issues/956), [#898](https://github.com/quickshell-mirror/quickshell/issues/898), [#972](https://github.com/quickshell-mirror/quickshell/issues/972).
- One malformed notification image aborts the whole shell: [#1065](https://github.com/quickshell-mirror/quickshell/issues/1065).
- A failed `fork()` in PAM leads to `kill(-1, SIGKILL)`, which ends the user's session: [#1275](https://github.com/quickshell-mirror/quickshell/issues/1275). The code only guards against pid 0 (`src/services/pam/conversation.cpp:55-57`, `:64-66`).
- GTK3 theme plugin sharing the shell's Wayland connection: [#1244](https://github.com/quickshell-mirror/quickshell/issues/1244), [#1024](https://github.com/quickshell-mirror/quickshell/issues/1024), [#1455](https://github.com/quickshell-mirror/quickshell/issues/1455), [#1632](https://github.com/quickshell-mirror/quickshell/issues/1632).
- Qt's own bug on monitor unplug is worked around by overriding a libwayland function in-process: `src/wayland/wl_proxy_safe_deref.cpp:18`.

### 1b. Everything else (423, 238 open)

| Theme | Total | Open | Clearest examples |
|---|---|---|---|
| Crash, written by hand | 62 | 44 | see 1a |
| Feature requests | 43 | 30 | section 3 |
| Build, packaging, install | 38 | 10 | [#10](https://github.com/quickshell-mirror/quickshell/issues/10), [#15](https://github.com/quickshell-mirror/quickshell/issues/15), [#29](https://github.com/quickshell-mirror/quickshell/issues/29) |
| Documentation, how-to, support | 34 | 6 | [#20](https://github.com/quickshell-mirror/quickshell/issues/20) |
| Tray, notifications, MPRIS, polkit, login | 33 | 24 | [#1065](https://github.com/quickshell-mirror/quickshell/issues/1065), [#862](https://github.com/quickshell-mirror/quickshell/issues/862), [#1534](https://github.com/quickshell-mirror/quickshell/issues/1534), [#1546](https://github.com/quickshell-mirror/quickshell/issues/1546) |
| Windows, layout, popups, rendering, capture | 31 | 17 | [#1214](https://github.com/quickshell-mirror/quickshell/issues/1214), [#1291](https://github.com/quickshell-mirror/quickshell/issues/1291) |
| Hot reload, file watching, IPC, lifecycle | 26 | 16 | [#1310](https://github.com/quickshell-mirror/quickshell/issues/1310), [#904](https://github.com/quickshell-mirror/quickshell/issues/904), [#972](https://github.com/quickshell-mirror/quickshell/issues/972), [#914](https://github.com/quickshell-mirror/quickshell/issues/914) |
| CPU, stalls, hangs, log flooding, startup | 25 | 18 | [#757](https://github.com/quickshell-mirror/quickshell/issues/757), [#329](https://github.com/quickshell-mirror/quickshell/issues/329), [#735](https://github.com/quickshell-mirror/quickshell/issues/735), [#1161](https://github.com/quickshell-mirror/quickshell/issues/1161) |
| Audio (PipeWire) | 22 | 8 | [#1052](https://github.com/quickshell-mirror/quickshell/issues/1052), [#1243](https://github.com/quickshell-mirror/quickshell/issues/1243) |
| Compositor IPC | 18 | 13 | [#1268](https://github.com/quickshell-mirror/quickshell/issues/1268), [#1250](https://github.com/quickshell-mirror/quickshell/issues/1250), [#1343](https://github.com/quickshell-mirror/quickshell/issues/1343), [#1119](https://github.com/quickshell-mirror/quickshell/issues/1119) |
| Icons and desktop entries | 17 | 12 | [#26](https://github.com/quickshell-mirror/quickshell/issues/26), [#436](https://github.com/quickshell-mirror/quickshell/issues/436) |
| QML tooling (qmlls, qmllint) | 16 | 7 | [#20](https://github.com/quickshell-mirror/quickshell/issues/20) |
| Qt version breakage | 13 | 3 | [#208](https://github.com/quickshell-mirror/quickshell/issues/208), [#301](https://github.com/quickshell-mirror/quickshell/issues/301), [#1235](https://github.com/quickshell-mirror/quickshell/issues/1235), [#1295](https://github.com/quickshell-mirror/quickshell/issues/1295), [#1558](https://github.com/quickshell-mirror/quickshell/issues/1558) |
| File, socket and JSON I/O | 10 | 9 | |
| Network, Bluetooth, power | 10 | 3 | [#1201](https://github.com/quickshell-mirror/quickshell/issues/1201), [#1610](https://github.com/quickshell-mirror/quickshell/issues/1610), [#1590](https://github.com/quickshell-mirror/quickshell/issues/1590) |
| Memory, fd and process leaks | 9 | 8 | [#1158](https://github.com/quickshell-mirror/quickshell/issues/1158), [#723](https://github.com/quickshell-mirror/quickshell/issues/723), [#1139](https://github.com/quickshell-mirror/quickshell/issues/1139), [#1183](https://github.com/quickshell-mirror/quickshell/issues/1183) |
| Suspend and clock | 6 | 4 | [#107](https://github.com/quickshell-mirror/quickshell/issues/107), [#1212](https://github.com/quickshell-mirror/quickshell/issues/1212) |
| Session lock and idle | 5 | 3 | |
| Multi-monitor, not a crash | 4 | 2 | |
| Invalid | 1 | 1 | |

Monitor, suspend and lock look small here only because those problems usually arrive as crash reports.

**Language.** Few issues complain about QML directly; they complain about its tooling. The wish for another language shows up outside the tracker: a Hacker News thread (https://news.ycombinator.com/item?id=44800048) and an LWN reader asking for "a full-fledged scripting language" (https://lwn.net/Articles/1083090/, via summary).

**Documentation.** Mixed. LWN calls the docs "particularly well-written and comprehensive" (same link). The author's own 0.1 post says docs and examples are "currently rather lacking". Most support questions are about getting editor tooling to work.

### 1c. Defects I confirmed in the source

- **Desktop-entry rescans.** The watcher adds every parent directory up to `/` (`src/core/desktopentrymonitor.cpp:13-23`), so unrelated file activity triggers rescans: [#757](https://github.com/quickshell-mirror/quickshell/issues/757), fix in [#930](https://github.com/quickshell-mirror/quickshell/issues/930).
- **PipeWire restart loop.** The return value of `pw_loop_iterate` is ignored (`src/services/pipewire/core.cpp:131`), so a dead connection spins forever: [#1052](https://github.com/quickshell-mirror/quickshell/issues/1052).
- **Clock and daylight saving.** The next tick is computed in local time (`src/core/clock.cpp:61-88`). When the hour repeats, the delay goes wrong and the timer fires continuously: [#329](https://github.com/quickshell-mirror/quickshell/issues/329). [#1383](https://github.com/quickshell-mirror/quickshell/issues/1383) logs the negative timer intervals. I read this in the code and issues; I did not test it.
- **UPower devices are never freed on removal** (`src/services/upower/core.cpp:117-129` drops the pointer from its map without deleting it): [omarchy#21649](https://github.com/omacom/omarchy/issues/21649).

## 2. Published numbers

### 2a. Idle memory

| Setup | Figure | Source |
|---|---|---|
| "Simple" configs | "300MiB ram minimum" (claim) | [#199](https://github.com/quickshell-mirror/quickshell/issues/199) |
| quickshell / DMS / niri processes, one commenter's machine | 330 / 90 / 49 MB | https://news.ycombinator.com/item?id=50416053 |
| Omarchy, Intel Xe, 19 min after restart | 455 MiB RSS + 283 MiB GPU | [omarchy#22584](https://github.com/omacom/omarchy/issues/22584) |
| Omarchy, fresh boot in a VM | 700 MB RSS after 34 s, then 641-709 MB | [omarchy#8331](https://github.com/omacom/omarchy/issues/8331), maintainer bot |
| Omarchy 4.0.2, stock VM | about 850 MB | [omarchy#9897](https://github.com/omacom/omarchy/issues/9897), maintainer bot |
| Omarchy | 707 MB RSS + 75 MB VRAM + 194 MB GTT | [omarchy#19169](https://github.com/omacom/omarchy/issues/19169) |
| future-shell on KDE, Qt 6.12.1 | upstream 475-582 MiB; dux-qt-runtime about 332 MiB RSS | [dqr#14](https://github.com/duxlabs-dev/dux-qt-runtime/issues/14) |
| Dux 2.1 on Quickshell 0.3.2 | 372 MiB PSS, 398 MiB GPU | https://duxlabs.dev/blog/v2-2-release |
| Dux 2.2 on dux-qt-runtime | 224 MiB PSS, 259 MiB GPU | same |
| Noctalia v4 (Quickshell) | "roughly 300 MB of RAM per monitor" | https://noctalia.dev/blog/announcing-noctalia-v5 |
| Noctalia v5 (own C++ renderer) | "about one-sixth" of that; no method given | same |

RSS and PSS are not comparable: RSS counts shared libraries in full. Some articles turn Noctalia's 300 MB into a "memory leak"; the project's post describes it as a footprint.

### 2b. Dux 2.2 against 2.1

Source: https://duxlabs.dev/blog/v2-2-release. Ryzen AI 9 HX 370, Radeon 890M, niri, two monitors, median of 3 runs. The authors say the figures "do not isolate the runtime from other changes in 2.2".

| Measure | 2.1 | 2.2 |
|---|---|---|
| Start to first surface | 3,277 ms | 1,035 ms |
| Idle memory (PSS) | 372 MiB | 224 MiB |
| Idle GPU memory | 398 MiB | 259 MiB |
| Idle CPU | 0.44% | 0.34% |
| Opening panels, CPU | 16.3% | 12.7% |
| Notification burst, CPU | 17.55% | 14.25% |
| Media panel, CPU / GPU | 21.27% / 8.4% | 12.07% / 2.24% |

### 2c. What single changes bought

- **Partial repaint** ([#1448](https://github.com/quickshell-mirror/quickshell/issues/1448); niri, AMD 890M, 140 s, large windows animating): shell CPU -10%, shell GPU -16%, compositor GPU -19%. The PR says Qt keeps no damage region for a surface and swaps buffers without damage.
- **QML disk cache** ([#1049](https://github.com/quickshell-mirror/quickshell/issues/1049)): DMS warm start 1.28 to 0.77 s and about 40 MB less RSS. A Ryzen 7 3700U user went from about 2.5 to 1.36 s. [#1434](https://github.com/quickshell-mirror/quickshell/issues/1434): about 1,130 QML files, 3.2 to 1.2 s. The `qs:` URL scheme stops Qt's cache from ever being used ([#735](https://github.com/quickshell-mirror/quickshell/issues/735)). That issue's 25 s case looked environmental; the maintainer saw at most 3 s.
- **Allocator tuning** ([omarchy#20409](https://github.com/omacom/omarchy/issues/20409), merged): jemalloc with fewer arenas, 1 s decay and no huge pages took PSS from 314.4 to 203.6 MiB, with no change to the shell itself. A later variant reports 366.3 to 191.1 MiB ([omarchy#20242](https://github.com/omacom/omarchy/issues/20242)).
- **tcmalloc** used about 65% of jemalloc's memory after some hours and stayed flat; mimalloc was worse ([#645](https://github.com/quickshell-mirror/quickshell/issues/645)).

### 2d. Growth and leaks

| Problem | Figure | Source |
|---|---|---|
| PipeWire restart | 484 to 1,803 MB in 30 s; 51 GB after 22 min; about 160% CPU; 6.5 GB log | [#1052](https://github.com/quickshell-mirror/quickshell/issues/1052) |
| Wayland closures, Hyprland + NVIDIA | about 2.5 MB/min; 4.1 GB after 31 h | [#1158](https://github.com/quickshell-mirror/quickshell/issues/1158) |
| Locked overnight | 8.4 GB after 23 h; worst 18.4 GB | [#1139](https://github.com/quickshell-mirror/quickshell/issues/1139) |
| Glyph atlas, GTX 1650 | 679 MB to 8.8 GB in 45.7 h, unattended, in steps up to 1 GB | [omarchy#22563](https://github.com/omacom/omarchy/issues/22563) |
| UPower device flapping | 19.2 GB, 550 MB log, about 65% CPU in 2 h 50 min | [omarchy#21649](https://github.com/omacom/omarchy/issues/21649) |
| IPC handlers kept after disconnect | about 23 MiB per 10,000 calls; 1.24 GiB after 600,000 | [omarchy#19408](https://github.com/omacom/omarchy/issues/19408) |
| Fullscreen overlay open and close, Intel Xe | GPU memory to 7.38 GiB while RSS stayed at 651 MiB | [omarchy#22584](https://github.com/omacom/omarchy/issues/22584) |
| NVIDIA fence fds | 40-50 per hour; dies at the 1,024 fd limit | [#723](https://github.com/quickshell-mirror/quickshell/issues/723) |
| Monitor reconnecting while locked | about 100 MiB each time | [dux#4259](https://github.com/duxlabs-dev/dux-shell/issues/4259) |
| Undiagnosed | 43.5 GB, out-of-memory kill | [omarchy#9897](https://github.com/omacom/omarchy/issues/9897) |

**Glyph caches are the best-evidenced Qt memory cost.** One window with one text item and 600 new CJK characters, on Intel/Mesa ([omarchy#22563](https://github.com/omacom/omarchy/issues/22563), comment of 2026-12-24):

| Text rendering | GPU memory |
|---|---|
| Qt default (distance field) | 612-764 MB |
| Default, atlas capped at 4096 px | 91-105 MB |
| Curve rendering | 46 MB |
| Native rendering, or distance field disabled | 16 MB |

One burst on the GTX 1650 (about 1.1 GB allocated, 114 MB still held afterwards) was traced to the atlas resize path. The cause of the other steps is still open in that thread.

[omarchy#8331](https://github.com/omacom/omarchy/issues/8331) (5,122 leaked descriptors) is often cited as a Quickshell leak. Later comments narrow it away from Quickshell, so I have not counted it.

### 2e. CPU

- Desktop-entry rescans: 45-65% idle CPU, about 19% after the fix; 3.3 GB of log in about 16 h ([#757](https://github.com/quickshell-mirror/quickshell/issues/757), [#930](https://github.com/quickshell-mirror/quickshell/issues/930)).
- Daylight-saving loop: 4.5 to 15.4 million warnings per hour, 47-53% shell CPU, 25-68% Hyprland CPU, and a full tmpfs that stopped apps launching ([#329](https://github.com/quickshell-mirror/quickshell/issues/329), [#1383](https://github.com/quickshell-mirror/quickshell/issues/1383)).
- No outputs left: about 50% render thread plus 40% Wayland thread ([#919](https://github.com/quickshell-mirror/quickshell/issues/919)).
- Logs never rotate: 2 GB in 34 h ([#1161](https://github.com/quickshell-mirror/quickshell/issues/1161)).
- Running a process every 200 ms: 15% of a core ([#655](https://github.com/quickshell-mirror/quickshell/issues/655)).
- Async loader: 397-411 ms stalls, against 12 ms when driven by a timer ([#1473](https://github.com/quickshell-mirror/quickshell/issues/1473)).
- Scripts can do it alone: a `/proc/*/fd` scan reached 450% ([noctalia#2477](https://github.com/noctalia-dev/noctalia/issues/2477)), and a `stat` on `/etc/localtime` per date format cost about 11% ([noctalia#2346](https://github.com/noctalia-dev/noctalia/issues/2346)).

## 3. Most requested, not shipped

Reactions are few, so treat the order as rough.

| Request | Reactions | Where |
|---|---|---|
| Repaint only what changed | 37 | PR [#1448](https://github.com/quickshell-mirror/quickshell/issues/1448) |
| Niri IPC | 36, plus 10 on the PR | [#47](https://github.com/quickshell-mirror/quickshell/issues/47), PR [#949](https://github.com/quickshell-mirror/quickshell/issues/949) |
| Working QML disk cache | 22 | PR [#1049](https://github.com/quickshell-mirror/quickshell/issues/1049) |
| Web view | 14 | PR [#351](https://github.com/quickshell-mirror/quickshell/issues/351) |
| Home Manager module | 11 | PR [#2](https://github.com/quickshell-mirror/quickshell/issues/2) |
| Custom icon paths | 6 | [#26](https://github.com/quickshell-mirror/quickshell/issues/26) |
| DWL support | 6 | [#51](https://github.com/quickshell-mirror/quickshell/issues/51) |
| Global menu | 5 | [#170](https://github.com/quickshell-mirror/quickshell/issues/170) |
| udev events | 5 | [#221](https://github.com/quickshell-mirror/quickshell/issues/221) |
| Fuzzy finder | 5 | PR [#188](https://github.com/quickshell-mirror/quickshell/issues/188) |
| Translation support | 4, plus 2 | [#445](https://github.com/quickshell-mirror/quickshell/issues/445), [#933](https://github.com/quickshell-mirror/quickshell/issues/933) |
| logind locked hint | 4 | PR [#421](https://github.com/quickshell-mirror/quickshell/issues/421) |
| Window capture through ext-image-copy-capture | 3 | [#160](https://github.com/quickshell-mirror/quickshell/issues/160) |
| Keyboard layout | 3 | [#528](https://github.com/quickshell-mirror/quickshell/issues/528) |
| Bluetooth pairing prompts | 3 | [#417](https://github.com/quickshell-mirror/quickshell/issues/417) |
| System stats, device info | 2 each | [#174](https://github.com/quickshell-mirror/quickshell/issues/174), [#190](https://github.com/quickshell-mirror/quickshell/issues/190) |
| Focus grab outside Hyprland | 0, but blocks portability | [#1286](https://github.com/quickshell-mirror/quickshell/issues/1286) |
| Reload one component instead of everything | | [#1363](https://github.com/quickshell-mirror/quickshell/issues/1363), [omarchy#6981](https://github.com/omacom/omarchy/issues/6981) |

Tray icons that fail to render ([#436](https://github.com/quickshell-mirror/quickshell/issues/436), 12 reactions) is the most-reacted bug outside this list. Hot reload also misses imported `.js` files ([#1310](https://github.com/quickshell-mirror/quickshell/issues/1310)) and hand-written `qmldir` files ([#904](https://github.com/quickshell-mirror/quickshell/issues/904)).

75 of the 89 open PRs have no maintainer comment.

## 4. Where it is heading

**The maintainer.** One person wrote 790 of the 879 commits and all 543 maintainer comments on the tracker.

- On 9 Sep 2026 the Omacom Foundation (Omarchy) hired him full time as Head of Omarchy Shell: https://en-ng.omarchy.org/news/2026/09/omacom-foundation-hires-outfoxxed/ . Stated aims are a faster, more reliable shell with easier plugins.
- His last comment on the Quickshell tracker is dated 21 Oct 2026, and the last push 22 Oct. The public GitHub events I could see, from 27 Nov on, are almost all in Omarchy repositories. I found no statement that Quickshell is paused.

**Stated plans** (0.3 post, May 2026, https://outfoxxed.me/blog/quickshell-0-3):

- Cut the memory needed to show an image.
- A library mode, so a config can be compiled into a program (also [#682](https://github.com/quickshell-mirror/quickshell/issues/682)).
- QML caching and precompilation, since today "caching never takes place". On 12 Apr 2026 he expected the cache fix within a couple of months ([#735](https://github.com/quickshell-mirror/quickshell/issues/735)); it has not merged.
- More window managers behind one common interface.
- The 0.1 post also promised developer tools, system stats, brightness and clipboard-manager modules. I found none of these in the source tree (only basic clipboard text, `src/core/qmlglobal.hpp`).

**Stated positions:**

- Avoid polling started by the backend ([#655](https://github.com/quickshell-mirror/quickshell/issues/655), [#1156](https://github.com/quickshell-mirror/quickshell/issues/1156)).
- New dependencies mostly refused ([#74](https://github.com/quickshell-mirror/quickshell/issues/74), [#96](https://github.com/quickshell-mirror/quickshell/issues/96), [#302](https://github.com/quickshell-mirror/quickshell/issues/302)); would like separately installable modules ([#96](https://github.com/quickshell-mirror/quickshell/issues/96)).
- "Forced to depend on a lot of private Qt apis so things break occasionally" ([#301](https://github.com/quickshell-mirror/quickshell/issues/301)). The build confirms it: `CMakeLists.txt:114`, `:130`.
- Missing promise/async support is a blind spot ([#655](https://github.com/quickshell-mirror/quickshell/issues/655)).
- Now open to Niri IPC in the tree ([#47](https://github.com/quickshell-mirror/quickshell/issues/47)). Global menu not planned soon ([#170](https://github.com/quickshell-mirror/quickshell/issues/170)). GNOME not supported ([#65](https://github.com/quickshell-mirror/quickshell/issues/65)).

**Two of the largest shells have moved away.** Omarchy, Caelestia and end-4 still build on it.

- **Noctalia v5** dropped Quickshell and Qt: C++23, Wayland, OpenGL ES, its own controls, and plugins in Luau (a Lua dialect) in isolated VMs. It is MIT licensed. **This is the closest existing project to Minnow** and should be studied first: https://github.com/noctalia-dev/noctalia . Its Quickshell fork, noctalia-qs, is archived. Its plugin API is still labelled beta (via summary).
- **Dux 2.2** runs on dux-qt-runtime, an LGPL-3 fork of Quickshell 9b0f339 that carries about 30 open upstream PRs. It adds partial repaint, the disk cache and idle buffer release. On 24 Dec 2026 it opened a PR to run untrusted plugins in separate sandboxed processes ([dqr#23](https://github.com/duxlabs-dev/dux-qt-runtime/issues/23)).

## 5. What disappears without Qt, and what does not

### 5a. Gone if Minnow avoids Qt and QML

- Rebuilds and breakage on Qt releases, from private APIs ([#208](https://github.com/quickshell-mirror/quickshell/issues/208), [#301](https://github.com/quickshell-mirror/quickshell/issues/301), [#1235](https://github.com/quickshell-mirror/quickshell/issues/1235)) and changed QML import behaviour ([#1295](https://github.com/quickshell-mirror/quickshell/issues/1295), [#1558](https://github.com/quickshell-mirror/quickshell/issues/1558)).
- Crashes inside QML object creation and binding evaluation. At most the 42% of traces in those two buckets, and only if Minnow does not recreate the lifetime bug.
- Startup spent parsing QML, and the unused disk cache.
- Distance-field glyph atlases (section 2d).
- Full-surface repaint caused by Qt having no damage region. Minnow still has to build damage tracking itself.
- Qt's placeholder screen when no output exists.
- GTK3 or KDE theme plugins loaded into the shell process.
- qmlls and qmllint mismatches.

### 5b. Still Minnow's problem

| Problem | Evidence | What Minnow should do |
|---|---|---|
| Scripts hold references to dead native objects | [#863](https://github.com/quickshell-mirror/quickshell/issues/863), [#879](https://github.com/quickshell-mirror/quickshell/issues/879), [#972](https://github.com/quickshell-mirror/quickshell/issues/972) | Handles that check whether the object still exists; a clear Lua error, never a crash |
| Outputs vanish and return, often while locked | [#919](https://github.com/quickshell-mirror/quickshell/issues/919), [#1155](https://github.com/quickshell-mirror/quickshell/issues/1155), [dux#4259](https://github.com/duxlabs-dev/dux-shell/issues/4259), [omarchy#20148](https://github.com/omacom/omarchy/issues/20148) | Treat zero outputs as normal; stop rendering; test it from the first milestone |
| Services restart or start late | [#1052](https://github.com/quickshell-mirror/quickshell/issues/1052), [#1201](https://github.com/quickshell-mirror/quickshell/issues/1201), [#1610](https://github.com/quickshell-mirror/quickshell/issues/1610), [#1590](https://github.com/quickshell-mirror/quickshell/issues/1590), [#1546](https://github.com/quickshell-mirror/quickshell/issues/1546) | Every client needs reconnect with backoff and cleanup |
| Untrusted or odd D-Bus input | [#1065](https://github.com/quickshell-mirror/quickshell/issues/1065), [#1534](https://github.com/quickshell-mirror/quickshell/issues/1534), [#1096](https://github.com/quickshell-mirror/quickshell/issues/1096) | Validate sizes and types before use |
| Compositor IPC races | [#1268](https://github.com/quickshell-mirror/quickshell/issues/1268), [#1250](https://github.com/quickshell-mirror/quickshell/issues/1250), [#1343](https://github.com/quickshell-mirror/quickshell/issues/1343), [#1119](https://github.com/quickshell-mirror/quickshell/issues/1119) | Order snapshots against events; prefer Wayland protocols |
| Clock, daylight saving, suspend | [#329](https://github.com/quickshell-mirror/quickshell/issues/329), [#1212](https://github.com/quickshell-mirror/quickshell/issues/1212) | Schedule on absolute time, with a minimum delay |
| fd limits and GPU fences | [#723](https://github.com/quickshell-mirror/quickshell/issues/723) | Close fences explicitly; show fd count in diagnostics |
| Low VRAM, fullscreen overlays | [#102](https://github.com/quickshell-mirror/quickshell/issues/102), [#1529](https://github.com/quickshell-mirror/quickshell/issues/1529), [omarchy#10880](https://github.com/omacom/omarchy/issues/10880) | Size surfaces to their content; keep a software path |
| Unbounded logs in tmpfs | [#1161](https://github.com/quickshell-mirror/quickshell/issues/1161), [#329](https://github.com/quickshell-mirror/quickshell/issues/329) | Cap, rotate and rate-limit |
| Watching too much | [#757](https://github.com/quickshell-mirror/quickshell/issues/757) | Watch exact directories; debounce |
| PAM helper lifetime | [#1275](https://github.com/quickshell-mirror/quickshell/issues/1275), [#964](https://github.com/quickshell-mirror/quickshell/issues/964), [#1249](https://github.com/quickshell-mirror/quickshell/issues/1249) | Separate process; check for fork failure; use a pidfd |
| User scripts that poll or animate forever | [#655](https://github.com/quickshell-mirror/quickshell/issues/655), [noctalia#2477](https://github.com/noctalia-dev/noctalia/issues/2477) | Provide event sources; report cost per component |

### 5c. Proof that leaving Qt is not enough

Noctalia v5 has no Qt and still had:

- A redraw loop: 7-9% shell CPU, 40-50% Hyprland CPU, 30% GPU ([noctalia#3066](https://github.com/noctalia-dev/noctalia/issues/3066)).
- A visualizer leak: 7.4 GB in 2 days ([noctalia#3523](https://github.com/noctalia-dev/noctalia/issues/3523)).
- A media-player retry storm ([noctalia#2691](https://github.com/noctalia-dev/noctalia/issues/2691)) and heavy CPU from a scrolling title ([noctalia#3433](https://github.com/noctalia-dev/noctalia/issues/3433)).
- Plugins disabled silently after hitting the CPU budget ([noctalia#3893](https://github.com/noctalia-dev/noctalia/issues/3893)).
- Script budget checks that themselves cost 12-30% of the shell's user CPU ([noctalia#5618](https://github.com/noctalia-dev/noctalia/issues/5618), an open PR). Minnow should check a budget with an instruction-count hook, not a clock call on every host call (inferred).

Dux's partial repaint also brought a new failure: about 55 MB/s of GPU memory growth while locked with monitors off ([dux#4705](https://github.com/duxlabs-dev/dux-shell/issues/4705), [dux#4756](https://github.com/duxlabs-dev/dux-shell/issues/4756), [dux#4768](https://github.com/duxlabs-dev/dux-shell/issues/4768)).

## Suggested consequences for the design doc

1. **Set budgets and test them in CI:** idle memory, idle wakeups, fd count, and growth over a 24 h soak. Most of the worst reports are slow growth nobody measured.
2. **Make output loss, lock, suspend and service restart part of the test suite from the start.** They account for the largest groups of crash triggers after reload.
3. **Make reload small.** Reload is the top crash trigger, and per-component reload is requested.
4. **Render text without an ever-growing atlas,** and evict glyphs.
5. **Ship damage tracking, and draw nothing when nothing changes.** It is the most-wanted open change.
6. **Read Noctalia v5's architecture before choosing a stack.** Same language, same scripting family, compatible licence.
7. **Name what Minnow does that Noctalia v5 does not.** Noctalia is a finished shell with plugins; Minnow is a toolkit for building one. That difference, plus documentation, looks like the opening (inferred).
