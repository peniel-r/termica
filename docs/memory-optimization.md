# Idle memory optimization plan

Status: **in progress / updated**. Phase 1 (status bar direct cache shrink),
Phase 2 Status-bar atlas (256x256), and Phase 2 Row targets (1x cell height
for background layer) have been implemented.

## Goal and scope

Reduce private bytes in a fresh, visible Windows termica window with one idle
shell. Track renderer memory separately. Preserve rendering, input, shell
behavior, existing configuration, scrollback retention, and Kitty graphics.
Problems that appear only after substantial output belong to a separate
long-session investigation.

Start with a controlled baseline and one small glyph-cache change. Profile the
remaining footprint before choosing the next change. Do not set an absolute
MiB target or add up savings across different memory counters.

## Historical baseline

Windows 11 Enterprise 10.0.26200, Release `llvm-mingw` build, libghostty-vt
1.0.1. Samples were taken 6–10 seconds after launch with a child shell running.
`Get-Process` supplied process counters; `VirtualQueryEx` classified regions.
Configuration was isolated with a temporary `APPDATA` directory. These were
single-run observations, not controlled A/B comparisons.

| Configuration | Private bytes | Working set | Scope / renderer |
|---|---:|---:|---|
| termica, user config (GeistMono 17 pt, scale 2.5) | ~275–283 MiB | ~275 MiB | `renderer: direct3d11` |
| termica, forced software renderer | ~204 MiB | ~211 MiB | app process, `software` |
| termica, built-in font config | ~314 MiB | ~314 MiB | app process |
| WezTerm, `wezterm-gui.exe` | ~95 MiB | ~257 MiB | GUI process only |
| WezTerm, all `wezterm*` + `OpenConsole.exe` | ~102 MiB | ~302 MiB | reported session grouping |
| Windows Terminal | not installed | — | not measured |

The GeistMono run reported `cell: 25x56 px` at display scale 2.50.
Changing `scrollback_lines` to `0`, changing opacity/backdrop, and adding a
status bar config did not show an idle reduction in those runs. Stability in a
short idle sample does not establish how much each subsystem owns or rule out
longer-term growth.

## What the source establishes

