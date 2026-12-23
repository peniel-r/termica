# termica design

This document covers how termica is put together and why. The first half
describes the architecture as it stands at v0.0. The second half is a set of
**architecture decision records** (ADRs), each one short, self-contained and
linked back to the code. The measurements and dead ends behind these
decisions are in the [archived diary](docs/archive/PLAN-milestones-0-9.md).

- [System overview](#system-overview)
- [Modules](#modules)
- [Data flow](#data-flow)
- [Threading model](#threading-model)
- [Input routing](#input-routing)
- [Rendering](#rendering)
- [Configuration lifecycle](#configuration-lifecycle)
- [Status bar](#status-bar)
- [Target architecture (v0.2)](#target-architecture-v02)
- [Decision records](#decision-records)

---

## System overview

termica is a thin **embedder** around libghostty-vt. The library owns
everything that is terminal semantics. termica owns everything that is
Windows, pixels or policy.

```mermaid
flowchart TB
    subgraph OS["Windows"]
        conpty["ConPTY / conhost"]
        shell["Shell process: pwsh, cmd, ..."]
        dwm["DWM: Mica, regions"]
        clip["Clipboard"]
        reg["Font registry"]
        git["git.exe"]
    end

    subgraph termica["termica.exe"]
        main["main.c: event loop, input, frame"]
        term["term.c: libghostty-vt wrapper"]
        pty["pty.c: ConPTY, reader thread, ring buffer"]
        glyph["glyph.c: fonts and glyph cache"]
        chrome["window.c, panel.c, geometry.c"]
        cfg["lua_engine.c, settings.c, statusbar.c"]
        gitc["git.c: background status"]
    end

    ghostty[("libghostty-vt: parser, screen, encoders")]
    sdl[("SDL3 + SDL3_ttf: window, input, renderer")]

    main --> term --> ghostty
    main --> pty --> conpty --> shell
    main --> glyph --> sdl
    main --> chrome --> dwm
    main --> cfg
    main --> gitc --> git
    main --> sdl
    main --> clip
    glyph --> reg
```

**The boundary rule:** if the behaviour is defined by a VT spec (parsing,
modes, encoding, reflow, selection semantics), it comes from libghostty-vt.
termica adds gestures, drawing, process management and user-facing policy.
It never reimplements an escape sequence.

## Modules

| Module | Responsibility | Depends on |
|---|---|---|
| `main.c` | Entry point, CLI parsing, startup/teardown, timers, `fit_grid`, event loop | `app`, `session`, `input`, `render`, `chrome`, `console`, `embed`, `font_lookup`, `lua_engine`, `lua_render`, `lua_ui`, `ui_layout`, `fs_worker`, `ui_settings` |
| `app.h` | Shared `App` struct, layout/timer constants and `SDL_EVENT_USER` codes | `session`, `git`, `glyph`, `panel`, `settings`, `statusbar`, `ui_settings`, `window` |
| `session.{h,c}` | Per-tab terminal, PTY, search, selection, IME and bounded output pump | `term`, `pty`, `search`, SDL |
| `input.{h,c}` | Keyboard, text/IME, mouse, search and hyperlink interaction | `app`, `chrome`, `hyperlink`, `lua_engine`, `lua_render`, `ui_layout` |
| `render.{h,c}` | Damage-tracked grid row cache, Lua 2D layers, Clay UI panel rendering, search highlights and hovered links | `app`, `chrome`, `lua_render`, `ui_layout`, `ui_render`, `style` |
| `chrome.{h,c}` | Frame geometry, tab strip (with optional Lua formatting), search overlay and status bar | `app`, `lua_engine` |
| `term.{h,c}` | Terminal state, encoders, selection and OSC callbacks | libghostty-vt |
| `pty.{h,c}`, `pty_posix.c` | ConPTY or POSIX PTY, child process, asynchronous FIFO I/O, resize and cleanup | Win32 or POSIX, **no SDL** |
| `glyph.{h,c}` | Fonts, bounded glyph atlases, HarfBuzz-shaped runs, fallback and drawing | SDL3_ttf, `embed`, `font_lookup` |
| `style.{h,c}` | Turns a cell style into colours and decorations | pure |
| `geometry.{h,c}` | Squircle math shared by the panel, Liquid Glass SDF and the window region | pure |
| `panel.{h,c}` | Translucent panel fill and border, antialiased corner masks | SDL renderer |
| `glass.{h,c}` | Liquid Glass surface optics (squircle SDF, convex rim refraction, RGB dispersion, Dual Kawase wallpaper blur, opposing-light specular contours and glass capsules) | SDL renderer, `geometry`, WIC (Win32) |
| `window.{h,c}` | Window creation, decoration presets, hit test, DWM/composition backdrop, `SetWindowRgn` | SDL, DWM |
| `lua_engine.{h,c}` | Embedded Lua 5.4 VM, `termica` module, nested config extraction, watchdogs, memory cap, proxies | Lua 5.4, `lua_ui`, `settings`, `keys`, `colors`, `app` |
| `lua_render.{h,c}` | Retained 2D background/overlay draw lists (`DrawContext`), dirty caching, texture cache | Lua 5.4, `chrome`, `glyph`, SDL renderer |
| `clay_impl.c` | Isolated C99 build unit for Clay v0.14 (`CLAY_IMPLEMENTATION`) | Clay v0.14 (`clay.h`) |
| `ui_layout.{h,c}`, `ui_internal.h` | Lazy Clay layout solver, zero-panel fast path, viewport computation, sash resize, hit testing and scroll containers | Clay v0.14, SDL |
| `ui_render.{h,c}` | Translates `Clay_RenderCommandArray` to SDL3 primitives, Liquid Glass capsules, borders, scissor clips and glyphs | `ui_internal`, `glass`, `glyph`, SDL renderer |
| `lua_ui.{h,c}` | `termica.panel`, `termica.fs`, `termica.workspace.apply_layout`, `UiBuilder` with element-stack unwinding and FS polling | Lua 5.4, `lua_engine`, `ui_internal`, `fs_worker` |
| `fs_worker.{h,c}` | Bounded async directory scanner thread (`FS_QUEUE_CAP = 16`, `FS_MAX_ENTRIES = 512`), cancellation and `APP_EVENT_FS` wakeup | Win32/POSIX, SDL threads |
| `settings.{h,c}`, `statusbar.{h,c}` | Lua config lifecycle (`termica.lua`), shared validators, and Starship-style TOML bars | `lua_engine`, tomlc17 (bars) |
| `config_watch.{h,c}`, `ui_settings.{h,c}` | Windows, Linux and macOS file watches (`termica.lua`, `require`d modules, bar TOMLs) and separate `ui_overrides.toml` persistence | Win32/POSIX, SDL, tomlc17 |
| `search.{h,c}` | Incremental scrollback search and match navigation | libghostty-vt, PCRE2 |
| `hyperlink.{h,c}` | OSC 8 and detected URLs, scheme validation and desktop opening | libghostty-vt, SDL/Win32 |
| `clipboard.{h,c}`, `desktop_signal.{h,c}` | Clipboard read policy, notifications and platform progress | SDL, Win32/GIO/Cocoa |
| `diagnostics.{h,c}` | Local log, version and unhandled-exception minidump | Win32, DbgHelp |
| `toast.{h,c}` | In-window reload and save error feedback | SDL |
| `git.{h,c}` | Deadline-bounded background `git status --porcelain=v2 --branch` and its parser | Win32/POSIX |
| `font_lookup.{h,c}` | Installed family and face lookup | registry, Fontconfig or CoreText |
| `embed.{h,c}`, `fonts.rc.in`, `fonts.S.in` | Lilex Nerd Font and Symbols NF compiled into the executable | Win32 resources or Unix binary sections |
| `console.{h,c}` | Reattaches the launching console for diagnostics (GUI-subsystem exe) | Win32 |
| `selftest.c` | Headless checks, including real ConPTY round trips | all of the above |

`style.c` and `geometry.c` have no SDL or Win32 state, and `pty.c` has no
SDL dependency. That separation is what keeps most of the code headless-testable.

## Data flow

### A keystroke, round trip

```mermaid
sequenceDiagram
    participant U as User
    participant SDL as SDL event loop
    participant M as main.c
    participant T as term.c (libghostty-vt)
    participant P as pty.c
    participant R as reader thread
    participant C as ConPTY + shell

    U->>SDL: key down
    SDL->>M: SDL_EVENT_KEY_DOWN
    M->>M: app binding? (Ctrl+Shift+...)
    M->>T: key encoder (mods, mode-aware)
    T-->>M: bytes
    M->>P: pty_write(bytes)
    P->>C: WriteFile(input pipe)
    C-->>R: output bytes (ReadFile)
    R->>R: copy into ring buffer
    R->>SDL: SDL_PushEvent (wake)
    SDL->>M: pty event
    M->>P: pty_read(drain ring)
    M->>T: term_write(bytes)
    T-->>P: replies (DA, DSR, ...) via WRITE_PTY callback
    M->>M: draw frame from render state
```

### Process lifecycle

```mermaid
stateDiagram-v2
    [*] --> FirstFit: window created, grid measured
    FirstFit --> Spawned: CreatePseudoConsole(cols x rows)\nCreateProcessW (suspended)
    Spawned --> Running: assign kill-on-close job, start I/O workers, resume child
    Running --> Running: resize -> ResizePseudoConsole
    Running --> Closing: shell exits (exit, crash)
    Running --> Closing: window closed / Ctrl+Shift+Q
    Closing --> [*]: stop writer, drain during ClosePseudoConsole, join reader, close job
```

On Linux and macOS, each session uses an `openpty` master/slave and a new
controlling-terminal session. The child executes the configured UTF-8 argv
directly without a shell command string; reader/writer threads preserve bounded
output backpressure and FIFO input, and resize uses `TIOCSWINSZ`. Closing the
session terminates its shell and jobs, and reaps the direct child.

## Threading model

```mermaid
flowchart LR
    subgraph Main["Main thread"]
        ev["SDL event loop"]
        tw["term_write / term_paste / term_resize"]
        draw["render"]
        pw["pty_write"]
    end
    subgraph Reader["pty reader thread"]
        rf["ReadFile"] --> ring[("bounded ring buffer")]
    end
    subgraph Git["git worker"]
        gs["git status (deadline-bounded)"]
    end
    ring -->|pty_read (main)| tw
    rf -->|SDL_PushEvent only| ev
    gs -->|result polled by main| ev
```

These rules are invariants, so don't break them:

1. **Only the main thread touches the terminal.** `term_write`, `term_paste`
   and `term_resize` all run on it. The `WRITE_PTY` reply callback runs inside
   `term_write`, so it is on the main thread too.
2. **The reader thread only copies bytes and wakes the loop.** It never calls
   SDL rendering or terminal APIs.
3. **Backpressure is real.** When the ring buffer is full, the reader waits on
   a condition variable. That stalls conhost, which stalls the child. Memory
   stays bounded, and that is the correct terminal behaviour.
4. **Nothing mutates the terminal inside a libghostty callback.** The VT
   stream is paused there. Callbacks record state, and the main loop acts on
   it afterwards.
5. **Grid refs are snapshots.** They stay valid only until the next mutating
   call. Long-lived anchors use `GhosttyTrackedGridRef`.
6. **Workers are joined before their state is freed.** See
   [ADR-026](#adr-026-memory-ownership-and-copy-elision) for shutdown and
   buffer lifetime rules.

## Input routing

### Keyboard

```mermaid
flowchart TD
    k["SDL key event"] --> ime{"IME composing?"}
    ime -- yes --> pre["draw preedit at cursor"]
    ime -- no --> bind{"Ctrl+Shift binding? (scancode)"}
    bind -- yes --> act["app action: copy, scroll, opacity, backdrop, quit"]
    bind -- no --> paste{"Ctrl+V or Ctrl+Shift+V?"}
    paste -- yes --> gp["ghostty_terminal_paste: bracketed, unsafe check"]
    gp -- unsafe --> ask["confirm dialog"]
    paste -- no --> txt{"SDL text key?"}
    txt -- yes --> ti["SDL text input -> pty"]
    txt -- no --> enc["ghostty key encoder, Alt passed through"]
    enc --> bottom["jump viewport to bottom"] --> w["pty_write"]
    ti --> w
    gp --> w
```

Text keys bypass the encoder because SDL delivers their character separately as
`SDL_EVENT_TEXT_INPUT`. Sending both is not merely redundant: in Kitty keyboard
modes the encoder turns an ordinary letter into a CSI-u sequence, so the program
would receive the character twice. Shortcut keys still use the encoder, and any
text SDL produces for one of those is dropped.

### Pointer

```mermaid
flowchart TD
    m["mouse event"] --> zone{"where?"}
    zone -->|title bar buttons| btn["min / max / close"]
    zone -->|scrollbar strip| sb["drag thumb / page"]
    zone -->|resize border / drag strip| hit["SDL hit test (OS handles)"]
    zone -->|cell grid| shift{"Shift held?"}
    shift -- no --> track{"program tracking mouse?"}
    track -- yes --> menc["ghostty mouse encoder -> pty"]
    track -- no --> local
    shift -- yes --> local["app gestures"]
    local --> sel["click count: cell / word / line, Alt: block"]
    local --> wheel["wheel: scroll viewport 3 rows"]
```

## Rendering

Each frame is drawn from libghostty's **render state**. Search and hyperlink
lookup also read grid snapshots on the main thread; those snapshots are not
retained across terminal mutations.

1. Panel: either the translucent fill with squircle masks, or a light tint
   over the DWM backdrop, followed by any cached Lua `render-background` commands.
2. Title bar, when enabled for a custom frame (and tab labels, optionally formatted
   and cached via Lua `format-tab-title`).
3. Images in the **below-background** layer, over the panel fill but under
   every cell background.
4. Cell backgrounds, then images in the **below-text** layer, then glyphs and
   decorations, then images in the **above-text** layer. Within a layer,
   placements are sorted by z-index and then by image id, and every image
   layer is clipped to the cell grid.
5. Backgrounds and text are cached as two premultiplied transparent row layers
   per row. Only damaged rows are repainted; all row layers are composited
   onto each fresh window frame. Unsupported render targets fall back to
   direct rendering in the same order.
6. Glyphs share bounded texture atlas pages, with separate style and colour
   entries and whole-page eviction. Oversized glyphs use a temporary texture.
   Adjacent printable-ASCII cells with the same style and colour are shaped
   as one HarfBuzz run when `[font] ligatures` is enabled (the default), so
   ligatures stay whole; every glyph is still drawn at its own cell's x, so
   the grid never drifts.
7. Decorations: the five underline kinds, strikethrough, overline.
8. Cursor (block, hollow, bar or underline, with a blink phase) and the IME
   preedit.
9. Status bar and top bar: second `Glyphs` instances with their own fonts,
   followed by any cached Lua `render-overlay` commands.
10. Scrollbar thumb, search overlay, and toasts.

### Font resolution

```mermaid
flowchart TD
    cli["CLI path?"] -- yes --> open
    cli -- no --> face{"font.face"}
    face -- empty --> builtin["Lilex Nerd Font (embedded)"]
    face -->|readable file| open["open file + sibling bold/italic"]
    face -->|family name| reg["registry lookup HKCU then HKLM"] --> open
    open -- fails --> builtin
    open --> per["per glyph: chosen face"]
    builtin --> per
    per -- missing --> maple["Lilex Nerd Font regular"]
    maple -- missing --> sym["Symbols Nerd Font Mono"]
    sym -- missing --> blank["blank cell (v0.1: system fallback)"]
```

## Configuration lifecycle

`termica.lua` and `ui_overrides.toml`, along with `statusbar.toml` and `top_bar.toml`, load over defaults at startup. File watchers (`ReadDirectoryChangesW` on Windows, `inotify` on Linux, `kqueue` on macOS) monitor the configuration directory and any `.lua` modules imported via `require()` or `termica.add_to_config_reload_watch_list()`. Main configuration changes are debounced (50 ms) and evaluated transactionally inside a fresh `LuaEngine` VM; syntax errors, runtime errors, budget/memory limit failures, or invalid font faces preserve the active VM and settings and show an error toast. Font, colors, keys, scrollback, window settings, Lua hooks, and status bars apply to running sessions.

Interactive UI changes (opacity, backdrop, tab/bar visibility) write atomically to a separate `ui_overrides.toml` file without touching `termica.lua`. When `termica.lua` is reloaded and changes a base value, any matching override in `ui_overrides.toml` is reconciled (cleared) automatically. Closing the app never rewrites configuration files.

## Status bar

The status bar follows the Starship model. There are three containers,
`format`, `center_format` and `right_format`, each a string of `$module`
tokens and literals. Each module's `format` is a template of
`[text]($style)` groups, with `$symbol` and `$value` substituted. A single
space after a module that renders empty is dropped, which is why the git
section disappears cleanly outside a repository.

```mermaid
flowchart LR
    sh["shell + termica snippet"] -->|OSC 7 file://host/path| pwd["term.pwd"]
    sh -->|OSC 133 A/B/C/D| cmd["running, exit code, duration"]
    pwd --> gitreq["git request (throttled)"]
    cmd --> gitreq
    gitreq --> worker["git worker thread"] --> gitstate["branch, ahead/behind, dirty"]
    pwd & cmd & gitstate & clock["clock"] --> render["statusbar render -> styled runs"]
```

OSC 9;9 emitters may wrap absolute Windows paths in quotes; the callback
removes a matching pair for drive and UNC paths. For integrations that emit
OSC 133 B and D but no C, an unmodified Enter at the marked prompt supplies
an approximate start time. A C marker takes precedence. An unmatched D
updates status but cannot supply a duration.

<details>
<summary>The built-in default <code>statusbar.toml</code></summary>

```toml
format = "$directory"
center_format = "$git_branch $git_status"
right_format = "$program_status $cmd_duration $cmd_status $time  $busy"

[font]
face = ""
size = 11.0

[directory]
format = "[$symbol $value]($style)"
symbol = ""
style = "fg:#9ccfd8 bold"
truncation_length = 1
home_symbol = ""

[git_branch]
format = "[$symbol $value]($style)"
symbol = ""
style = "fg:#c4a7e7 bold"

[git_status]
format = "[$value]($style)"
symbol = ""
style = "fg:#ebcb8b"
ahead = "⇡ "
behind = "⇣ "
diverged = "⇕ "
dirty = " "
clean = "✓ "
conflicted = "= "

[cmd_status]
format = "[$symbol]($style)"
symbol = ""
style = ""
style_success = "fg:#a3be8c"
style_failure = "fg:#bf616a"
symbol_success = "✓"
symbol_failure = "✗"

[cmd_duration]
format = "[$symbol$value]($style)"
symbol = ""
style = "fg:#ebcb8b"
min_time = 0

[time]
format = "[$symbol$value]($style)"
symbol = "󰥔 "
style = "fg:#d8dee9"
time_format = "%H:%M"

[busy]
format = "[$symbol]($style)"
style = "fg:#F54F2E"
```

</details>

## Target architecture (v0.2)

`App` owns shared window state and a list of independent `Session`s, each
with its own terminal, ConPTY, search and selection state.

```mermaid
classDiagram
    class App {
        SDL_Window window
        SDL_Renderer renderer
        Glyphs glyphs
        Panel panel
        Settings settings
        StatusBar statusbar
        List~Session~ sessions
        int active
    }
    class Session {
        Term term
        Pty pty
        Selection selection
        ScrollState scroll
        Profile profile
        string title
    }
    class Profile {
        argv command
        cwd
        env
    }
    class Input {
        route_key()
        route_mouse()
    }
    class Render {
        draw_frame()
    }
    class Chrome {
        tab_strip()
        title_bar()
    }
    App "1" *-- "many" Session
    Session --> Profile
    App ..> Input
    App ..> Render
    App ..> Chrome
```

What doesn't change: the threading rules (one reader thread per session, with
every terminal still mutated only on the main thread) and the boundary rule.

---

## Decision records

The format is **Context** (why a decision was needed), **Decision**, and
**Consequences** (including the costs). The status is *Accepted* unless noted
otherwise.

### ADR-001: libghostty-vt as the emulation core

- **Context:** Writing a correct VT parser, screen model, reflow and key
  encoder is years of work.
- **Decision:** Use libghostty-vt for parsing, screens, scrollback, reflow,
  selection semantics, and key, mouse, focus and paste encoding. The native
  Zig build pins libghostty-vt 1.0.1 and verified dependency hashes, using the
  Windows release binaries and building the Unix library from pinned source.
- **Consequences:** termica inherits Ghostty's fidelity, including the kitty
  keyboard protocol. Behaviour bugs often belong upstream. API changes are
  absorbed when the pinned library version is bumped.

### ADR-002: C23 (originally C99) + SDL3 + SDL3_ttf

- **Context:** The project needs per-pixel transparency, GPU rendering, IME
  and input, on a small dependency footprint.
- **Decision:** Strict C23 for project code (amended from C99 when embedding Lua
  5.4 so `#embed`, typed enums, `constexpr`, `nullptr`, and `<stdckdint.h>` can
  be used cleanly), built with `-Wall -Wextra -pedantic`. Third-party C
  libraries stay isolated on their own standards (`lua` on C99, `tomlc17` on C17).
  SDL3 provides the window, events and renderer (Direct3D 11/12), and SDL3_ttf
  the glyphs. Dependencies and content hashes are pinned in `build.zig.zon`.
- **Consequences:** SDL and supporting C libraries are linked statically;
  Windows also ships libghostty-vt and ConPTY runtime binaries. Zig supplies
  the C23 compiler. Effects SDL does not expose, such as DWM materials and
  window regions, are done with Win32 through the `HWND`.

### ADR-003: Native Zig build system and pinned compiler

- **Context:** One reproducible dependency graph must preserve Windows,
  Linux and macOS features, cross-target builds, resources and release staging.
- **Decision:** Use official Zig **0.17.1** for the native `build.zig` graph
  and C/C++ compilation. This replaces the previous CMake/llvm-mingw decision;
  there is no wrapper or alternate preset toolchain. Pin package URLs and
  content hashes in `build.zig.zon`. Default builds are ReleaseFast and
  `0.3.3-dev`; `-Drelease=true` produces `0.3.3`. Standard target and prefix
  options control cross-compilation and staging. Git revision lookup is optional.
- **Consequences:** Windows requires no Visual Studio or separate compiler.
  Unix still needs its native system SDK and development libraries. The exact
  Zig pin also satisfies libghostty-vt's source build requirement. Dependency
  downloads use Zig's global package cache; compilation uses `.zig-cache`.
  ASan/UBSan are opt-in with `-Dsanitize=true`; Windows has no LeakSanitizer.

### ADR-004: ConPTY transport with a reader thread and a bounded ring buffer

- **Context:** The shell has to run in a real pseudoconsole, and output must
  never block the UI.
- **Decision:** `pty.c` creates two anonymous pipes and
  `CreatePseudoConsole`. A reader thread copies `ReadFile` output into a
  bounded ring buffer and wakes the main loop with `SDL_PushEvent`. A full ring
  buffer blocks the reader, which is the backpressure. `pty.c` has no SDL
  dependency, and notification goes through a callback.
- **Consequences:** Memory stays bounded and the module is testable headlessly.
  Writes are still synchronous on the main thread, which is why large pastes
  block (fixed by PLAN 1.7). UTF-8 sequences split across reads are safe,
  because only `term_write` consumes the byte stream.
- **Amendment (images):** `pty.c` takes `CreatePseudoConsole`,
  `ResizePseudoConsole` and `ClosePseudoConsole` from a `conpty.dll` beside
  the executable when `OpenConsole.exe` is there too, loaded by absolute path
  only; otherwise from kernel32. The inbox host consumes APC on output;
  OpenConsole 1.22 and later relays it. Both hosts eat APC strings on input
  and leave a stray `\`, so the terminal's APC replies go through
  `pty_write_reply`, which sends each APC byte as a win32-input-mode key-down
  event (`CSI 0;0;<byte>;1;0;1 _`); the program reads the original bytes.
  Keys, pastes and every other reply are written unchanged.

### ADR-005: Process tree ownership

- **Decision:** Start the child **suspended**, assign it to a
  `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` job, then resume it. Closing the
  pseudoconsole is the primary shutdown path, and the job is the safety net.
  When the shell exits, the window closes.
- **Consequences:** Closing the window can never leave `conhost.exe` or
  grandchildren behind. The last output of a crashed shell is not kept on
  screen.

### ADR-006: Child environment and standard handles

- **Decision:** The child gets termica's environment, with `TERM` filled in if
  it is missing or `dumb`, `COLORTERM` filled in if it is missing, and
  `TERMICA=1` and `TERMICA_SHELL_INTEGRATION=1` added. It is created with
  `STARTF_USESTDHANDLES` and NULL handles, so conhost attaches the
  pseudoconsole instead of the console that launched termica.
- **Consequences:** Prompt tools stop degrading to dumb mode, and the
  integration snippets can detect termica. No `chcp 65001` is needed, because
  ConPTY round trips UTF-8, which the self test verifies with non-ASCII
  arguments.

### ADR-007: Main-thread-only terminal mutation

- **Decision:** See [Threading model](#threading-model). All libghostty calls
  happen on the main thread, and callbacks only record state.
- **Consequences:** The terminal needs no locks. This must be kept when
  sessions multiply (v0.2).

### ADR-008: App bindings live under Ctrl+Shift, Alt belongs to the shell

- **Context:** Readline and PSReadLine Meta bindings use `Alt+*`, and
  `Ctrl+Alt` is AltGr on many keyboard layouts.
- **Decision:** Every app action is a `Ctrl+Shift` chord, matched by
  **scancode** (the keycode for Shift+C is not `SDLK_C`). Modifier unions are
  tested per side, because SDL3 `KMOD_*` values are L|R unions.
- **Consequences:** `Alt+b` and `Alt+f` work in shells. One exception remains:
  `Ctrl+V` pastes, which hides vim's visual-block key. PLAN 1.2 makes bindings
  configurable and changes that default.

### ADR-009: Pointer ownership and selection

- **Decision:** If a program enables mouse tracking, grid events go to the
  mouse encoder. **Shift** always takes the pointer back. The wheel asks the
  encoder first and scrolls only if nothing was produced. Gestures (click
  count, drag) belong to termica. Selection semantics (word boundaries, line
  extents, tracking through reflow) come from libghostty. A drag anchor is a
  `GhosttyTrackedGridRef`, so output that arrives mid-drag cannot slide it.
- **Consequences:** `fzf` and vim get the mouse, while scrollback and selection
  stay reachable. The selection is shown by swapping colours, so no extra
  colour is needed. Copy is explicit (`Ctrl+Shift+C`), with copy-on-select as
  an opt-in.

### ADR-010: Clipboard policy

- **Decision:** Pasting goes through `ghostty_terminal_paste`, which handles
  bracketed paste and detects unsafe pastes. Termica applies a stricter gate
  on top (`src/term/paste_guard.c`, IP-001): line breaks without bracketed
  paste, control characters, bidi controls, and an embedded end-of-paste
  marker open a preview dialog with **Paste** (trailing line breaks trimmed,
  offered only when nothing would run), **Paste and run**, and **Cancel**.
  Bracketed multi-line pastes are not gated, so normal work stays fast.
  OSC 52 writes default to **`ask`**, because a remote host
  could otherwise replace the clipboard silently. OSC 52 reads are not
  answered yet.
- **Consequences:** The defaults are safe and the user can opt in to more.
  The policy dialog runs outside the VT callback (see ADR-007).

### ADR-011: TOML configuration for bars and UI overrides (`statusbar.toml`, `top_bar.toml`, `ui_overrides.toml`)

- **Context:** The original `key = value` format could not express sections
  or types, and saving on exit overwrote edits made while termica was running.
  (Main settings later moved from `termica.toml` to `termica.lua`; see ADR-025.)
- **Decision:**
  - The parser is tomlc17, built as its own C17 target. Files are read with
    `SDL_LoadFile` rather than narrow `fopen`, so non-ASCII profile paths work.
  - Values are validated by TOML type and range. `nan` and `inf` are rejected.
    A bad value keeps the previous one.
  - A syntax error rejects the whole document.
  - Key names fold case and `-`/`_`.
  - Saves write a temporary file and rename it over the original. A save is
    **skipped** if the FNV-1a fingerprint on disk differs from what was loaded.
- **Consequences:** A file can never be half-written or have a hand edit
  clobbered. Comments are lost on the canonical rewrite, which PLAN 2.9
  revisits. Changes need a restart until hot reload (PLAN 2.5).

### ADR-012: Fonts are embedded, and families are resolved through the registry

- **Decision:** Lilex Nerd Font (regular, bold, italic, bold-italic) and Symbols Nerd Font Mono are
  compiled in as RCDATA resources, roughly 9.5 MB. `font.face` accepts a path
  or an installed family name, resolved from the HKCU and then HKLM font
  registry, with `Regular` preferred. Sibling bold and italic faces are
  discovered by naming convention, and bold is faked when there is no bold face.
- **Consequences:** Icons and prompts work with nothing installed. The
  executable is large. CJK and emoji are missing (PLAN 1.5). The glyph cache
  covers the BMP only, so out-of-BMP glyphs are drawn uncached.

### ADR-013: Custom window chrome on DWM

- **Context:** The target look is borderless and translucent, with
  macOS-style continuous corners and optional Windows 11 materials.
  `DWMWA_WINDOW_CORNER_PREFERENCE` does nothing for a per-pixel transparent
  window.
- **Decision:** termica draws a **squircle** panel (`(u/r)^4 + (v/r)^4 <= 1`,
  10 pt radius, 4×4 supersampled masks). Mica, Mica Alt and Acrylic come from
  `DWMWA_SYSTEMBACKDROP_TYPE` plus `DwmExtendFrameIntoClientArea(-1)`, with the
  window shaped by `SetWindowRgn`. Frames come as presets (`rounded`,
  `square`, `compact`, `native`) rather than separate knobs. `native` is the
  escape hatch back to the real Windows frame. The drawn title bar's buttons
  are `SDL_HITTEST_NORMAL`. DWM's minimize/maximize/restore transitions stay
  enabled (`DWMWA_TRANSITIONS_FORCEDISABLED = FALSE`), so the custom frame
  fades and scales like Explorer or Teams; because it covers the whole client
  area there is no system frame to flash mid-transition.
- **Consequences:** The look is distinctive. With a backdrop on, the region's
  corners are aliased and clicks outside the shape pass through. Windows 10
  falls back to the panel. A rebuild on DPI change is needed (PLAN 1.4). The
  window animations follow the user's "Animate windows when minimizing and
  maximizing" system setting rather than being hard-coded.

### ADR-014: GUI subsystem with console reclaim

- **Decision:** `WIN32_EXECUTABLE`, so no console appears on double-click.
  `console.c` reattaches the parent console for diagnostics only when no
  standard handles were given, and leaves pipes and redirected handles alone.
- **Consequences:** `--selftest` output can still be captured. `run.ps1` must
  wait for the process explicitly.

### ADR-015: Status bar data comes from shell integration, not process inspection

- **Context:** The working directory could be read from the child's PEB, but
  PowerShell does not keep its process directory in sync with `$PWD`.
- **Decision:** Use the standard sequences: OSC 7 for the directory and OSC 133
  A/B/C/D for prompt and command boundaries, decoded by libghostty callbacks.
  Opt-in snippets for pwsh, bash and zsh **wrap** the existing prompt. Git
  runs on a worker thread with a deadline, closes its own pipe handles and is
  throttled. The spinner glyphs are fixed in code.
- **Consequences:** It works with Starship and oh-my-posh, and the same
  protocol works over ssh. Without the snippet, the bar degrades to the
  spawn directory and hides the command modules. A `git` that hangs can never
  hang shutdown.

### ADR-016: Verification policy

- **Context:** Synthetic desktop-wide input (`SendKeys`, `mouse_event`) lands
  in whichever window is focused, and it disturbs the user's session.
- **Decision:** These count as evidence:
  - The headless `--selftest`.
  - Messages posted to termica's own `HWND`.
  - A visible change in termica's own pixels.

  These do **not** count:
  - Desktop-wide injection whose only proof is outside the window (the
    clipboard, an absent dialog).
  - Any negative result.

  Features that can only be checked with real input are listed as manual
  checks in the stage checklist.
- **Consequences:** Claims stay honest. Some features (IME, autoscroll, the
  OSC 22 cursor) wait for a human pass before release (see PLAN v0.1 exit
  criteria).

### ADR-017: Bounded search, explicit desktop effects and live config

- **Decision:** Search uses PCRE2 with bounded work per frame; terminal grid
  access stays on the main thread. Each session's output pump is bounded so
  continuous output cannot monopolize the event loop. Hyperlinks are resolved
  at the pointer and only HTTP, HTTPS and mailto URIs reach the OS.
- **Decision:** OSC clipboard reads and notifications are policy-gated and
  default to deny. Notifications and taskbar progress are dispatched outside
  libghostty callbacks. Windows toast registration is deferred until an
  approved notification.
- **Decision:** Watch both TOML files and apply validated snapshots live. Save
  only keys changed through the UI rather than rewriting the file on exit.
- **Consequences:** Search can advance incrementally over large histories;
  Windows controls whether a submitted toast is displayed. A simultaneous
  external edit can still race the final compare-and-rename of a UI save.

### ADR-018: Retained rows and bounded glyph atlases

- **Decision:** SDL target textures retain each grid row independently; the
  renderer repaints damaged rows, then composites all layers over the fresh
  panel. Premultiplied alpha preserves translucent backgrounds and a direct
  drawing fallback is used if render targets or blending are unavailable.
  Glyphs, text clusters and shaped glyph indices share bounded atlas pages;
  eviction invalidates entries through generation counters. Device reset
  discards both caches.
- **Consequences:** Chrome and overlays remain fresh without rerasterizing
  unchanged grid rows. Render-target memory scales with the viewport, and
  unsupported graphics backends still draw complete frames correctly.

### ADR-019: Local crash diagnostics and release identity

- **Decision:** On Windows, write a local log and a normal minidump for an
  unhandled exception. The exception filter delegates dump writing to a
  prestarted worker so stack overflows have a separate stack. Set
  `TERMICA_DIAGNOSTICS=0` to disable diagnostics; `--version` reports the
  build and loaded libghostty version without starting the UI.
- **Consequences:** Minidumps may contain private memory, paths and secrets;
  reports must not be published without review.

### ADR-020: Images come from libghostty, sixel is not reimplemented

- **Context:** Programs draw pictures with the Kitty graphics protocol and,
  historically, sixel. ADR-001 makes libghostty-vt the only parser of escape
  sequences, so termica may draw images but must not grow a competing one.
  libghostty-vt 1.0.1 parses Kitty graphics and exposes storage, pixels and
  render-state placements; it does not parse sixel. Kitty graphics travel in
  APC sequences, which the inbox ConPTY consumes on output and every ConPTY
  consumes on input (see the ADR-004 amendment).
- **Decision:** Add `image.c` as a texture cache and pasteboard, not a parser.
  `term.c` keeps a bounded 32 MiB Kitty storage, leaves the file and
  shared-memory media disabled so only in-band payloads are accepted,
  installs SDL's PNG decoder with `ghostty_sys_set` before the first terminal
  exists, and the renderer reads placements from
  `GHOSTTY_RENDER_STATE_DATA_IMAGE_ITERATOR`. Textures are keyed by image id
  and image generation, capped at 32 entries and 64 MiB with
  least-recently-used eviction, and drawn in the below-background, below-text
  and above-text layers sorted by z. Animation ticks run once per frame and
  schedule a single redraw no sooner than 8 ms. Sixel is documented as
  unsupported until upstream parses it; termica adds no second protocol
  parser.
- **Consequences:** Image correctness, protocol quirks and animation timing
  follow the library. The renderer is exercised by `--selftest` and by
  synthetic input fed straight into the terminal. On Windows, a program in a
  tab can display images only when `conpty.dll` and `OpenConsole.exe` sit
  beside `termica.exe`; builds and release packages place them there
  (ADR-024), and with the inbox ConPTY images stay invisible.
  ConPTY answers DA1 itself, so programs that detect Kitty support with an
  APC query followed by DA1 may decide too early that it is missing; explicit
  protocol selection and `q=2` transmissions are unaffected. Supporting sixel
  later needs a protocol value in the render state
  and a matching branch in `image.c`, but still no escape-code parser here.
  Image textures are an extra memory cost on top of terminal storage, and a
  program that scrolls through large screenshots pays texture uploads until
  the cache evicts them. Sixel users need another terminal.

### ADR-021: Ligatures come from shaped ASCII runs, not per-cell glyphs

- **Context:** Programming fonts draw `->`, `=>`, `===` and similar sequences
  as one glyph spanning several cells. Per-cell drawing cannot see across
  the cell boundary, so those glyphs never appear. SDL_ttf already shapes
  text with HarfBuzz internally but does not expose the shaped glyphs; it
  does expose text layout operations and `TTF_GetGlyphImageForIndex()`.
- **Decision:** Group adjacent cells that are single printable-ASCII
  characters with the same face, bold/italic state, foreground colour,
  decorations and hyperlink state. Lay the group out as one `TTF_Text` with
  no drawing engine, then read its copy operations. A one-cell cluster is
  positioned from its own bearing, so the grid never accumulates font-advance
  drift; a multi-cell cluster is re-shaped on its own and drawn at the first
  cell. Shaped glyph indices use a separate face/index cache and the same
  bounded atlas as ordinary glyphs. `[font] ligatures = false` turns run
  shaping off and forces the per-cell path; a live change invalidates the row
  cache. Cursors, wide cells, fallback faces, combining clusters and control
  characters keep the per-cell path. If shaping cannot be initialised, the
  terminal silently falls back to per-cell drawing.
- **Consequences:** Fonts with programming ligatures render them without
  changing cell geometry, selection or cursor behaviour. Colour changes,
  cursors and fallback cells split a run, so a ligature can disappear when
  its cells are styled differently. Layout costs one shape per styled run in
  a damaged row, and a few hundred bytes for the run buffer. The
  implementation depends on SDL_ttf's public text-layout operation
  structure, which is pinned with the dependency.

### ADR-022: Liquid Glass backdrops (`glass` and `glass_dark`)

- **Context:** Windows 11's built-in Mica only blurs the desktop wallpaper and
  System Acrylic enforces a heavy matte tint with coarse grain that turns
  opaque when unfocused. Users want Apple Tahoe-style Liquid Glass materials:
  both an airy clear variant and a deeper smoked/obscure variant (like Tahoe's
  dark Clipboard / Golden Gate cards) that preserves effortless text contrast
  over bright, colourful wallpapers.
- **Decision:** Add `WINDOW_BACKDROP_GLASS` (`backdrop = "glass"`, aliased as
  `"liquid_glass"` / `"liquid-glass"`) and `WINDOW_BACKDROP_GLASS_DARK`
  (`backdrop = "glass_dark"`, aliased as `"glass_alt"`, `"glass_obscure"`, etc.).
  On Windows, `window.c` enables clear, grain-free live behind-window blur via
  `SetWindowCompositionAttribute` (`ACCENT_ENABLE_BLURBEHIND`), restoring SDL's
  empty `DwmEnableBlurBehindWindow` region when switching back to `panel` so
  per-pixel alpha survives mode changes. Over that live blur, `glass.c`
  synthesizes a cached low-resolution optical body texture (3-stop
  cubic-smoothstep vertical glass veil, screen-space convex circular-cap rim
  refraction and RGB chromatic dispersion sampled from a hexagonal-Kawase-filtered
  WIC desktop wallpaper buffer, adaptive luminance hotspot suppression in
  `glass_dark` so bright yellow/white wallpaper stripes never wash out glyphs,
  and inward exponential specular sheen) paired with a full-resolution
  4×4-supersampled corner seam atlas, dual-contour opposing-light specular rims
  with pointer-proximity highlights, and shared rounded glass capsules for tabs,
  search and toasts.
- **Consequences:** Live windows behind the terminal blur cleanly even when
  unfocused and remain visible in screenshots (no `WDA_EXCLUDEFROMCAPTURE`
  visibility loss). Screen-space rim refraction couples to the desktop
  wallpaper rather than arbitrary mid-stack windows, keeping frame cost near
  zero when cached and avoiding self-capture feedback loops. All optical math
  and software-rendered pixels are verified headlessly in `--selftest`.

### ADR-023: Native POSIX backends

- **Decision:** Preserve the ConPTY backend on Windows and use a native POSIX
  PTY backend on Linux and macOS. Command arrays remain argv arrays through
  `execve`; the child creates a controlling terminal and receives the configured
  directory and environment without shell interpolation.
- **Decision:** Link the bundled font bytes on Unix, resolve installed fonts
  with Fontconfig or CoreText, and use inotify or kqueue for configuration
  changes. Open URLs through the desktop API and deliver policy-approved
  notifications via D-Bus or UserNotifications.
- **Consequences:** POSIX PTYs forward Kitty APC sequences that ConPTY drops.
  Linux has no standard taskbar progress protocol; macOS notifications need
  an identified app bundle and OS permission. Unix builds compile pinned
  libghostty-vt source with Zig 0.17.1.

### ADR-024: Unsigned per-user zip distribution

- **Context:** termica needs to reach users without a build toolchain, and
  images on Windows need the ConPTY from NuGet beside the executable.
- **Decision:** The native Zig graph downloads `Microsoft.Windows.Console.ConPTY`
  at a pinned version and content hash (`-Dbundle-conpty=true`, the default),
  placing `conpty.dll` and `OpenConsole.exe` next to `termica.exe`. Installation
  stages binaries and `VERSION`/`ARCH` in `bin`, with `install.ps1`, README,
  LICENSE, third-party notices and upstream license texts at the prefix root.
  `scripts/package.ps1` builds with `-Drelease=true --prefix <stage>` (no `-dev`
  suffix), flattens `bin` into the release folder, and runs the full self test
  from that folder so the bundled ConPTY is proven
  to load, and writes a zip plus its SHA-256. `install.ps1` installs per
  user under `%LOCALAPPDATA%\Programs\termica` with HKCU-only changes (user
  PATH, Start menu shortcut, Settings > Apps entry) and no elevation. termica
  binaries are not Authenticode-signed; the Microsoft ConPTY binaries keep
  their own signatures.
- **Consequences:** Upgrades replace the install directory; settings in
  `%APPDATA%\termica` survive install and uninstall. Unsigned executables
  may meet SmartScreen prompts when the zip is downloaded; `install.ps1`
  clears the download mark on the files it installs. Bumping the ConPTY
  means changing its version and dependency hash together in `build.zig.zon`.

### ADR-025: Embedded Lua 5.4 configuration (`termica.lua`) and retained 2D render hooks

- **Context:** Users wanted WezTerm-style programmable configuration: splitting
  settings across `require()`d modules, defining dynamic keybinding callbacks,
  formatting tab titles, and adding custom 2D render logic without breaking
  input/frame responsiveness (~10–100 ms target, <16 ms frame budget) or
  forcing `statusbar.toml` and `top_bar.toml` to change.
- **Decision:**
  - Embed PUC-Rio Lua 5.4.7 statically (compiled on C99) and replace
    `termica.toml` with `termica.lua` using a nested schema
    (`config.font`, `config.window`, `config.terminal`, `config.colors`,
    `config.keys`) via `termica.config_builder()`. Keep `statusbar.toml` and
    `top_bar.toml` unchanged on `tomlc17`.
  - Allow full `io`/`os` standard libraries and `require()` module imports,
    automatically tracking loaded `.lua` paths for live reload.
  - Protect responsiveness with a custom 32 MiB `lua_Alloc` cap, generational
    GC with idle incremental steps, and `LUA_MASKCOUNT` instruction watchdogs
    (100 ms for config loads, 4 ms for hooks and key callbacks).
  - Run `render-background` and `render-overlay` through a retained 2D
    `DrawContext` (`fill_rect`, `stroke_rect`, `rounded_rect`, `line`, `text`,
    `image`, `request_redraw`) cached in C until relevant window/tab/focus/config
    state changes or an animation deadline expires—avoiding per-cell Lua calls.
  - Persist interactive hotkey adjustments (`opacity`, `backdrop`, `statusbar`,
    `top_bar`, `tab_bar`) to a separate `ui_overrides.toml` file with automatic
    reconciliation when `termica.lua` modifies those base keys.
  - Keep `WindowProxy`, `PaneProxy`, and `DrawContext` userdata guarded by an
    `alive` flag cleared immediately upon callback return, and keep reload
    requests deferred to the main loop so a callback never destroys its own VM.
  - Expose `termica.load_toml` / `termica.parse_toml` (backed by `tomlc17` with
    a `__gc` document guard so Lua memory-cap or watchdog `longjmp`s never leak
    C parser allocations), non-destructive `config.statusbar` / `config.top_bar`
    in-memory overlays, and up to 16 throttled `$custom.<name>` providers
    (`termica.statusbar.register` / `set` / `refresh`) whose cached C outputs
    render with zero Lua calls on the draw path.
- **Consequences:** Config files gain full Lua modularity, dynamic key actions,
  and low-overhead 2D chrome/overlay extensibility while zero-hook frames pay
  zero Lua cost. Pre-alpha `termica.toml` compatibility is intentionally
  dropped; `statusbar.toml` and `top_bar.toml` continue working unmodified.

### ADR-026: Memory ownership and copy elision

- **Context:** Termica crosses thread, library, and Lua VM boundaries. Fewer
  allocations or copies are useful only if ownership and invalidation remain
  explicit. An arena does not prevent out-of-bounds access or stale pointers.
- **Decision:**
  - Scope arenas to data with one release point. [POSIX PTY launch scratch](src/term/pty_posix.c)
    owns argument vectors, environment entries, and PATH candidates only for
    launch. [Lua draw lists](src/scripting/lua_render.c) own copied strings until the
    list is reset; reset the metadata, not the backing bytes, and initialize
    each entry before publishing it. Keep the [Lua allocator cap](src/scripting/lua_engine.c)
    for independently lived VM objects. Do not introduce a global allocator
    for objects with unrelated lifetimes.
  - Borrow only for synchronous consumption within the owner's validity
    window. [Kitty RGBA uploads](src/term/image.c) validate dimensions, pitch, and
    byte length before passing Ghostty-owned pixels to SDL. Cache the texture,
    not the pixels: terminal mutation invalidates the borrow. Keep conversion
    for other formats and keep owned copies across deferred or asynchronous
    boundaries unless the API explicitly transfers ownership.
  - [Windows PTY shutdown](src/term/pty.c) stops the writer and keeps the reader
    draining without publishing output while ConPTY closes. Cancel pending
    synchronous I/O as needed and confirm worker termination before closing
    its pipe handle or freeing its buffers and locks. A timeout is not a join.
    Check size arithmetic before growing a queue or expanding a reply.
- **Consequences:** Keep the PTY ring-to-parser copy unless profiling shows a
  material cost. Any replacement must reserve the borrowed bytes until parsing
  returns, without holding the ring lock while parsing, and preserve FIFO,
  backpressure, wakeups, and the per-pump work budget. Verify lifetime changes
  with [sanitizers](docs/building.md#development--verification) and targeted
  cases such as close under load, image replacement and animation, arena
  exhaustion and reuse, or ring wrap and split sequences. Measure the affected
  path against a matching baseline; do not infer idle memory or frame-time
  gains from allocation counts alone.

### ADR-027: Layout, saved sessions, and live multiplexing

- **Decision:** Use the split tree as the window's sole topology. A tab ID
  identifies a tab, not a shell; tab-targeted actions use its active pane.
  Selection, IME, search, and rendering belong to the client view. One-pane
  tabs retain the normal cached grid path and all panes share window budgets.
- **Persistence:** A named save is an explicit, atomic layout-and-CWD file.
  Restoring starts fresh shells and does not replay terminal output, persist
  commands, or restore a running process. Closing a normal window writes no
  session file automatically.
- **Daemon:** `mux start` is explicit. The daemon owns live PTYs and terminal
  replies, and clients decode binary Ghostty checkpoints before ordered live
  output. The controlling client sends input and resize; observers are
  promoted on detach. The daemon remains alive after a window closes. Queued
  frames own their bytes; a slow client is disconnected rather than skipping
  output and corrupting its terminal replica. This transport is same-user and
  local-only, independent of the opt-in CLI/MCP control endpoint.

For commands and Lua key bindings, see [Multiplexer](docs/multiplexer.md).

### ADR-028: Clay-Backed Declarative Panel Layout & Async Filesystem Worker

- **Context:** Split panes and chrome bars already have a dedicated grid and bar layout ([`layout.c`](src/mux/layout.c), [`chrome.c`](src/ui/chrome.c)), while Lua scripts needed rich composable UI sidebars, drawers, and floating panels without bloating the core terminal path or coupling scripting directly to Clay internals.
- **Decision:**
  - Isolate [`clay.h`](build-support/core.zig) (v0.14) to a C99 wrapper translation unit ([`clay_impl.c`](src/ui/clay_impl.c)) and three internal C23 files ([`ui_layout.c`](src/ui/ui_layout.c), [`ui_render.c`](src/ui/ui_render.c), [`ui_internal.h`](src/ui/ui_internal.h)). Public Termica headers (`app.h`, `ui_layout.h`, `lua_engine.h`, `lua_ui.h`) never include `clay.h`.
  - Use a **two-stage layout**: Clay resolves outer docked panels and computes the central `"terminal-viewport"` rectangle (excluding floating overlays), then `fit_grid` runs `layout_compute_ex` inside that viewport. Unsplit tabs use flat geometry; split tabs reserve card gutters and padding when `window.pane_cards` is enabled (the default). Resize PTYs only when their grid dimensions change; sash drags throttle refits to 16 ms.
  - Keep a **zero-panel fast path** (`clay_arena_bytes == 0`, O(1) bypass) so users without registered panels pay zero Clay memory or layout cost, and cache unchanged Clay command arrays across terminal typing frames (`layout_skips`).
  - Run Lua `on_build` inside `UiBuilder` with the 4 ms hook watchdog, unwinding Clay's open-element depth deterministically on any runtime error or timeout so a faulty script only disables its own panel.
  - Execute async directory scans (`termica.fs.list_dir_async`) on a bounded background thread ([`fs_worker.c`](src/platform/fs_worker.c); `FS_QUEUE_CAP = 16`, `FS_MAX_ENTRIES = 512`) signaled via `APP_EVENT_FS`, joined deterministically via `SDL_WaitThread` on shutdown (ADR-026).
- **Consequences:** Workspace folder trees and custom Lua panels (such as [`examples/modules/folder_tree.lua`](examples/modules/folder_tree.lua)) synchronize with the active split pane's CWD (`pane-focus-changed`, `pane-cwd-changed`) without blocking rendering or VT parsing.

### ADR-029: Agent approvals are decided only in the window

- **Context:** Agents run inside termica panes and can reach it through IPC and MCP. IPC `send_text` and `new_tab` run model output with no check, and harnesses that ask for approval do it in their own TUI, where termica can only show that something is waiting.
- **Decision:** Agent-proposed commands go through one approval queue (IP-306). A request's origin is the pane whose job holds the requesting process, never a value the request claims. Only user input in the window decides; no IPC, MCP or Lua call approves (automation IPC, opt-in for tests, excepted). Errors never approve. Decisions and outcomes go to a bounded, masked run ledger in the config folder.
- **Consequences:** Approval is on by default, so agents using `send_text` with `submit` wait for the user unless the user's own config turns it off; saved allow rules come only from trusted project files. Harnesses gain approval only through an adapter; until then their waits are listed, not answered. The ledger holds masked commands on disk and can be turned off.

### ADR-030: Screen readers read a text model, not the renderer

- **Context:** termica draws every glyph itself, so Windows has nothing to read. Screen readers on Windows 11 read UI Automation, and a terminal changes many times a second, mostly in ways a listener does not want spoken (typed echo, redrawn prompts, progress bars).
- **Decision:** The window answers `WM_GETOBJECT` with one UI Automation document whose text pattern is a snapshot of the active pane's visible screen, its caret and its copy-mode selection (IP-301). The main thread rebuilds the snapshot at most every 120 ms, and only after a client asked for the window. Providers read the published snapshot under a lock, so they never touch app state from UIA threads. What is spoken is decided in termica: a diff of the screen announces new lines (not the row being typed on, not full-screen programs), toasts and overlay focus are notifications. High contrast and reduced motion are effective settings derived from Windows unless the user forces them, applied after UI overrides like any other setting.
- **Consequences:** Readers get the screen, caret and new output without a per-cell tree, at no cost when none runs. Bounding rectangles, text attributes and non-active panes are not exposed yet. Announcement heuristics (the 12-line summary, the typing window) are termica's and need testing with real readers; the manual matrix in `docs/accessibility.md` records it.

### ADR-031: Updates are explicit, signed, and swapped file by file

- **Context:** termica ships as a per-user zip (ADR-024) without Authenticode signing. An updater is a remote code path into the user's account, and a running termica holds its own executable and DLLs open.
- **Decision:** `termica update` runs only when the user types it (IP-305); nothing polls. A release's `SHA256SUMS` is signed with an ECDSA P-256 key whose public half is compiled in; termica verifies it with Windows CNG before trusting any hash, then verifies the zip against it. The new version is staged beside the install folder and moved in entry by entry, the replaced entries kept in `<install>.previous`; renaming works on running files, and every failed move is undone. Rollback swaps the two sets.
- **Consequences:** No background network traffic and no installer service. A stolen signing key can push code until the next release rotates the compiled key, so the key stays offline and in one repository secret. Builds without a key cannot update themselves. Open windows keep the old version until restarted.

### ADR-032: Plugins are sandboxed by capability, pinned by hash, and rebuilt with the config

- **Context:** `termica.lua` is the user's own code and keeps full Lua (`io`, `os`, processes). Plugins are other people's code (IP-303). The threats are a plugin reading or changing files, running programs, typing into terminals or reading their contents, taking the clipboard, or changing after the user reviewed it.
- **Decision:** A plugin declares capabilities in `plugin.toml` (`terminal_read`, `terminal_write`, `process`, `clipboard`, `notifications`, `filesystem` roots, `network` hosts). `termica plugin install` copies it under `<config>/plugins/` and records a SHA-256 of all its files and the user's grants in `plugins.lock`. At load termica runs a plugin only if its files still match and every capability it asks for is granted. Each plugin runs in its own `_ENV`: safe standard libraries, file access only under granted roots (its own folder read-only), text-only `load`, its own `require`, and a `termica` facade; window and pane objects are wrapped so every method checks its capability. Refusals are errors that name the capability. Plugins share event hooks through a dispatcher that isolates their errors from the config's handler, and every lock change reloads the whole VM, so unload leaves nothing behind.
- **Consequences:** No prompt-free path from download to execution, and an edited plugin stops running until reviewed. The sandbox is a Lua boundary, not a process one: `process` is equivalent to full trust, plugins share the VM's memory cap and time budget, and the hash is checked before the files are read (a local attacker who can race that already has the user's account). `network` grants nothing until termica has a Lua network API. Plugins cannot change settings or render hooks, which keeps config and plugin clearly apart but limits what a plugin can customise.

### ADR-033: Remote mux rides the user's SSH, through a local relay

- **Context:** IP-304 needs mux attach to another machine. A termica network listener would need its own authentication, encryption and firewall story; users already trust and configure OpenSSH.
- **Decision:** `termica mux attach --ssh HOST` runs the user's `ssh` in batch mode with a fixed remote command, `termica mux proxy SESSION`, which bridges stdio to that user's local mux pipe. On the near side a hidden `termica mux relay` turns the SSH stream into a current-user-only local mux pipe for exactly one connection, and the window attaches to it as to any local session. Host, session and remote path are validated before they reach ssh.
- **Consequences:** No new listener, credentials or crypto in termica; SSH config, keys, agents and known hosts apply as they are. Password prompts are not supported (BatchMode). The remote user's own sessions are the reach of a connection, so a remote account compromise exposes its sessions as an SSH login would. The mux protocol must stay compatible across the two machines' termica builds.

### ADR-034: A serial line is a Pty without a process

- **Context:** Serial consoles need the terminal, scrollback, recording and pane handling that shells have, over a device instead of a program. The options were an external program in a normal pty (plink and similar), a separate session type, or a second backend for the existing transport.
- **Decision:** `serial.c` holds settings, listing and device calls for both platforms; `pty_open_serial` runs the existing receive ring, write queue and reader/writer threads on the device. On Windows that handle is overlapped, because reads and writes on a synchronous serial handle wait for each other, and both threads wait on a stop event so closing never depends on the device. A line has no exit code: `pty_disconnected` reports a lost device, and the session closes the handle but keeps the pane. Local echo enters through the receive ring, so only the main thread writes to the terminal. The user interface is a Lua module over `termica.serial`; the core has no serial menus or settings of its own.
- **Consequences:** Everything that works on a pane works on a serial console. Plugins, IPC and MCP cannot open or configure a port, but text sent to an open serial pane reaches the device under the same rules as any pane (approval for `send_text`, `terminal_write` for plugins). Opening is synchronous, so a slow driver (Bluetooth) blocks the window. The mux server does not host serial lines, and session restore does not reopen them.
