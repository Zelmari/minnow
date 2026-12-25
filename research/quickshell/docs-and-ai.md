# docs-and-ai: how Quickshell documents itself, and what Minnow needs so AI agents get configs right

Sources read: Quickshell at 9b0f339 (doc macros, all 18 `module.md`, toolsupport, HACKING, CI), the `quickshell-docs` generator and
`quickshell-web` site repos, all v0.3.2 guide pages (qml-language only in part), and all 149 published v0.3.2 type pages.
Paths are relative to the Quickshell root unless prefixed. "Measured" means I counted it or ran it for this report.
My scripts and downloads are in `/tmp/claude-1000/s/053150058909/scratchpad/docs-research/`.

## 1. How Quickshell's docs are produced

### Pipeline
1. **Comments in headers.** `///` is body text and `///!` is a one-line summary, both Markdown. `@@[Module.][Type.][member]` links to
   another item; the member can be a property, `function()` or `signal(s)` (HACKING.md, "Documentation").
2. **Macros** (src/core/doc.hpp) expand to nothing in C++ and exist only for the generator: `QSDOC_HIDE`, `_BASECLASS`, `_ELEMENT`,
   `_NAMED_ELEMENT`, `_CREATABLE`, `_CNAME`, `_PROPERTY_OVERRIDE`, `_TYPE_OVERRIDE`. In use: 55 hides, 22 type overrides, 9 property overrides.
3. **`module.md`** per module: a TOML header (`name`, `description`, `headers`, optional `qml_files`), a `-----` line, then prose.
   Headers are listed by hand, so a forgotten one is silently undocumented. 13 of 18 modules have no prose at all.
4. **Generator** ("typegen", Rust, separate `quickshell-docs` repo). It matches the C++ with regular expressions
   (typegen/src/parse.rs), writes per-module type JSON, then resolves types into the JSON the site uses. The source says
   "this is crap but I don't care, typegen is getting replaced" (typegen/src/main.rs).
5. **Site** (`quickshell-web`, Astro, static HTML, Pagefind search). Every release keeps its own copy of the docs. Guides are layered:
   a page not rewritten for a version is inherited from the older one.

### What regex parsing costs them
- `Q_PROPERTY` must stay on one line "or the doc generator won't be able to pick them up", so clang-format is switched off around them (HACKING.md).
- The C++ is bent to suit the tool: "docgen can't take namespaces in superclasses" (src/dbus/dbusmenu/dbusmenu.hpp:29), "can't handle default
  params" (src/services/greetd/qml.hpp:39), "can't hit gadgets yet" (src/services/upower/powerprofiles.hpp:103), "must be named enum until
  docgen is ready" (src/core/clock.hpp:52).
- **The schema has nowhere to put a default value, unit, range, error or version.** `Property` holds only type, name, details, readable,
  writable, and `default`, which means "is the default property" (typegen/src/typespec.rs). Anything else depends on someone writing a sentence.
- A missing comment is not an error or a warning. The site prints "No details provided".
- Members are kept in a Rust `HashMap`, so page order is arbitrary. The PanelWindow page lists `aboveWindows` first, and shows margins as
  `[top,left,right,bottom]` but anchors as `[right,bottom,left,top]`.
- Overloads share one HTML id: `mapFromItem` appears four times on the QsWindow page with the same anchor.

### Editor tooling (src/core/toolsupport.cpp)
- Opt-in: the user creates an empty `.qmlls.ini` beside `shell.qml`. Quickshell replaces it with a symlink to a generated file holding
  `buildDir` and `importPaths` (lines 79-153), and mirrors the config into a runtime directory so `qs.` imports resolve (155-243).
- A file lock means only one running instance manages it (46-77). It is refreshed at load and when the config directory changes (src/core/rootwrapper.cpp:36-41, 63), so Quickshell must have run.
- The install guide lists the limits: "The LSP cannot provide any documentation for Quickshell types", "`PanelWindow` in particular cannot
  be resolved", and qmlls copes badly with files that are not yet well formed. The most-used type is the one the editor cannot see.

### Guides
Install and editor setup, Introduction (a clock bar built up in steps), Item Size and Position, QML Language, Advanced Options (pragmas,
environment variables), Distribution, FAQ. There is no guide for a taskbar, tray, launcher, notifications, lock screen or animation; those
readers are sent to an examples repo with a warning that most user configs "don't reflect current best practice".

