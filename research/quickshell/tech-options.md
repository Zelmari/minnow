# Tech options for Minnow

Checked 2026-12-24. This report lays out options. It does not pick a stack.

Every claim carries one of these tags:

- **[P]** published by someone else, linked or cited to a file in a cloned repo.
- **[M]** measured by me on this machine for this report (method in section 0.2).
- **[R]** my reasoning or inference.
- **[K]** background knowledge I did not re-check today.

Clones cited as `mantle/`, `noctalia/` and so on are in
`/tmp/claude-1000/s/053150058909/scratchpad/tech-clones/`.

---

## 0. Read this first

### 0.1 Three existing projects change the picture

**Mantle** ([Codeberg](https://codeberg.org/anasgets111/mantle), MIT, Rust, v0.18.0, commit today) is close to
Minnow's brief already built. It is an engine for building Wayland shells in Lua, with bars, popups, launchers and
lock screens. It generates LuaLS type stubs, has a headless `mantle check`, and has a documentation page for coding
agents. [P] `mantle/README.md`, `mantle/docs/guide/agents.md`

- Stack: Rust, Lua 5.4 through `mlua`, FemtoVG on GLES, Parley for text, Taffy for layout, zbus, its own poll loop.
  Two processes: a supervisor for services and a renderer. [P] `mantle/renderer/Cargo.toml`
- Its `DECISIONS.md` (about 9,850 lines) records measurements and reversals for many questions Minnow will face.
- It had 0 stars on Codeberg when I looked. Its README names one main user, its author. Treat its numbers as one
  developer's measurements.

**Noctalia v5** ([GitHub](https://github.com/noctalia-dev/noctalia), MIT, v5.8.0, commit yesterday) was a
Quickshell-based shell and is now rewritten without Qt or GTK. It is a finished shell with plugins, not a toolkit.

- Stack: C++23, meson, its own GLES renderer, Pango and Cairo for text rasterising, its own flex layout, Luau
  plugins, sdbus-c++, a poll loop. [P] `noctalia/ARCHITECTURE.md`, `noctalia/meson.build`
- This is the nearest precedent for Minnow's language and build choices.

**hyprtoolkit + hyprtoolkit-lua** ([toolkit](https://github.com/hyprwm/hyprtoolkit) v0.8.0,
[Lua](https://github.com/hyprwm/hyprtoolkit-lua), both BSD-3) is a C++23 GLES toolkit with official Lua 5.5 bindings
covering layer surfaces and session lock. Hyprland's own build now requires the Lua bindings.
[P] `hyprtoolkit-lua/README.md`, `hyprtoolkit-lua/src/bindings/Types.cpp:670`, `Hyprland/CMakeLists.txt:172`

- It has no service layer (tray, audio, network and so on) that I found. [R]

**Question for the user:** what will Minnow do that Mantle does not? Candidate answers the evidence supports: C++ and
close integration with Seaside, a CPU-rendered low-memory mode (section 2), and lower memory than Mantle's published
47 MiB.

### 0.2 My measurements

- Machine: AMD Strix Halo (radeonsi/RADV), Mesa 26.3.2, Arch.
- Method: LuaJIT FFI scripts calling the system libraries, reading `/proc/self/smaps_rollup`. Baseline process is
  about 0.5-0.8 MiB PSS.
- `WAYLAND_DISPLAY` and `DISPLAY` were unset, so nothing touched the live session. The GPU probes did open the GPU
  render node.
- Two runs each, except the software-rendering, Vulkan, GPU-buffer and idle probes, which ran once.
- Scripts: `/tmp/claude-1000/s/053150058909/scratchpad/tech-probe/`

These are floors for loading a library and drawing something trivial. They are not predictions for a real shell.
PSS also depends on which other processes share the same libraries.

| Step | RSS | PSS | Private |
|---|---|---|---|
| Cairo: paint a 1920x34 surface | 5.5 | 1.5 | 1.3 |
| Pango + Cairo: draw one Latin line | 16.6 | 4.9 | 4.1 |
| Pango + Cairo: then CJK, emoji and Arabic | 19.3 | 6.6 | 5.7 |
| Fontconfig + HarfBuzz + FreeType: one Latin line | 9.6 | 2.4 | 2.0 |
| EGL initialised, no context | 73.4 | 12.0 | 5.8 |
| GLES2 context current | 78.1 | 14.5 | 8.1 |
| GLES2, one shader, ten draws | 94-98 | 23-24 | 15-16 |
| GLES2 on llvmpipe (no GPU), same draws | 129 | 62 | 55 |
| Vulkan: instance and device only, no pipeline | 50.6 | 8.6 | 4.8 |

All figures in MiB. Also measured:

- The GLES process held 11.0 MiB VRAM and 8.0 MiB GTT (system memory mapped for the GPU).
- GLES start to first draw took about 30 ms. The process had 8-9 threads; llvmpipe had 66.
- An idle GLES context caused no measurable wakeups: 12 context switches in 10 s, 10 of them my own sleeps.
- `libLLVM` (155 MB on disk) was mapped even though the driver reported using ACO.

---

## 1. Other scriptable shells and bars

| Project | Stack | Scripting model | State | Published resource figures |
|---|---|---|---|---|
| Mantle | Rust, GLES, Lua 5.4 | Declarative Lua tables plus signals | v0.18.0, daily commits | See 1.1 |
| Noctalia v5 | C++23, GLES, Luau | TOML config; Luau plugins return `ui.*` trees that are diffed | v5.8.0, daily commits | See 1.1 |
| hyprtoolkit-lua | C++23, GLES, Lua 5.5 | Builder calls, imperative setters | Commit 2026-12-14 | None found |
| [AGS](https://github.com/Aylur/ags) / [Astal](https://github.com/Aylur/astal) | GTK3/4, Vala libraries, GJS (SpiderMonkey) | JSX in TypeScript | AGS v3.1.2, commit 2026-04; Astal 2026-11 | None found |
| Astal from Lua | Same libraries through `lua-lgi` | GObject calls from Lua | Author says he "lost interest in Python and Lua" (`astal/docs/guide/introduction.md`). Lua snippets remain for the service libraries | None found |
| [eww](https://github.com/elkowar/eww) | Rust, GTK3 [K] | Yuck (Lisp-like) plus SCSS, shell scripts for data | Last tag v0.6.0; commit 2026-07 | None found |
| [Waybar](https://github.com/Alexays/Waybar) | C++, GTK3 (gtkmm) | JSON config, CSS, custom scripts | 0.16.0, commit 2026-12 | No reliable figure found |
| [ironbar](https://github.com/JakeStanger/ironbar) | Rust, GTK4 | Config files; LuaJIT for Cairo widgets through `lgi` | v0.19.1, commit 2026-12 | None found |
| [Fabric](https://github.com/Fabric-Development/fabric) | Python, GTK | Python classes and signals | v0.0.2, commit 2026-12 | README says "low resource usage", no numbers |
| [AwesomeWM](https://github.com/awesomeWM/awesome) | C, Lua, Cairo, Pango; X11 only [K] | Declarative nested Lua tables with ids; widgets draw through Cairo [K] | Last tag v4.3, commit 2026-12 | None found |
| [yambar](https://codeberg.org/dnkl/yambar) | C, pixman, shm [K] | YAML, no scripting | README says it is no longer developed and will be archived | One forum user: 20 MB |
| [lush](https://github.com/yrwq/lush) | Rust, GTK4, Lua 5.4 | Lua widgets | v0.2.6, commit 2026-03, 115 downloads | None found |

Tsuki (GTK4 with Luau) appeared in search, but its repository now returns 404.

### 1.1 The resource figures that exist

- **Mantle against a Quickshell config, same machine, both running, 35.5 s idle** [P] `mantle/DECISIONS.md:2450`:

  | | PSS | GPU memory | CPU |
  |---|---|---|---|
  | Quickshell config | 169.0 MB + 9.8 MB helpers | 214.2 MB | 4.65% + 1.30% cava |
  | Mantle (then "Obelisk") | 47.5 MB | 51.5 MB | 0.34% |

  The author says they were not feature-identical: the Quickshell side also ran a visualiser and animations.
- **Mantle release build, one output:** 33.7 MiB renderer + 13.3 MiB supervisor PSS. [P] `DECISIONS.md:2430`.
  A later measurement of the author's full config: 68.0 MiB for the renderer alone. [P] `DECISIONS.md:5400`
- **Noctalia:** the old Qt stack used "roughly 300 MB of RAM per monitor"; v5 is at "about one-sixth of that".
  No method given. [P] [announcement](https://noctalia.dev/blog/announcing-noctalia-v5). One Lemmy user on KDE
  reported 53.9 MiB with `ps_mem`, which I saw only in a search summary.
- **Zenith, a GTK4 bar**, has the best-documented method of the lot: 58.4 MiB PSS, 1.2 wakeups/s.
  [P] [performance.md](https://github.com/CPT-Dawn/Zenith/blob/main/docs/performance.md)

Zenith also found PSS for the *same binary* moved from 58 to 94 MiB minutes later, from page-cache state alone.
**Any Minnow memory claim needs a same-sweep comparison, not a single number.**

### 1.2 What the precedents suggest [R]

- Two independent projects left Quickshell or Qt for their own renderer and both report a large drop, to roughly
  50 MB. That supports building without a general GUI toolkit.
- Neither got far below 50 MB. The GPU driver is part of that floor (section 2).
- Declarative tables plus signals is the scripting model Mantle uses, and nested tables is the AwesomeWM pattern.

---

## 2. Rendering

### 2.1 The main question is whether an idle bar should load a GPU driver

**Evidence for CPU rendering (Cairo or pixman into `wl_shm`) for bars**

- Zenith ran the same GTK4 bar with three renderers on hardware GL, NVIDIA laptop, median of three [P]:

  | Renderer | PSS | Idle wakeups | First frame |
  |---|---|---|---|
  | Cairo (CPU) | 58.2 MiB | 1.40/s | 194 ms |
  | GL | 98.4 MiB | 1.57/s | 332 ms |
  | Vulkan | 118.7 MiB | 125/s | 343 ms |

  The outputs differed by 0.02% of pixels. The Vulkan wakeups are GTK's renderer behaviour, not a property of Vulkan.
- Mantle delayed creating its GL context until a surface needed it. Empty-config PSS fell from 37 to 13 MB.
  [P] `mantle/DECISIONS.md:1608`
- My floor: about 23 MiB PSS plus 19 MiB of GPU memory for GLES, against about 5 MiB PSS for Pango and Cairo. [M]
- LLVM-based drivers cost much more. One compositor on radeonsi fell from 295-316 to 211 MB RSS by switching the
  shader compiler to ACO. [P] [gnoblin #631](https://github.com/kierandrewett/gnoblin/issues/631)

**Evidence for GPU rendering**

- Mantle, Noctalia and hyprtoolkit all chose GLES for everything. Mantle considered CPU buffers for wallpaper and
  rejected them: 18.4 MB of private memory at 1920x1200. [P] `mantle/DECISIONS.md:1518`
- CPU cost grows with pixels. A 1920x34 bar buffer is 255 KiB; a full 4K surface is 32 MiB, and needs at least two. [R]
- `wl_shm` pushes a copy onto the compositor. KWin's fix uses udmabuf, and needs page-aligned buffers, one memfd per
  buffer and a stride that is a multiple of 256. KWin CPU in the test case fell from 80-90% of a core to 20%.
  [P] [Xaver's blog](https://planet.kde.org/xavers-blog-2026-05-06-making-wl_shm-fast/). Minnow should allocate this
  way from the start if it uses shm; Seaside would need the matching import path to benefit. [R]
- In-window blur, shaders and large animations are impractical on the CPU at high resolution. [R]

**Things that reduce the need for a GPU** [R]

- The compositor can do background blur through `ext-background-effect-v1`. I found no reference to it in Seaside's
  source or docs. Seaside has its own blur "behind translucent windows" (`docs/user-guide.md`); I did not check
  whether that covers layer surfaces.
- Solid full-screen panels can use `wp_single_pixel_buffer_v1`. Mantle reports about 32 MiB less GPU memory per
  3440x1440 panel. [P] `mantle/docs/changelog.md:129`. Seaside creates this global.
- `wp_alpha_modifier_v1` can fade a surface without repainting it. Seaside creates this global.

### 2.2 The options

| Option | Licence | Weight | Text | Blur and animation | Idle | Status |
|---|---|---|---|---|---|---|
| Cairo + shm | LGPL-2.1 / MPL-1.1 | 1.3 MB library | Pango or cairo-ft, full quality | No blur; small animations fine | No threads or driver | 1.18.6, maintained by distros [K] |
| pixman + shm | MIT | 0.7 MB | Bring your own glyphs | None; you write rounded corners | Same | 0.46.4 |
| Blend2D | Zlib | Library plus AsmJit; not in Arch repos | Own shaper, basic OpenType only [K]; I found no hinting API in its headers | No blur found | CPU only | Commit 2026-09; no release tags; site says it cannot be maintained without funding |
| ThorVG | MIT | Core about 155 KB (its README) | TTF/OTF; no HarfBuzz in its source, so weak for complex scripts | Blur and shadows; CPU, GL and WebGPU engines; partial redraw | Depends on engine | v1.1.4, commit today |
| NanoVG | Zlib | Tiny | Atlas, no shaping | No blur | GL driver loaded | README: "not actively maintained" |
| Skia | BSD-3 | 3-8 MiB binary; 4-8 GiB build tree ([tiny-skia README](https://docs.rs/crate/tiny-skia/latest/source/README.md)) | Excellent | Everything | GPU or CPU | Active; hard to package [R] |
| Own GLES renderer | Ours | Driver cost above, plus our code | Rasterise with Pango/FreeType, upload to an atlas | Everything | No idle wakeups [M] | Noctalia's `lib/render` is about 18,000 lines, 3,000 of them text |
| Own Vulkan renderer | Ours | Lower load floor in my test, but no pipeline was built | Same as GLES | Everything | Not measured | Most code of any option [R] |

ThorVG claims 1.59 times Skia's throughput across 14 GL workloads. That is the vendor's own benchmark.

### 2.3 What the evidence favours

- **For idle bars, CPU rendering has the lower floor**, by about 18-40 MiB PSS across Zenith, Mantle and my
  probe, plus GPU memory.
- **For full-screen, blurred or heavily animated surfaces, GLES is the proven choice.**
- A renderer interface with a CPU backend first, and GLES loaded only when a surface needs it, fits both. The cost is
  two backends that must look the same. Nobody I found ships that combination, so it is unproven. [R]
- Vulkan, Blend2D and NanoVG have the weakest case today.

**What would settle it:** one static bar and one animated panel, drawn by both backends on Seaside. Measure client
PSS, GPU memory, *compositor* CPU, and package power. Include an NVIDIA machine; I found no reliable per-process
figure for the NVIDIA driver.

---

## 3. Text

| Option | Adds | For | Against |
|---|---|---|---|
| Pango (+ Cairo) | GLib, pango, pangoft2 | Wrapping, ellipsis, bidi, markup and font fallback all done. Used by Noctalia and hyprtoolkit | 4.9 MiB PSS for one line [M]; pulls in GLib |
| HarfBuzz + FreeType + fontconfig | About 2.4 MiB PSS [M] | Half the memory; no GLib code in our process (Arch's HarfBuzz still links it) | We write line breaking, bidi, fallback and ellipsis. Months of edge cases [R] |
| HarfBuzz `hb-gpu` / `hb-raster` | Ships with HarfBuzz since 14.0 | GPU glyphs without an atlas (Slug algorithm), GLES 3.0 shaders | README lists it as experimental; atlas-free rendering is unproven at bar text sizes |
| Parley, cosmic-text | Rust | Mantle uses Parley | Rust in a C++ build |

The gap between Pango and the hand-built stack is about 2.5 MiB. That is small beside the GPU driver.

Two lessons from Mantle [P]:

- Load only the fonts the config declares. Its renderer used 137 MiB PSS with declared fonts and 2,208 MiB with all
  2,648 system faces. `DECISIONS.md:1067`
- Map each font file once and share it. Private dirty memory fell from 49.7 to 26.4 MB. `DECISIONS.md:1511`

**Evidence favours** Pango to start, behind an interface. **What would settle it:** the total PSS of a real bar with
Pango, once the renderer is chosen.

---

## 4. Layout

| Option | Language, licence | State | Notes |
|---|---|---|---|
| Yoga | C++20, MIT | 3.2.2 in Arch (274 KiB); commit 2026-12-18 | Flexbox. Grid code is in the main branch; I did not confirm it has been released |
| Taffy | Rust, MIT | v0.17.0, commit 2026-12-21 | Flexbox and grid. README still lists C bindings as work in progress |
| Clay | C, one 5,000-line header, Zlib | v0.14, commit 2026-05-20 | Its README claims microsecond layout and about 3.5 MB for 8,192 elements. Immediate mode: the tree is redeclared each layout pass |
| Our own flex | C++23 | n/a | Noctalia and hyprtoolkit both did this |

- Mantle replaced its hand-written layout with Taffy, and then worked around a Taffy margin bug.
  [P] `mantle/DECISIONS.md:1702`, `:2128`
- Row, column, stack, padding, gap, grow and align cover most bars. [R]
- For AI-written configs, matching CSS flexbox semantics exactly is an advantage, because models know them. [R]
  That favours Yoga over a custom subset.

**Evidence favours** Yoga or a small custom flex. **What would settle it:** whether v1 needs wrapping and grid, and
Yoga's per-node memory, which I could not find published.

---

## 5. Lua

### 5.1 Memory and pauses do not separate the candidates

Building and churning a 2,000-node widget-like tree [M]:

| | Lua 5.5.1 | LuaJIT 2.1 |
|---|---|---|
| VM with standard library | 27 KiB | 42 KiB |
| 2,000-node tree | 1.60 MiB | 1.71 MiB |
| Full collection | 0.2-0.3 ms | 0.2-0.4 ms |
| Small allocation burst, p99 | 36-38 µs | 15 µs |
| Worst burst | 57-155 µs | 38-95 µs |

Luau was not measured: there is no compiler on this machine. Both process totals were under 3 MiB PSS.
**Choose on language, tooling and safety, not on size or speed.**

### 5.2 Comparison

| | PUC Lua 5.5 | PUC Lua 5.4 | LuaJIT 2.1 | Luau |
|---|---|---|---|---|
| Version | 5.5.1 | 5.4.9 | Rolling, commit 2026-11-28 | 0.751 (December 2026), frequent releases [K] |
| Licence | MIT | MIT | MIT | MIT |
| Collector | Incremental or generational; major collections now incremental in 5.5 | Same modes, major collections not incremental | Incremental | Incremental; docs say the atomic step can pause "on the order of tens of milliseconds" on large heaps |
| Stopping a runaway script | Instruction-count hook | Same; Mantle uses it | Hook is "ignored by compiled code" ([FAQ](https://luajit.org/faq.html)), so the JIT must be off for scripts you may need to stop | Built-in interrupt, designed for this |
| Sandboxing | Choose which libraries to open; no real sandbox | Same | Same, and `ffi` must be removed | Designed for it: no `io`, isolated globals, no `__gc` |
| Typing | LuaLS or EmmyLua annotations | Same | Same | Built into the language, own checker and LSP |
| Catches typos in globals | `global` declarations, new in 5.5 | Through LuaLS only | Through LuaLS only | Strict mode |
| Used by | Hyprland config, hyprtoolkit-lua | Mantle, lush | ironbar | Noctalia plugins |

Notes:

- Luau is a dialect, not Lua. It adds `+=`, `continue` and types and drops `goto` [K], and it has no `__gc` [P]. **The user should
  say whether "Lua" includes Luau.**
- 5.5 breaks some 5.4 code: `for` loop variables are now read-only. Models have seen far more 5.1-5.4 code. [R]
- LuaLS has supported 5.5 since 3.16.0 (December 2025). [P] [changelog](https://github.com/LuaLS/lua-language-server/blob/master/changelog.md)
- Lua 5.3 and older are retired upstream. [P] [hisham.hm](https://hisham.hm/2026/08/04/the-lua-community-needs-to-learn-to-move-on)

### 5.3 Hard-won GC and budget lessons from Mantle (Lua 5.4) [P]

- After a reload, trivial callbacks were charged 1.65-3.5 ms for sweeping the old config. Fix: a full collection
  right after each reload, costing 3.6-5 ms. `DECISIONS.md:7326`
- Stopping and restarting the collector around callbacks made things worse. `DECISIONS.md:7326`
- A 2.5 ms hard limit per callback broke configs on slower laptops. It is now a warning, with a 50 ms hard limit.
  `DECISIONS.md:8801`
- C++ objects holding references to Lua values leaked whole configs across reloads, 3 to 44 MiB over 602 reloads.
  `DECISIONS.md:5302`
- `io` and most of `os` were removed because blocking calls stall the UI thread and escape the CPU limit.
  `DECISIONS.md:1190`

### 5.4 C++ bindings

| Option | State |
|---|---|
| sol2 | v3.5.0, last commit 2025-03-07. Its compatibility header raises `#error` for Lua above 5.4 (`sol2full/include/sol/compatibility/compat-5.3.h:408`); vcpkg carries a patch |
| [LuaBridge3](https://github.com/kunitoki/LuaBridge3) | MIT, C++17. Lists 5.1 to 5.5.0, LuaJIT and Luau |
| Raw C API plus our own templates | What hyprtoolkit-lua and Noctalia do. Most control, most code |

- A binding layer driven by one schema can generate the C++ checks, LuaLS stubs and docs together. Mantle generates
  its stubs from the engine's property table; Hyprland generates stubs and checks them in its build. [P]
  This matters more for AI-written configs than the choice of binding library. [R]
- C++ exceptions and Lua errors must not skip destructors. Arch ships Lua built as C++ (`liblua++`), which solves it
  for PUC Lua. LuaJIT documents full interoperability only with external frame unwinding.
  [P] [extensions](https://luajit.org/extensions.html)

**Evidence favours** PUC Lua 5.5 if "Lua" means Lua, or Luau if typing and stopping bad scripts matter most. LuaJIT's
speed does not help a mostly idle shell, and its hook limitation hurts. **What would settle it:** the Luau question
above, then having an AI agent write the same ten configs against 5.5 and Luau stubs and counting first-try successes.

---

## 6. Event loop and D-Bus

### 6.1 Loop

| Option | For | Against |
|---|---|---|
| Raw `epoll` or `poll` + `timerfd` | Smallest; full control of wakeups. Mantle and Noctalia both use their own poll loop | Timer merging, child processes and signals are ours to write |
| sd-event | Timers default to 250 ms accuracy so wakeups can be merged ([man page](https://www.freedesktop.org/software/systemd/man/latest/sd_event_add_time.html)); integrates with sd-bus | Needs libsystemd (LGPL) |
| GLib main loop | Needed by GObject libraries such as libsecret and WirePlumber's client library [K] | Brings GLib in |

- Measured effect of loop discipline: Mantle went from 64 to 2 wakeups/s and 8% to 1.3% CPU (debug build) by
  blocking on file descriptors instead of a 15 ms timer. [P] `DECISIONS.md:2394`
- Library choice can add wakeups. An async runtime inside an accessibility crate woke every 500 ms until replaced.
  [P] `mantle/renderer/Cargo.toml`
- Whatever loop is used, timers should carry a tolerance so clocks and pollers fire together. [R]

### 6.2 D-Bus

| Option | Licence | Notes |
|---|---|---|
| sd-bus | LGPL-2.1+ | C API in libsystemd. Works with sd-event or any loop through its file descriptor [K] |
| sdbus-c++ | LGPL-2.1 with exception | v2.4.0, commit 2026-12-10. C++ wrapper over sd-bus; Noctalia uses it |
| basu | LGPL-2.1+ [K] | sd-bus without systemd. Last commit 2024-03-05 |
| GDBus | LGPL-2.1+ | Needs GLib; runs a worker thread [K] |

All are LGPL, which is fine for an MIT project that links them dynamically. [R]

**Evidence favours** sd-bus, directly or through sdbus-c++. Seaside already depends on libsystemd. The loop choice is
minor either way. **What would settle it:** whether Minnow must run on non-systemd distributions.

---

## 7. Process and allocator choices worth deciding early

- **One process or two.** Mantle splits services from rendering so a renderer crash cannot lose the lock screen. The
  supervisor costs 13.3 MiB PSS. [P] `DECISIONS.md:2430`, `:1376`
- **glibc malloc tuning paid off for Mantle:** one arena, a 1 MiB mmap threshold and periodic trimming each cut
  settled memory. Noctalia offers jemalloc instead. [P] `DECISIONS.md:2382`, `:8522`, `:8962`

---

## 8. Not verified

- No like-for-like comparison of Waybar, eww, AGS and Quickshell memory exists that I could find.
- NVIDIA per-process driver memory; Intel driver memory beyond Mantle's figures.
- Luau memory and pause times on a small heap.
- Yoga's memory per node, and whether its grid support is in a release.
- Skia's current minimal size (the figure above comes from tiny-skia's README, undated).
- I did not run Mantle, Noctalia or hyprtoolkit. Their figures are their authors'.
- Noctalia's reasons for choosing Luau; I found no written rationale.
- Several web facts came through a summarising fetch tool. Quotes from cloned files I read directly.
