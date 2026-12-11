# Clay Layout Engine, Split Orchestration & Lua Panels Integration Plan

**Target branch:** `feat/clay-layout-panels`  
**Base baseline:** `DESIGN.md` (ADR-001 – ADR-027), Zig `0.17.1` (`build.zig` / `build.zig.zon`), C23 project source + isolated third-party C99/C17 dependencies.

---

## 1. Goals, Scope, and Non-Goals

### Goals
1. **Integrate [`nicbarker/clay`](https://github.com/nicbarker/clay)** as a zero-allocation-per-frame C99 flexbox/box layout solver compiled cleanly into Termica via `build.zig.zon` and an isolated C99 translation unit (`src/ui/clay_impl.c`).
2. **Lua-controlled native Termica panels (docked & floating):** Allow Lua modules and `termica.lua` to declare UI trees (`row`, `col`, `panel`, `scroll`, `text`, `button`, `divider`, `image`, `floating`) rendered natively with Termica's SDL3 renderer, `Glyphs` text engine, and Liquid Glass (`glass_draw_capsule`) / theme styling.
3. **Coordinated split-pane + TUI workspace layouts:** Project docked Lua panels and split-pane terminal viewports into a unified Clay layout pass without replacing `Layout` (`Workspace` → `Tab` → `SplitNode` → `Pane` in `src/mux/layout.h`) or breaking `mux_server` / `session_store.c`. Provide declarative Lua helpers for multi-pane TUI + panel workspace arrangements.
4. **CWD-synchronized folder tree module (`examples/modules/folder_tree.lua`):** Provide a production-quality reference Lua module that renders a docked interactive file/folder tree synchronized automatically with the active split pane's working directory (`term_pwd`), using a bounded asynchronous directory worker so large or slow directories never block the UI thread.
5. **Zero measurable performance or idle-memory regression:** Preserve `docs/perf.md` throughput/frame intervals and `docs/memory-optimization.md` idle footprint, with a strict zero-overhead fast path when no Lua panels are active.

### Non-Goals
- **No replacement of `libghostty-vt` (ADR-001):** Clay lays out Termica chrome, docked/floating panels, and terminal viewport bounds — never ANSI cells, scrollback reflow, or escape sequences.
- **No rendering inside arbitrary TUI programs:** A TUI (e.g., `hx`, `nvim`, `yazi`, `btop`) still draws into its own PTY `columns × rows` grid; Clay + Lua orchestrates the surrounding workspace (companion TUI panes + native Termica panels + bidirectional hooks via `user-var-changed` / `ipc`).
- **No process PEB/OS handle inspection for shell CWD (ADR-015):** Active-pane CWD continues to come from shell integration (`OSC 7` / `OSC 9;9` via `term_pwd()`).
- **No Clay state in headless `mux` daemon (ADR-027):** Saved sessions and `mux_server` remain pure terminal split topologies; UI panels stay client-side view state.

---

## 2. Compliance Matrix with `DESIGN.md`

Every requirement below maps directly to existing Architecture Decision Records in `DESIGN.md`, `docs/memory-optimization.md`, `docs/perf.md`, and `docs/scripting.md`:

| Reference | Existing Invariant / Decision | Plan Compliance Mechanism |
|---|---|---|
| **ADR-001** Boundary rule | `libghostty-vt` owns VT semantics; callbacks never mutate terminal state. | Panel events (`pane-focus-changed`, `pane-cwd-changed`) and Clay layout execute on the main loop after `term_write` returns. |
| **ADR-002** C23 + isolated C99/C17 deps | Project files compile as strict C23 (`-Wall -Wextra -pedantic`); third-party C libs stay on their own C standards. | Compile `clay.h` in an isolated C99 unit `src/ui/clay_impl.c` (`#define CLAY_IMPLEMENTATION`). Keep `ui_layout`, `ui_render`, `lua_ui`, and `fs_worker` strict C23 with zero warnings. Add Clay's zlib/libpng license to `THIRD_PARTY_NOTICES.md`. |
| **ADR-003** Zig `0.17.1` & `build.zig.zon` | Reproducible dependency graph across Windows, Linux, macOS, and `-Dsanitize=true`. | Pin `clay` archive URL + verified hash in `build.zig.zon`. Support Windows/POSIX targets and ASan/UBSan test builds. |
| **ADR-007 & ADR-026** Threading & memory ownership | Main-thread-only terminal/SDL mutation; explicit ownership & copy elision; workers joined before freeing locks/buffers. | All Clay calls and SDL draws run strictly on the main thread. Lazy Clay arena (0 bytes idle when unused). Fixed `UiStringArena` resets metadata without zeroing bytes. Async `fs_worker` stops, drains, and **joins** (`WaitForSingleObject` / `pthread_join`) before destroying buffers or reload. |
| **ADR-008 & ADR-009** Input routing | `Ctrl+Shift` scancode bindings belong to Termica; `Alt+*` belongs to shell; `Shift` overrides mouse tracking for selection. | Strict routing order: IME → `Ctrl+Shift` global app bindings → floating Clay modals/focused Clay text input → title buttons → Clay pointer hit-test (floating → docked → dock sash) → split dividers → terminal pane (`Shift` selection preserved). |
| **ADR-013 & ADR-022** Chrome, 18pt squircles & Liquid Glass | Antialiased squircle window silhouette, rounded chrome capsules, cached backdrop separation. | Clay containers render behind/below search & toasts (`chrome_padding` / `chrome_corner_radius` respected). Panels use `glass_draw_capsule` in `glass`/`glass_dark` modes or rounded theme surfaces in Mica/Acrylic/Panel modes. |
| **ADR-015** Shell-integrated CWD & bounded workers | CWD from OSC 7 / OSC 9;9 (`term_pwd`); git worker deadline-bounded & throttled. | `folder_tree.lua` synchronizes strictly from `pane:get_cwd()` + debounced `pane-cwd-changed` / `pane-focus-changed`. Directory scanning runs in bounded `fs_worker` with request cancellation tokens and entry caps (`512`). |
| **ADR-016** Verification policy | Evidence = `--selftest`, `HWND` messages, visible pixel deltas, explicit manual checklist. | Full headless `--selftest` coverage (Clay projection, retained cache dirty checks, pointer hit-tests, Lua budgets, async worker teardown under ASan/UBSan) + documented manual test pass. |
| **ADR-018 & `memory-optimization.md`** Retained row & glyph caches | Avoid redundant 8 MiB glyph tables and avoid invalidating terminal `RenderCache` unnecessarily. | Clay text reuses existing `app->statusbar_glyphs` (compact 256×256 atlas + 4,096 direct slots) or `app->glyphs`. Terminal `RenderCache` only invalidates when a pane's snapped `(columns, rows)` or `(grid_left, grid_top)` actually changes. |
| **ADR-025** Lua 5.4 budgets & transactional reload | 32 MiB `lua_Alloc` cap, generational GC, 100 ms load / 4 ms hook watchdogs, `alive`-guarded userdata, transactional reload. | Clay Lua panel builders run inside the existing 4 ms `LUA_HOOK_BUDGET_NS` watchdog with `alive`-guarded `UiBuilder` / `UiPanelProxy` proxies. Bad edits keep the prior VM + panels intact and show an error toast. |
| **ADR-027** Sole split topology & mux | `SplitNode` tree owns pane hierarchy, saved sessions, and mux sync. | `Layout` remains sole split-tree truth. Two-stage layout projection gives Clay outer docks + `"terminal-viewport"` box (`GROW`), then `layout_compute` subdivides that viewport for `Pane`s. |

---

## 3. Architecture & Data Flow

### High-Level Pipeline

```mermaid
flowchart TB
    subgraph Lua["Lua VM (4 ms hook budget, 32 MiB cap)"]
        cfg["termica.lua / folder_tree.lua"]
        lui["lua_ui.c: panel builders & event dispatch"]
    end

    subgraph Core["Main Thread Layout & State"]
        ev["main.c: events & focus/CWD edge detect"]
        uil["ui_layout.c: lazy Clay arena + retained cmds"]
        clay["clay_impl.c: C99 Clay solver"]
        split["layout.c: SplitNode -> Pane grid snap"]
        fsw["fs_worker.c: bounded async readdir worker"]
    end

    subgraph Gpu["SDL3 Renderer Frame Order"]
        bg["1. Glass / Panel / Lua background"]
        tb["2. Title bar / tab strip"]
        grid["3. Split panes + dividers (RenderCache)"]
        ui["4. UiRender: docked & floating Clay panels"]
        ov["5. Status bars + Lua overlay + Search + Toasts"]
    end

    cfg --> lui --> uil --> clay
    clay -->|"terminal-viewport box"| split -->|"PTY resize only if cols/rows changed"| ev
    ev -->|"pane-focus-changed / pane-cwd-changed"| lui
    lui -->|"list_dir_async"| fsw
    fsw -->|"APP_EVENT_FS wake"| ev
    uil -->|"Clay_RenderCommandArray (cached)"| ui
    bg --> tb --> grid --> ui --> ov
```

### Two-Stage Layout Projection (Splits + Docks Without Topology Conflicts)

Keeping `Layout` (`src/mux/layout.h`) and Clay decoupled by a single shared viewport contract prevents duplicating tree state between GUI and `mux`:

1. **Stage 1 (Clay Outer Window Solve — `ui_layout_solve`):**
   - Inputs: client `(pixel_width, pixel_height)`, `chrome_top(app)`, `chrome_statusbar_bottom_height(app)`, `chrome_padding(app)`, and registered Lua docked/floating panels.
   - Root Clay container fills the safe client interior between top chrome (`chrome_top`) and bottom status bar.
   - Inside root:
     - Optional **top/bottom docked Lua panels** wrap a middle horizontal row.
     - Inside the middle row: **left docked panels** (`width = fixed/clamped`, plus optional 4 px interactive drag-resize sash) → **central `"terminal-viewport"`** (`CLAY_SIZING_GROW(min_w, max_w)`) → **right docked panels** (`width = fixed/clamped`).
     - Optional **floating Clay panels** (`CLAY_FLOATING`) anchor relative to root or viewport (command palettes, previews, popovers) without shrinking the terminal viewport.
   - If multiple split panes are visible, `ui_layout` optionally wraps `"terminal-viewport"` with subtle per-pane header pills/badges overlaid strictly inside each `Pane`'s reserved padding (zero cell loss) or rendered from `"terminal-viewport"` coordinates.
2. **Stage 2 (Split Tree Grid Snap — `fit_grid`):**
   - Read `Clay_GetElementData(CLAY_ID("terminal-viewport"))`.
   - Pass `(vp.x, vp.y, vp.width, vp.height)` instead of the full raw client area into `layout_compute` (`src/app/main.c:82`).
   - Snap each `Pane` to `(columns, rows)` in whole `cell_width × cell_height` multiples.
   - **Coalesced PTY Resize Rule:** Only call `session_resize()` / `mux_client_send_resize()` when a pane's integer `columns` or `rows` actually changes (not during sub-cell pixel drags, hover updates, or floating panel toggles).

---

## 4. New & Updated C Modules

| Module | Standard | Responsibility | Lifecycle & Caps |
|---|---|---|---|
| `src/ui/clay_impl.c` | **C99** | Compiles `#define CLAY_IMPLEMENTATION` and exports Clay symbols with `-Wno-unused-*` scoped to vendor header only. | Stateless vendor wrapper; linked into `termica` and test targets. |
| `src/ui/ui_layout.{h,c}` | **C23** | Owns lazy `Clay_Arena`, fixed `UiStringArena` (`32 KiB`), retained `Clay_RenderCommandArray` cache, `Glyphs` `MeasureText` callback, viewport rect, and scroll/hover/drag-sash state. | Allocated on first visible panel; freed on `APP_QUIT` or `RENDER_DEVICE_RESET` rebuild cleanly. |
| `src/ui/ui_render.{h,c}` | **C23** | Executes `Clay_RenderCommandArray` via SDL3 (`FillRect`, `glass_draw_capsule` / rounded theme rects, borders, `Glyphs` text runs, cached icons, `SDL_SetRenderClipRect` scissor stack). | Reuses `statusbar_glyphs` + `chrome_load_image_texture` LRU cache (no unbounded GPU textures). |
| `src/scripting/lua_ui.{h,c}` | **C23** | Registers `termica.panel.*`, `termica.workspace.*`, `UiBuilder`, and `UiPanelProxy`; builds Clay element descriptors under 4 ms watchdog; emits `pane-focus-changed` & `pane-cwd-changed`. | Cap: `UI_MAX_PANELS = 16`, `UI_MAX_ELEMENTS = 1024`, `UI_MAX_HANDLERS = 256` per build; transactional reload clears/replaces state atomically. |
| `src/platform/fs_worker.{h,c}` | **C23** | Bounded single worker thread for `termica.fs.list_dir_async` (Win32 `FindFirstFileExW` / POSIX `opendir`/`readdir` + `lstat`) returning sorted metadata arrays via `APP_EVENT_FS`. | Queue cap `16`; `max_entries` clamped `1..512`; request IDs cancel stale scans; joined deterministically before shutdown/reload. |

### Exact Integration Points in Existing Files
- `build.zig` & `build.zig.zon`: Pin `clay` dependency and add `clay_impl.c` (C99) + `ui_layout.c`, `ui_render.c`, `lua_ui.c`, `fs_worker.c` (C23).
- `src/app/app.h`: Add `APP_EVENT_FS = 11` (and optional pointer fields `UiLayoutState *ui_layout; FsWorker *fs_worker;` initialized lazily as `NULL`).
- `src/app/main.c`:
  - `fit_grid()`: feed `"terminal-viewport"` bounds into `layout_compute` when docked panels are visible; otherwise identical fast path (`padding, top, width, height`).
  - `dispatch_event()` / main loop: handle `APP_EVENT_FS`, detect edge-triggered changes on active `pane->id` (`pane-focus-changed`) and active `term_pwd(term)` (`pane-cwd-changed`) **outside** VT parsing callbacks.
- `src/ui/render.c`: Call `ui_render_draw(&app->ui_layout, app, pixel_width, pixel_height)` after `draw_grid` / `draw_dividers` and before `chrome_draw_statusbar` / `chrome_draw_search` / `toast_render`.
- `src/app/input.c`: Route mouse motion/down/up/wheel and keyboard focus through `ui_layout` / `lua_ui` ahead of split divider drag and PTY input; keep `Shift` terminal gestures and `Ctrl+Shift` global app hotkeys inviolate.

---

## 5. Lua API Design (Panels, TUI Workspace Layouts & CWD Sync)

### Panel & Declarative UI Builder (`termica.panel`)

```lua
termica.panel.register("folder_tree", {
  slot = "left",              -- "left" | "right" | "top" | "bottom" | "floating"
  width = 260,                -- logical px (scaled by ctx.scale), clamped [140..640]
  min_width = 160,
  max_width = 520,
  resizable = true,           -- enables drag sash between dock and terminal-viewport
  visible = false,
  glass = true,               -- uses glass_draw_capsule when window glass backdrop is active
  focusable = true,           -- allows optional keyboard navigation when focused
  z_index = 10,               -- floating z-order

  on_build = function(ui, state)
    ui:col({ sizing = { width = "grow", height = "grow" }, padding = 8, gap = 4 }, function()
      ui:row({ padding = { x = 6, y = 4 }, gap = 6 }, function()
        ui:text(state.root_label, { bold = true, color = state.accent })
        ui:spacer()
        ui:button("btn_refresh", { label = "󰑐", on_click = state.refresh })
      end)
      ui:divider({ thickness = 1, color = state.border })
      ui:scroll("tree_scroll", { vertical = true, sizing = { width = "grow", height = "grow" } }, function()
        for _, entry in ipairs(state.rows) do
          ui:button("row:" .. entry.id, {
            padding = { x = 6 + entry.depth * 14, y = 3 },
            radius = 6,
            bg = entry.active and state.hover_bg or nil,
            on_click = function() state.activate(entry) end,
            on_double_click = function() state.open(entry) end,
          }, function()
            ui:text(entry.icon .. " " .. entry.name, { color = entry.color })
          end)
        end
      end)
    end)
  end,
})
```

### Active-Split Focus & CWD Hooks

- `termica.on("pane-focus-changed", function(window, pane) ... end)` — Fired when active split pane changes (mouse click, focus-follows-mouse, directional focus, tab switch, or pane split/close).
- `termica.on("pane-cwd-changed", function(window, pane, cwd) ... end)` — Fired (50 ms coalesced) when the active pane's reported `term_pwd` (`OSC 7` / `OSC 9;9`) changes, or when newly focused pane has a different CWD than the last observed path.

### Declarative TUI + Split Workspace Orchestration (`termica.workspace`)

For workflows combining TUI applications (`yazi`, `hx`/`nvim`, `lazygit`) with docked Clay/Lua panels:

```lua
-- Bindable action or command macro to materialize a coordinated TUI + Panel workspace
termica.workspace.apply_layout({
  panels = {
    folder_tree = { visible = true, width = 260, slot = "left" },
  },
  panes = {
    split = "horizontal",
    ratio = 0.65,
    first = { cmd = { "hx", "." }, cwd = pane:get_cwd() },
    second = {
      split = "vertical",
      ratio = 0.70,
      first = { cwd = pane:get_cwd() },                 -- shell
      second = { cmd = { "lazygit" }, cwd = pane:get_cwd() },
    },
  },
})
```

- Spawns commands through `Layout` (`SplitNode`) without bypassing existing shell/environment/job-object ownership rules (ADR-005, ADR-006, ADR-027).
- Reuses `ui_layout` stage 1 to ensure docked panel widths coexist cleanly with split ratios.

---

## 6. Performance & Memory Guarantees

To ensure **zero performance regression** relative to `docs/perf.md` and `docs/memory-optimization.md`:

| Hot Path / Metric | Protection Mechanism | Verification Threshold |
|---|---|---|
| **Zero-panel idle memory & CPU** | `ui_layout->clay_arena` is `nullptr` until at least one panel is registered; `ui_layout_is_active(app)` is a single pointer/boolean check (`0 B` allocated, `0` Clay/Lua calls per frame). | 0 B increase in private bytes (Phase 0 baseline A/B) when no Lua panels are registered. |
| **PTY high-throughput streaming (`cat 100MiB`, `yes`)** | Clay layout and `lua_ui` `on_build` are **dirty-key cached** and never re-evaluated on `APP_EVENT_PTY` or `term_write`. Frame rendering replays the already-built `Clay_RenderCommandArray` in `< 0.1 ms`. | Maintain parity with baseline `docs/perf.md` `cat` / `yes` throughput within run-to-run noise. |
| **Scroll frame intervals (`PresentMon`)** | `Clay_RenderCommandArray` is retained across terminal scroll frames; `RenderCache` row textures remain valid unless dock width changes pane `(columns, rows)`. | `MsBetweenPresents` p95 and `MsGPUTime` p95 unchanged when idle panels are docked. |
| **Text measurement overhead** | Fixed-pitch glyphs use O(1) arithmetic (`utf8_codepoint_count * cell_width`, precomputed line break scan) in Clay's `MeasureText` callback — zero HarfBuzz shaping or SDL surface creation during layout passes. | `< 0.25 ms` total C layout time for a 512-element tree. |
| **Glyph cache memory (`memory-optimization.md`)** | Reuse `app->statusbar_glyphs` (already initialized, 4,096 direct slots + 256×256 atlas pages) instead of creating another 8 MiB direct glyph cache. | Zero new 8 MiB glyph arrays allocated. |
| **Arena & string ownership (ADR-026)** | Fixed `512 KiB` Clay arena + `32 KiB` `UiStringArena` cleared by resetting `used = 0` only (no per-frame `memset` / `malloc`). Lua strings are copied into `UiStringArena` during `on_build` so Clay never holds dangling Lua GC pointers. | Verified zero leaks/UAF with Zig `-Dsanitize=true` (ASan/UBSan). |
| **Dock drag / animation resize churn** | Snap `(columns, rows)` only inside `fit_grid`; coalesce PTY `ResizePseudoConsole` / `TIOCSWINSZ` only when `cols` or `rows` changes AND `>= 16 ms` elapsed since last resize during active sash dragging. | No `conhost` resize stalls while dragging a sidebar divider. |

---

## 7. Reference Lua Module: CWD-Synchronized Folder Tree (`examples/modules/folder_tree.lua`)

### Architecture & Synchronization Flow

```mermaid
sequenceDiagram
    participant Sh as Active Split Shell
    participant M as main.c / lua_ui.c
    participant FT as folder_tree.lua
    participant FS as fs_worker (bg thread)
    participant Clay as Clay UI / UiRender

    Sh->>M: OSC 7 / OSC 9;9 (or focus moves between splits)
    M->>FT: pane-focus-changed / pane-cwd-changed(window, pane, cwd)
    FT->>FT: normalize path, bump root_gen token
    alt directory cached and fresh (< TTL)
        FT->>Clay: mark folder_tree dirty (instant switch)
    else needs disk read
        FT->>FS: termica.fs.list_dir_async(cwd, opts, cb_with_gen)
        FS-->>M: APP_EVENT_FS completion
        M->>FT: invoke cb(entries, err)
        FT->>FT: discard if req_gen ~= root_gen, else merge & cache
        FT->>Clay: window:request_redraw() -> Clay layout & draw
    end
```

### Behavior & Features
1. **Per-split CWD tracking without flicker:**
   - Normalized `cwd` maps to a cached per-directory table (`entries`, `expanded_set`, `scroll_y`, `last_loaded_ms`), LRU-capped at 32 directories inside Lua memory.
   - Switching mouse/keyboard focus between two split panes in different folders restores each tree's expanded folders and scroll offset immediately from cache while issuing a quiet background refresh if stale (`> 2000 ms`).
2. **Race-free async directory loading (`termica.fs.list_dir_async`):**
   - Each scan increments a monotonic `req_gen` token. If the user rapidly hops across 3 splits, stale worker callbacks check `if token ~= state.root_gen then return end` and drop cleanly.
   - Directories with thousands of files are capped cleanly at `max_entries = 512` (showing a `"… truncated (512+ entries)"` row) so Lua never hits its 4 ms watchdog or 32 MiB memory ceiling.
3. **Interactive controls:**
   - **Toggle:** `Ctrl+Shift+E` (customizable via `opts.key`).
   - **Click folder row:** expands/collapses folder (lazy-loads children asynchronously on first expand).
   - **Click / double-click file row:** configurable handler (`"open_in_editor"` sends configured editor command e.g. `hx <quoted-path>\r` to active `pane:send_text`, `"insert_path"` inserts shell-escaped path, or `"custom"` callback `opts.on_open(window, pane, entry)`).
   - **Header actions:** `"cd"` icon syncs active pane (`cd '<dir>'`), `"↑"` moves tree view up one parent level (re-syncs on next CWD change), `"󰑐"` forces refresh.
   - **Optional keyboard mode:** Clicking empty tree header or pressing `opts.focus_key` focuses the panel (`Up`/`Down`/`j`/`k`, `Left`/`Right`/`h`/`l` collapse/expand, `Enter` open, `Esc` focus back to active terminal split).
4. **Nerd Font icons & Liquid Glass theming:**
   - Uses Symbols Nerd Font icons (`` / `` folders, extension map for `.lua`, `.c`, `.h`, `.zig`, `.md`, `.toml`, `.json`) rendered through `statusbar_glyphs`, pulling accent/foreground/border colors from `termica.color_presets` or user theme overrides, and rendering on `glass_draw_capsule` in Liquid Glass mode.

### User Config (`termica.lua`) Example

```lua
local termica = require("termica")
local config = termica.config_builder()

require("modules.folder_tree").setup(config, {
  key = "Ctrl+Shift+E",
  slot = "left",
  width = 260,
  visible = true,
  show_hidden = false,
  ignore = { ".git", "node_modules", ".zig-cache", "zig-out" },
  open_action = "insert_path", -- or "open_in_editor", or function(win, pane, entry) end
  editor = "hx",
})

return config
```

---

## 8. Phased Implementation Plan & Acceptance Gates

### Phase 0: Baseline & Dependency Pinning
1. Capture performance/memory baseline on `main` (5 alternating idle private-bytes runs at 100% & 250% scale, `tools/perf-workload.c` `cat`/`yes`, `--selftest`).
2. Add pinned `nicbarker/clay` archive + hash to `build.zig.zon`, create C99 `src/ui/clay_impl.c`, update `build.zig`, and append Clay's license to `THIRD_PARTY_NOTICES.md`.
3. Verify `zig build` cleanly compiles on Windows (`-Wall -Wextra -pedantic`, C99 vendor boundary cleanly isolated) and `--selftest` passes.

### Phase 1: Core Clay Integration (`ui_layout.{h,c}` + `ui_render.{h,c}`)
1. Implement lazy `Clay_Arena` + `UiStringArena`, `Glyphs` `MeasureText` callback, `"terminal-viewport"` extraction, dock sash resize state, and retained `Clay_RenderCommandArray`.
2. Wire `fit_grid()` in `src/app/main.c` and render pass in `src/ui/render.c` (with zero-panel fast path bypassing Clay completely when inactive).
3. **Self-test gate:** Add `ui_layout` tests to `--selftest` validating: zero allocation when inactive, left/right/top/bottom dock subtraction matching `"terminal-viewport"` bounds, `fit_grid` parity with existing geometry when no docks exist, and device-reset recreation.

### Phase 2: Lua UI Builder, Panel Proxies & Focus/CWD Events (`lua_ui.{h,c}`, `input.c`)
1. Expose `termica.panel.*`, declarative `UiBuilder`, `pane-focus-changed`, and `pane-cwd-changed` in Lua under 4 ms hook watchdog + `alive`-guarded userdata.
2. Wire pointer hit-testing (`Clay_PointerOver`, scroll wheel forwarding, click/double-click callback queue outside `Clay_BeginLayout`/`Clay_EndLayout`) and optional panel keyboard focus in `src/app/input.c`.
3. Verify transactional reload: broken `on_build` or `lua` syntax error leaves previous panels active and raises toast; closing/reloading cleanly tears down old panel handlers.
4. **Self-test gate:** `--selftest` + `-Dsanitize=true` (ASan/UBSan) tests covering watchdog timeout inside `on_build`, stashed `UiBuilder` error guard, pointer hit-testing vs `Shift`-selection override, and split focus CWD edge detection.

### Phase 3: Async Filesystem Worker (`fs_worker.{h,c}`) & `folder_tree.lua`
1. Implement `fs_worker` (Win32 `FindFirstFileExW` + POSIX `opendir`) with bounded queue, entry cap (`512`), cancellation IDs, and deterministic thread join on destroy/reload (ADR-026).
2. Expose `termica.fs.list_dir_async(path, opts, cb)` with symlink/error-safe normalization and non-ASCII UTF-8 path support (`WCHAR` <-> UTF-8 on Windows).
3. Implement `examples/modules/folder_tree.lua` and document APIs in `docs/scripting.md`.
4. **Self-test gate:** `--selftest` stress tests creating + cancelling rapid async directory requests, verifying non-ASCII directory entries, max-entry truncation, and clean shutdown under load without leaks/hangs.

### Phase 4: Declarative TUI Workspace Templates, Performance Gate & `DESIGN.md` ADR-028
1. Add `termica.workspace.apply_layout(...)` helpers for coordinated split + TUI + panel setups.
2. Re-run `docs/memory-optimization.md` Phase 0 idle checks (both zero-panel baseline parity and docked `folder_tree` overhead) and `docs/perf.md` throughput + scrolling workloads. Reject or optimize any hot path causing frame-time regression or steady-state memory growth.
3. Document the finalized architecture by appending **ADR-028: Clay layout orchestration, retained Lua panels, and async filesystem queries** to `DESIGN.md`.

### Manual Interactive Verification Checklist (per ADR-016)
- [ ] Toggle `folder_tree` (`Ctrl+Shift+E`) over `glass`, `glass_dark`, `acrylic`, `mica`, and `panel` backdrops; confirm 18pt squircle corners, Liquid Glass capsules, and zero unblurred corner bleed.
- [ ] Open left/right split panes in two different directories and move focus back and forth via mouse click and keyboard (`focus_direction`); confirm `folder_tree` follows the active split CWD cleanly without lagging typing or resetting `statusbar` / `top_bar` positions.
- [ ] Drag the docked panel resize divider smoothly across a live running TUI (`hx` / `btop`); confirm prompt/TUI reflows cleanly without `conhost` freezes or broken box-drawing glyphs.
- [ ] Trigger high-rate terminal output (`cat 100MiB` / fast compiler logs) while `folder_tree` is open; confirm smooth responsiveness and no dropped keystrokes.
- [ ] Edit `termica.lua` with an intentional syntax error while `folder_tree` is open; confirm toast appears and existing panel keeps running.