### Not there
The `qs` CLI has `log`, `list`, `kill`, `ipc` and a deprecated `msg` (src/launch/parsecommand.cpp:150-264): no check, lint, doc or screenshot
command. CI builds and lints C++ only (.github/workflows/build.yml, lint.yml); it does not run the unit tests, build the docs or load any
example. `quickshell.org/llms.txt` returns 404, and no Markdown version of pages is offered.

## 2. Gaps a newcomer hits

### Measured on the published v0.3.2 reference (149 type pages)
| Item | Count | "No details provided" |
|---|---|---|
| Properties | 626 | 71 |
| Functions, excluding `toString` | 130 | 3 |
| Signals | 64 | 15 |
| Enum values | 213 | 126 |

- 35 of 149 pages contain any code block.
- 147 of 275 writable properties mention a default, a requirement or an initial value (keyword match, so approximate).
- 28 members show their type as `unknown`, including `Process.environment`, `MprisPlayer.metadata` and `Notification.hints`.
- About 3% of members (30 of 1,059) mention an error, failure or warning (keyword match).
- Total reference text is about 166 KB, served as 17 MB of HTML. The PanelWindow page is 119 KB of HTML for about 1.5 KB of text.

### Wrong, not just missing
- **`Notification.expireTimeout` is documented in the wrong unit.** The header says seconds (src/services/notifications/notification.hpp:83).
  The value is the raw D-Bus argument, stored unconverted (server.cpp:185-195, notification.cpp:115), and the
  [spec](https://specifications.freedesktop.org/notification-spec/latest/protocol.html) defines it in milliseconds, with -1 meaning "server decides".
  While researching this, an AI search summary read that page and advised multiplying by 1000. That is how one wrong line spreads.
- **Two "percentages" with different scales.** `UPowerDevice.percentage` is multiplied by 0.01, so 0 to 1 (src/services/upower/device.cpp:114-116).
  `healthPercentage` is passed through unscaled (device.hpp:250), so 0 to 100. Both are described "as a percentage".
- **Copy-paste errors in guides.** Advanced Options shows `//@ pragma UseQApplication` as the code for both NativeTextRendering and
  IgnoreSystemSettings. Item Size and Position has `property alias child: manager.margin`.
- `Process.stderr` says a null parser closes *stdout* (src/io/process.hpp:129-130).
- Four deprecation notices use `[!ERROR]`, which the site does not support, so the raw text shows.

### Missing where it matters
- **Failure.** `Process.exited(exitCode, exitStatus)` has no docs. If the binary is missing, `exited` never fires; only `runningChanged` does
  (src/io/process.cpp:290-299). The documented "run in a loop" recipe, `onRunningChanged: if (!running) running = true` (process.hpp:50),
  would then respawn without pause (inferred, not run).
- **Defaults.** Windows start at 100x100 (src/window/proxywindow.hpp:207-221); neither the PanelWindow nor the QsWindow page says so.
- **Inheritance.** The PanelWindow page lists 6 properties. `implicitHeight`, `color`, `screen` and `visible` are on the parent's page, and
  nothing in the PanelWindow page mentions `implicitHeight`.
- **Lifetimes.** Only about 20 members mention destruction or retention. `Notification.closed` does say the object dies once handlers return.
- **Teaching order.** The introduction spawns `date` every second for most of its length and reaches `SystemClock` only at the end. A reader or
  model that stops early copies the expensive version. One full listing is known-broken, flagged only by a callout outside the code block.
- **Synonyms for on/off.** `Process.running`, `Socket.connected`, `PamContext.active`, `WlSessionLock.locked`, `QsWindow.visible`, and
  `LazyLoader.active`, `loading` and `activeAsync`.

What Quickshell does well and Minnow should keep: a versioned reference, cross-links, warnings about real-world quirks (MPRIS especially),
and prose written by people who know the protocols.

## 3. What makes an API easy for a model to use

| Practice | Evidence | Limits |
|---|---|---|
| Ship docs with the tool; assume the model knows nothing | GPT-4o made valid calls to rarely seen cloud APIs 38.58% of the time, 47.94% with docs retrieved ([Jain et al.](https://arxiv.org/html/2407.09726v1)) | Same paper: irrelevant retrieval cut well-known APIs from 93.66% to 54.63%. Precise lookup beats bulk. |
| Runnable examples above all | Example code helped most; without it, one model fell from roughly 66-82% to 22-39%. Removing descriptions changed little ([Chen et al.](https://arxiv.org/html/2503.15231v1)) | Python data libraries. Models also trusted examples over text when they conflicted, so a wrong example is worse than none. |
| Small index in the project, pointing at version-matched files | Next.js evals: no docs 53%, skill 53%, skill plus instructions 79%, 8 KB index in `AGENTS.md` 100% ([Vercel](https://vercel.com/blog/agents-md-outperforms-skills-in-our-agent-evals)) | Vendor's own eval of its own framework. |
| Check on every edit | SWE-agent resolved 18.0% with a linter on its editor, 15.0% without ([Yang et al.](https://arxiv.org/html/2405.15793v3)). Qt reports +3% on its QML benchmark from a linter loop ([Qt](https://www.qt.io/blog/improve-qml-quality-with-seamless-linter-for-gen-ai-qt-ai-assistant-v0.9.4-released); search extract only, page 404 when fetched) | Modest gains, general coding tasks. |
| Types | Type-constrained decoding cut compile errors by more than half in TypeScript ([Mündler et al.](https://arxiv.org/abs/2504.09246)) | Applied during generation, not stubs read afterwards. |
| Specific, actionable errors; unambiguous names | Anthropic advises errors with "specific and actionable improvements" and `user_id` over `user` ([Anthropic](https://www.anthropic.com/engineering/writing-tools-for-agents)) | Guidance, not a controlled study. |
| Something the agent can look at | Claude Code's guide lists tests, linters and screenshots as checks to give the agent ([docs](https://code.claude.com/docs/en/best-practices)) | Vendor guidance. |
| `llms.txt` | A cheap [convention](https://llmstxt.org/) with Markdown page copies | Ahrefs found most such files are never fetched; coding agents made about 10% of the requests ([study](https://ahrefs.com/blog/llmstxt-study/), via search extract). Useful, not a strategy. |

Qt says current models score 75-86% on its QML100 benchmark ([Qt](https://www.qt.io/blog/introducing-the-qml-coding-skill-for-agentic-workflows)).
QML has years of public code behind it. **Minnow starts with none, so its shipped docs and error messages are the only teacher.** Lua itself is
familiar to models, but I found no current Lua-versus-Python figure for frontier models.

### Experiment: type stubs alone are not enough
I wrote LuaCATS stubs for a made-up bar API and a config with nine deliberate mistakes, then ran LuaLS 3.19.4 and emmylua_check 0.25.1.
- Both caught eight: missing required key, bad enum string, wrong type, unknown function, unknown method, unknown field written, unknown
  field read inside a callback, deprecated function.
- **Both missed the ninth: a misspelled optional key in an options table** (`colour = "#fff"`), even with `---@class (exact)` and an explicit
  `---@type`. For an API built on option tables this is the likeliest mistake. Minnow must reject unknown keys itself at runtime.
- LuaLS exited 1 on findings. emmylua_check exited 0 on warnings unless given `--warnings-as-errors`.

### What this asks of Minnow
1. **Strict errors.** Unknown key, wrong type, out-of-range value or bad enum is an error with file, line, what was expected, the nearest
   valid name and a doc pointer: `bar.lua:7: unknown option 'colour' for minnow.bar; did you mean 'color'? (minnow doc bar)`.
2. **`minnow check [--json]`.** Load the config against null backends: no surfaces, no D-Bus, process launches recorded but not run. Report
   every problem, not just the first. Exit non-zero.
3. **`minnow shot config.lua -o out.png`.** Render offscreen with fixture data, no compositor. This constrains the renderer choice: it must be
   able to draw to a buffer without a surface.
4. **`minnow tree --json`.** Laid-out elements with geometry. Cheaper for a model than an image, and it exposes zero-size and overflowing items,
   the bug Quickshell's sizing guide calls common.
5. **`minnow doc <name>`** offline, always matching the installed version.
6. **`minnow init`** writes a skeleton config, `.luarc.json`, and an `AGENTS.md` index of about 8 KB pointing at installed Markdown files.
7. **Cost lints.** Warn about spawning a process on a timer, sub-second timers, or polling something Minnow has an event for. This serves the
   resource goal directly, because agents tend to copy polling patterns.
8. **A vocabulary list, enforced.** One word per idea, string enums rather than enum tables, one unit per quantity (all durations `_ms`, all
   sizes logical pixels, all fractions 0 to 1).
9. **A size budget.** Quickshell's whole reference is about 166 KB of text, roughly 40k tokens (inferred at 4 characters per token). Minnow's
   should fit in one file a model can read whole.

## 4. How Lua-scripted programs do it

| Program | Source of docs | Stubs | Checks | Lesson |
|---|---|---|---|---|
| **Neovim** | C and Lua doc comments; options live in one Lua table (`src/nvim/options.lua`) that feeds C code, help and stubs | Generated and shipped (`runtime/lua/vim/_meta/*.gen.lua`) | CI regenerates docs and fails on any diff, runs `lintdoc`, and type-checks its Lua with emmylua_check. `src/gen/lint.lua` bans synonym nouns and verbs, with a frozen list of old exceptions | The best model. The naming lint arrived after the inconsistencies, hence the exceptions. Start with it. |
| **WezTerm** | Hand-written page per option, default in the title | Community only ([wezterm-types](https://github.com/DrKJeff16/wezterm-types)) | `config_builder` flags unknown fields (a warning by default, an error in strict mode) and suggests similar names (`wezterm-dynamic/src/error.rs`) | Best errors. The hand-written pages drift: 44 of 222 config fields have no page of their own (measured; some are covered elsewhere). |
| **AwesomeWM** | LDoc comments with tags for unit, range and nil meaning | Community only | CI fails on any LDoc warning, including a numeric property with no range. Examples in `tests/examples` run against shims, and their output and images go into the docs | The best proof that examples work. |
| **Hammerspoon** | Fixed-format docstrings (Parameters, Returns, Notes) to JSON, HTML, Markdown | A plugin ("EmmyLua" Spoon) builds them from the JSON | CI docs lint fails on a parameter-count mismatch, missing return or unknown module | JSON output lets others build tools. Types are prose, so stubs are approximate. |
| **Hyprland** (Lua config since 0.55) | Separate wiki | Generated at build and installed, by a 987-line Python script of regexes over C++ | A `check-lua-stubs` build target exists; I found no CI workflow that runs it | Quickshell's problem again. I ran it: 41 signatures come out as `(...): any` and 51 as `fun(...): HL.Dispatcher`; most of the rest are typed by hand inside the script. |
| **LÖVE** | Wiki; community [love-api](https://github.com/love2d-community/love-api) table | Community ([LuaCATS/love2d](https://github.com/LuaCATS/love2d)) | None found | A fork warns its data is copied by hand from the wiki. Stubs made by outsiders lag. (Search results only.) |

**LuaCATS** is the annotation format to target: LuaLS and EmmyLua both read it, it is plain comments, and stubs cost nothing at runtime. It
covers optional fields, literal-string unions with a comment per value, callbacks, generics and `@deprecated`. It cannot express ranges, units,
"exactly one of these keys", or lifetimes, and it does not catch unknown table keys. Those need runtime checks and prose. If Minnow picked Luau
instead, it would need a different stub format.

None of the program sites I checked (WezTerm, Neovim, AwesomeWM, Hammerspoon, LÖVE, Hyprland's wiki) serves an `llms.txt`.

## 5. One source for bindings, stubs, docs and tests

Every item needs these fields, whichever option is used: name, summary, type, default or "required", unit and range if numeric, meaning of nil,
errors, lifetime if it is a handle, cost (what wakes and when), since/deprecated, and at least one example.

### Option A: a C++ table that is also the binding
```cpp
constexpr auto bar_fields = checked(std::array{
  field("height", &BarOpts::height, {.doc="Height of the bar.", .unit=Unit::px, .required=true, .min=1, .max=4096}),
  field("color",  &BarOpts::color,  {.doc="Background as `#rrggbb`.", .dflt="\"#000000\""}),
});
```
A build-time program prints the table as JSON, stubs and Markdown.
- **For:** types come from the C++ members, so they cannot drift. A `consteval` check makes a missing doc, unit or default a compile error. No
  parser, no second language. I compiled a small version of this with GCC 15.2 and Clang 21.1: the good table produced a stub and a "did you
  mean" message, and a table with a missing default failed to build with that reason in the error.
- **Against:** long prose and examples are awkward in C++ strings. Widgets written in Lua need another route. Cross-compiling needs a native build
  of the dump tool. Doc text should be kept out of the shipped binary.

### Option B: a description file that generates the binding (recommended)
```lua
-- api/bar.lua
fn "bar" { summary = "Create a bar on one screen edge.",
  opts = { height = { "integer", required = true, unit = "px", range = {1, 4096}, doc = "Height of the bar." },
           color  = { "color", default = "#000000", doc = "Background colour." } },
  returns = "Bar", errors = { "no_output: the named output is not connected" }, example = "examples/bar-minimal.lua" }
```
A generator writes the C++ option structs, strict parser and function declarations, plus the stubs, Markdown, JSON and tests. The C++ author
fills in the declared functions; forgetting one is a link error. Precedents: Neovim's `options.lua`, and wayland-scanner, which Seaside already relies on.
- **For:** prose and examples are easy to write. It covers parts written in C++ and in Lua alike. An API change is one readable diff. The generated
  parser can be plain code with no binding templates. Agents can read the source files directly.
- **Against:** a generator to write and maintain, and a bug in it is a bug in every binding. One more build step.

### Option C: doc comments in the C++, parsed by a tool
- **For:** least intrusive, docs sit beside the code.
- **Against:** this is what Quickshell and Hyprland do, and sections 1 and 4 show the result: unknown types, code bent to suit the parser, and
  nothing that forces a default or unit to exist. A real parser (libclang) fixes the first two, not the third.

**Recommendation: B**, because it is the only one that covers Lua-written widgets and makes good prose easy. A is a sound fallback if you do not
want generated C++. Avoid C. This is a judgement; A's compile-time check is proven, B's generator is not yet built.

### How CI proves it
| Gate | Catches | Precedent |
|---|---|---|
| Every item has all required fields | Missing docs, units, ranges | AwesomeWM, Hammerspoon |
| Walk the live Lua API and compare with the description, both ways | Exposed but undocumented, documented but missing | none found |
| Create each object with no options and compare every value with its documented default | Wrong defaults | Seaside's `tests/unit/config_test.cpp:71-83` does this for its config file |
| Fake D-Bus and Wayland services send known values; compare in the documented unit | The `expireTimeout` and percentage errors above | none found |
| Every Lua block in the docs and every `examples/` file passes `minnow check`, then runs headless with no errors | Stale examples | AwesomeWM; Seaside parses every commented shortcut example |
| Examples meant to fail are tagged with the error they must produce | Broken code that looks usable | none found |
| Examples type-check against the stubs, and a file of known mistakes produces the expected messages | Stubs that disagree with the program | Neovim, in part |
| Regenerate everything; fail on a diff | Forgotten regeneration | Neovim |
| All links resolve; banned synonyms rejected | Dead links, vocabulary drift | Hammerspoon, Neovim |
| Example screenshots published in the docs | Visual breakage | AwesomeWM |

Use distinct C++ types for milliseconds, logical pixels and ratios, so a unit conversion cannot be skipped silently.

**Before each release, an agent eval**: a few dozen plain requests ("a bar with workspaces, clock and battery"), given only the installed docs.
Record how many pass `minnow check` first time, run cleanly, and match a screenshot review. It costs model usage, so not on every commit. It is
the only gate that tests the actual selling point.

## Verdicts
- **KEEP:** versioned reference, cross-links, quirk warnings, doc text living in the main repo.
- **CHANGE:** single source (Option B), structured defaults/units/errors, inherited members shown inline, declared member order, one page per type in
  Markdown as well as HTML, examples that run in CI, tutorial that teaches the cheap way first.
- **STRIP:** regex parsing of C++, no-op doc macros, hand-kept header lists, editor setup that needs the shell to be running.
- **LATER:** MCP server, hosted search, playground. The CLI commands cover the same ground for any agent with a shell.

## Not verified
- The respawn loop in section 2 is read from code, not run. Nothing was built or run against the live session.
- Neither language server was tried with real Quickshell or a real Minnow API; the stub test used an invented one.
- Default, error and lifetime counts are keyword matches and will be off by some.
- AwesomeWM, Hammerspoon, Neovim and WezTerm findings come from their current source, sparsely checked out; LÖVE's from search results only.
- I read the first part of the QML Language guide, not all of it, and did not review the separate examples repo.