| Contributor | Known size or behavior | Interpretation |
|---|---|---|
| Direct glyph caches | 8 MiB each on Windows x64 (4 styles × 65,536 entries × 32 bytes). Startup [opens both the grid and status-bar fonts](../src/app/main.c#L900), even without a status-bar config. | Requested heap allocation, not measured commit. |
| Glyph atlas | Up to eight 1024×1024 RGBA pages per instance, 4 MiB nominal per page, allocated [on demand](../src/ui/glyph.c#L129). | Count live pages; the maximum is not the idle cost. |
| Row cache | Two RGBA [targets per row](../src/ui/render.c#L698), each the client width and two cell heights. Nominal bytes = `16 × client_width × cell_height × cached_rows`. | Total texture payload, not the amount recoverable by trimming margins or the amount charged to process commit. |
| Fonts | [Optional faces open eagerly](../src/ui/glyph.c#L602). [Embedded font bytes](../src/app/embed.c#L34) are read from the EXE image, not copied into a termica heap buffer. | Measure parsed faces, font state, and raster caches separately. The built-in/GeistMono delta does not isolate them. |
| PTY and scrollback | [256 KiB output ring per Windows tab](../src/term/pty.c#L776). The [primary-screen line limit](../src/term/term.c#L419) accounts for history after output; termica sets no separate byte limit. | The ring is small; scrollback retention is not a fresh-idle target. |

The ~33 MiB committed private region is **unattributed**. In the pinned
Ghostty VT 1.0.1 source, the
[Kitty storage maps start empty](https://github.com/ghostty-org/ghostty/blob/vt-1.0.1/src/terminal/kitty/graphics_storage.zig#L149-L172),
and [`setLimit()`](https://github.com/ghostty-org/ghostty/blob/vt-1.0.1/src/terminal/kitty/graphics_storage.zig#L335-L364)
records the limit and can evict existing images; it does not allocate an arena
of that size. Keep termica's [32 MiB Kitty storage limit](../src/term/term.h#L62)
and its separate [64 MiB image texture-cache budget](../src/term/image.c#L17)
unchanged. Lowering the Kitty limit would change retention without addressing
the idle allocation.

## Phase 0 — Establish an attributable baseline

1. Use comparable Release binaries and the same isolated `APPDATA` contents,
   shell and prompt, current directory, fonts (including the status bar and
   fallbacks), and chrome settings. Use a visible, non-minimized window. Fix
   the physical client size and monitor scale; record pixel dimensions, grid
   rows and columns, and `SDL_GetRendererName()` for each run. Keep cold and
   warm startup samples separate.
2. Observe the first presented frame and the shell prompt, then sample at the
   same delay after both are ready. Keep the primary profile at 250% scale;
   use 100% as a second profile, not a pooled sample. Use matched D3D11 runs for
   before/after comparisons. Software is a separate diagnostic control, not a
   proxy for GPU-only memory or a proposed renderer change.
3. Run at least five alternating before/after launches per profile. First use
   unchanged builds to establish launch-to-launch variation. Keep individual
   samples and report the median and range of paired deltas. If a change's
   effect is within baseline variation, report it as inconclusive. Record the
   targeted counter and the acceptable performance change before interpreting
   results. Compare app-only to app-only; any session-total comparison must
   define the same process roles on both sides.
4. Time the startup phases (renderer creation, grid font open, status-bar font
   open, terminal/tab setup, first frame) in a diagnostic run. Record SDL
   texture counts and nominal bytes by owner. Use
   [WPR/WPA VirtualAlloc and heap stacks](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/memory-footprint-optimization-exercise-2)
   to attribute the ~33 MiB region and other large private allocations. Capture
   traces separately from the acceptance trials.

| Metric | Collect with | Use for |
|---|---|---|
| Private bytes | `Get-Process -Id <PID>`: `PrivateMemorySize64` | Primary fresh-idle acceptance metric. |
| Working set | `Get-Process -Id <PID>`: `WorkingSet64` | Resident footprint; includes shared pages. Do not infer private bytes from it. |
| Virtual regions | [`VirtualQueryEx`](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualqueryex) and allocation stacks | Distinguish reserve, commit, and mapping type. Region size alone does not establish ownership. |
| GPU memory | In-process [`IDXGIAdapter3::QueryVideoMemoryInfo`](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nf-dxgi1_4-idxgiadapter3-queryvideomemoryinfo) on the renderer's adapter; record local and non-local `CurrentUsage` separately | Validate GPU changes. Do not add these figures to private bytes or equate them with nominal texture sizes. |

## Phase 1 — Shrink the status-bar direct glyph cache

Use a 4,096-codepoint direct cache for the status bar and keep the grid at
65,536. The requested allocation falls by **7.5 MiB** on Windows x64;
the actual private-bytes delta is for Phase 0 measurements to determine.

- Use one per-instance limit for [allocation](../src/ui/glyph.c#L623),
  [lookup bounds and style stride](../src/ui/glyph.c#L367), and
  [device-reset clearing](../src/ui/glyph.c#L794). The free logic does not need
  to know the size. Pass the smaller limit in both
  [status-bar font open paths](../src/app/main.c#L428).
- Route codepoints outside the direct range to the existing hash cache.
  Coverage must not change: the default bar uses BMP private-use Nerd icons,
  and paths, branch names, and user literals can contain arbitrary Unicode.
- Test styled ASCII, BMP Nerd icons, non-ASCII path and branch text, and
  supplementary emoji before and after a device reset and status-bar reload.
  Apply the functional and performance gates below. Keep this patch separate
  from any atlas changes; if commit does not improve beyond baseline
  variation, record only the allocation reduction, not an idle memory win.

## Phase 2 — Pick one experiment based on the profile

Rank candidates by attributed cost in the target metric, then by regression
risk. Change one variable at a time. Stop if the remaining candidates are not
large enough to justify the change.

### Status-bar atlas: if live pages are material

Try a smaller status-bar page using the existing
[`atlas_size`](../src/ui/glyph.h#L138) and keep the renderer size clamp. A single
1024×1024 page replaced by a single 256×256 page saves **3.75 MiB nominal**;
if there is no page, there is nothing to save. Choose the size and page count
from usage rather than prescribing a two-page cap. Measure page occupancy,
evictions, and transient uploads after warm-up with long Unicode paths, git
symbols, and large, high-DPI fonts. Check that oversized glyphs still render
and that smaller pages do not cause repeated rasterization or frame-time
regressions. Do not use the absence of logs as evidence: the transient draw
path does not log.

### Font faces: if the trace shows unused eager face state dominates

Defer the measured group first rather than changing all font startup at once.
Preserve [fallback order](../src/ui/glyph.c#L284), even when a higher-priority face
is unopened and a lower-priority one is ready. Own deferred path and face-index
data across reload and scale changes; remember failed opens rather than retrying
on every glyph miss. If deferring styles, resolve faces before selecting a
style cache slot or [deciding ligature-run eligibility](../src/ui/glyph.c#L1080).
Measure startup and the first frame that needs a style or fallback. Verify
face selection and rendering with overlapping fallbacks, synthesized styles,
ligatures, CJK, and emoji.

### Row targets: if they materially affect GPU usage

Estimate savings from actual dimensions before editing. At a 1920×1080 client,
25×56 cells and 30 px side padding leave 70 px outside the grid. Width trimming
saves **at most 1.15 MiB nominal** in that case, before allowances for ink
overhang and with fewer cached rows once chrome is accounted for. The roughly
30 MiB figure is the total payload, not the width-trimming opportunity.

Evaluate reducing only the [background target](../src/ui/render.c#L202) to one
cell height before cropping both layers. The text target deliberately holds
ink that can overlap the next row. Preserve Kitty layer ordering, text and
decoration overhang, underline phase, and the direct-render fallback. Check
resize, scrolling, selection, cursor rendering, wide cells at both edges,
and images below and above text. Compare GPU usage at the same client sizes.

## Acceptance for each retained change

- Repeat the matching Phase 0 trials. Keep a change for an idle-memory benefit
  only if the targeted counter improves beyond baseline variation; report
  private bytes and GPU usage separately. Do not count unmeasured savings.
- Run `termica.exe --selftest` and exercise the changed surface at 100% and
  250% display scale. Compare matched frames for text, styles, ligatures,
  wide CJK, emoji, Nerd icons, and Kitty compositing where affected. Cover font,
  config, and status-bar reload and renderer reset for cache changes; cover
  rounded, square, compact, and native decoration for geometry changes.
- Repeat the [scrolling workload](perf.md#scrolling-frame-time) with matching
  geometry, input cadence, and content. Capture CPU time separately from
  PresentMon present intervals and GPU time. Compare p95 intervals, GPU time,
  and visible stalls against baseline variation. For deferred work, include the
  first frame that triggers it, not just warmed steady-state samples.

## Separate investigation — Long-session scrollback

The current 10,000-line default already limits history in page-sized
increments. Termica removes Ghostty's byte limit so users can request larger
histories. A byte cap would bound logical page allocation, not process commit,
and could drop history before the configured line count. Keep the current
policy unless a representative long-output workload shows a problem worth the
retention tradeoff. Do not count this as an idle saving.

If a cap is justified, size it using typical and wide/styled workloads. Test
with a small cap that binds before the line limit, inspect the oldest retained
row and search results after trimming, and cover new tabs and live reload.
Compare retained rows and process memory separately. Treat `scrollback_lines = 0`
as a line-limit case: Ghostty retains history in whole pages and
[zero bytes is the explicit no-history mode](https://github.com/ghostty-org/ghostty/blob/vt-1.0.1/src/terminal/Terminal.zig#L523-L549).
Document any retention change in [`tools/generate-reference.py`](../tools/generate-reference.py#L92)
and regenerate the configuration reference.
