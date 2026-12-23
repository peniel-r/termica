# termica improvements plan

| Field | Value |
|---|---|
| Plan version | **1.4** |
| Status | **Active** |
| Date | 2026-12-21 |
| Baseline | `0.3.1-dev` |
| Scope | `v0.3.x` through `v1.0` |
| Platform focus | **Windows 11** (see [section 2.1](#21-platform-scope)) |
| Owner | Termica maintainers |
| Related | [PLAN.md](../PLAN.md), [DESIGN.md](../DESIGN.md), [configuration](configuration.md), [scripting](scripting.md), [troubleshooting](troubleshooting.md) |

This plan turns the feature review into an ordered, testable roadmap. It does
not replace [PLAN.md](../PLAN.md); it is the concrete improvement layer on top
of that roadmap. Version numbers in this document are product milestones, not
promises of a date.

## Plan revisions

| Plan version | Date | Change |
|---|---|---|
| 1.0 | 2026-12-12 | Initial improvements plan: priorities, `v0.3.x` through `v1.0`, feature specs, gates, and risks. |
| 1.1 | 2026-12-12 | Windows 11 becomes the only gated platform; Windows 10, Linux and macOS gates are deferred. Adds item status (IP-001–IP-003 done), documents the integration branch, merges duplicate items (IP-005/IP-202, IP-008/IP-205), adds missing dependencies, allows additive config keys in `v0.3.x`, requires a spec before P1 work starts, and notes the perf baseline and reference machine. |
| 1.2 | 2026-12-14 | Adds the IP-306 spec and its decisions (approvals on by default, allow rules in `.termica.toml`, ledger on disk, adapters for seven harnesses, `Ctrl+Shift+J`); IP-306 now depends on IP-201 and is effort L. |
| 1.3 | 2026-12-15 | Adds specs and decisions for IP-301, IP-302, IP-303, IP-304, IP-305 and IP-307 and records their status. |
| 1.4 | 2026-12-21 | `feat/app-improvements` is fast-forwarded into `main` and deleted; item branches now start from and merge into `main`, and releases are a `release: <version>` commit on `main` (section 12). |
| 1.5 | 2026-12-22 | Records `v0.7` (IP-401 to IP-404), built from requests outside the original plan. `v1.0` scope and order do not change. |

Plan versions use `major.minor`: a **major** revision changes milestone scope
or ordering; a **minor** revision adds or refines work items without changing
the release sequence.

---

## 1. Why this plan

Termica is already unusually complete for a pre-alpha terminal: native
transports, tabs, splits, workspaces, live mux sessions, search, Kitty
graphics, ligatures, Lua panels, status bars, and agent integrations all exist.
The next gains are therefore not "more terminal escape sequences." They are:

1. **Command awareness.** Turn data the VT core already produces into visible,
   navigable work.
2. **Trust and safety.** Make destructive or surprising actions require a
   deliberate choice, without slowing down normal work.
3. **Discoverability.** Make hidden features reachable through one keyboard
   surface instead of requiring users to read the entire configuration
   reference.
4. **Reach.** Make Termica usable by more people, on more paths, with a stable
   ecosystem and update story.

## 2. Guiding principles

- **Surface existing signals before adding parsers.** `libghostty-vt` already
  parses OSC 133 semantic prompts, OSC 7501 program status, OSC 9;4 progress,
  OSC 7 CWD, OSC 8 links, and more. Prefer UI and policy work over new protocol
  implementations.
- **Workflow over checkboxes.** A feature is finished when it is reachable,
  discoverable, safe, and documented, not when it merely exists.
- **Keyboard first, mouse optional.** Every primary workflow must be usable
  without a pointer.
- **Trust by default.** No auto-execution of untrusted commands, no silent
  clipboard or notification access, no project configuration without consent.
- **Testable exit criteria.** Each item names a `--selftest` check, a window or
  platform test, or a written manual check.
- **No warning, no regression.** The build stays clean under
  `-Wall -Wextra -pedantic`; ASan/UBSan and the existing performance budgets
  continue to pass.
- **Docs move with the code.** README feature tables, the generated
  configuration reference, scripting docs, troubleshooting, and ADRs are part
  of the definition of done.

### 2.1 Platform scope

**Windows 11 is the focus of this plan.** It is the only platform whose tests
gate an item or a release.

| Platform | Status in this plan |
|---|---|
| Windows 11 | **Primary.** Every gate in section 11 runs here. |
| Windows 10 | **Deferred.** Not tested or gated. The existing minimum (1809) is kept and code is not removed, but regressions there do not block a release. |
| Linux, macOS | **Deferred.** POSIX code paths stay in the tree and new code keeps its `#ifdef` branches, but they are not built, smoke-tested or gated per item or per release. |

Re-enabling a deferred platform is a plan revision: it adds that platform's
build and smoke test back to section 11 and lists any work needed to catch up.

## 3. Priority and effort

### Priority

| Priority | Meaning | Release rule |
|---|---|---|
| **P0** | Blocks the next release, prevents data loss, or closes a security gap. | Must ship in the named release. |
| **P1** | High-value differentiator or a major workflow gap. | Must ship in the named release unless explicitly re-scoped. |
| **P2** | Valuable polish, scale, or platform work. | Ships when P0/P1 gates are green. |
| **P3** | Strategic or dependent on external adoption. | Not committed before `v1.0`. |

### Effort

Estimates are relative to this codebase, not calendar promises.

| Size | Meaning |
|---|---|
| **S** | Days: local code, tests, and docs. |
| **M** | Weeks: crosses one or two modules, needs focused review. |
| **L** | Multi-week: architectural change, platform work, or a new subsystem. |

## 4. Version map

| Release | Theme | Primary outcome | Gate |
|---|---|---|---|
| **v0.3.x** | Hardening and quick wins | Safer daily use; fewer accidental losses; faster diagnosis. | All P0/P1 items, patch-release quality, no breaking config changes. |
| **v0.4** | Command-aware workflows | Programs can report what they are doing; commands become blocks; one palette; links and keyboard selection work. | P0/P1 items, selftests for OSC 7501/133, palette latency target, no throughput regression. |
| **v0.5** | Workspaces and navigation | Projects, tabs, sessions, notifications, and sharing feel like one workspace. | P0/P1 items, trust model reviewed, session/layout tests, docs complete. |
| **v0.6** | Ecosystem and reach | Accessibility, localization, plugins, remote work, and updates. | P0/P1 items, accessibility manual matrix, plugin threat model, update rollback test. |
| **v0.7** | Devices and appearance | Serial devices in a tab; the window looks the way you want. | Self tests, module smoke test, docs complete. |
| **v1.0** | Stable | Frozen schema, documented behavior, no known crash bugs. | All P0/P1 closed, release gates repeated on clean VMs, migration policy in effect. |

```mermaid
flowchart LR
    v03["v0.3.x\nHardening"] --> v04["v0.4\nCommand-aware"]
    v04 --> v05["v0.5\nWorkspaces"]
    v05 --> v06["v0.6\nEcosystem"]
    v06 --> v07["v0.7\nDevices and appearance"]
    v07 --> v10["v1.0\nStable"]
```

No new feature theme starts while the previous release has an open P0. P1
items may move forward only by updating this plan and recording the reason.

---

## 5. v0.3.x — Hardening and quick wins

**Goal:** make the current feature set safer and easier to live with. New
configuration keys and actions may be added; existing keys keep their meaning
and no user has to change their configuration.

| ID | P | Item | Acceptance signal | Effort | Depends on | Status |
|---|---|---|---|---|---|---|
| IP-001 | P0 | **Paste safety gate** | Multi-line and control-character pastes show a preview and require an explicit Paste / Paste and run / Cancel choice. | S–M | — | **Done** (`8b1d88e`) |
| IP-002 | P0 | **Close confirmation and reopen closed tab** | Closing a tab/pane with a running command asks first; a bounded reopen stack restores the last closed tab. | S | — | **Done** (`984aa22`) |
| IP-003 | P1 | **`termica doctor`** | One command reports config parse status, shell integration, ConPTY/PTY, font resolution, backdrop support, and clipboard/notification policy. | S | — | **Done** (`0d1e589`) |
| IP-004 | P1 | **Drag-and-drop path insertion** | Dropping files inserts shell-quoted absolute paths at the prompt; modifier chooses new tab. | S | — | **Done** (`7c96619`; Explorer drop verified on Windows 11) |
| IP-005 | P1 | **Duplicate tab and "new tab here"** | New/duplicate tab preserves the active pane's CWD and shell profile. Owns "duplicate" for IP-202 too. | S | — | **Done** (`2e15b11`; verified on Windows 11) |
| IP-006 | P1 | **Tab attention badges** | Bell, OSC 9 notification, OSC 9;4 progress, and "command finished while unfocused" show a per-tab badge; next-attention chord jumps there. Defines the per-tab attention model that IP-101, IP-108 and IP-203 extend. | S–M | — | **Done** (`0e5caaa`; manual check passed; fixes `17f3238` pwsh exit code, `6258b97` progress clears at command end) |
| IP-007 | P2 | **System appearance and theme picker** | Follow OS light/dark automatically; a picker shows theme swatches and applies live. | S | — | **Done** (`8cf58b5`; manual check passed) |
| IP-008 | P1 | **Scrollback save/copy** | Save the active pane's scrollback as text or styled HTML; copy uses the same options. Its exporter is reused by IP-205. | S–M | — | **Done** (`6a3c602`; manual check passed; fix `91fe376` save filter) |

Status values: **Planned**, **Next**, **In progress**, **Done** (with the
item's commit). Items in later releases are Planned unless marked otherwise.

### IP-004 — Drag-and-drop path insertion

Design:

- Collect every `SDL_EVENT_DROP_FILE` between `DROP_BEGIN` and
  `DROP_COMPLETE` (at most 64 paths; SDL's strings are copied at once). The
  pane under the drop point is the target and takes focus.
- **Plain drop:** insert the paths, quoted for the pane's shell, separated by
  spaces and followed by one space, through the same bracketed-paste path as
  a clipboard paste. Nothing is ever followed by Enter.
- **Ctrl+drop:** open a new tab in the dropped folder (for a file, its
  parent folder; for several items, the first one's).
- The shell is recorded when the pane's program is spawned, from its
  executable name. Quoting:

  | Shell | Form |
  |---|---|
  | PowerShell (pwsh, Windows PowerShell) | `'C:\a b\it''s.txt'`; `'` and the typographic single quotes PowerShell also accepts are doubled |
  | cmd and unknown programs on Windows | `"C:\a b\x.txt"` |
  | bash, zsh, sh and unknown programs on POSIX | `'/a b/it'\''s'` |
  | fish | `'/a b/it\'s'` (backslash and quote escaped) |
  | Git Bash / MSYS (bash or zsh on Windows, not WSL) | `'C:/a b/x.txt'` |
  | WSL (`wsl.exe`, `System32\bash.exe`) | `C:\x` becomes `'/mnt/c/x'`; `\\wsl$\<distro>\…` and `\\wsl.localhost\<distro>\…` become the Linux path |

- A path holding a control character, DEL or a bidi control is never
  inserted, and neither is a network path in a WSL pane: it is skipped and a
  toast says how many were skipped and why. Mux replicas use the configured
  shell to choose the quoting.
- Text drops (`DROP_TEXT`) are ignored in this item.

Acceptance:

- Self tests cover each quoting form, including quotes, spaces, `$`,
  non-ASCII names, WSL drive and UNC mapping, refused control and bidi
  characters, and the 64-path / output-size limits.
- Dropping one or several files from Explorer onto a pwsh, cmd and WSL pane
  inserts paths that the shell reads back unchanged (`Get-Item`, `dir`,
  `ls -d`). Manual check on Windows 11.
- Dropping onto an unfocused split pane targets and focuses that pane.
- Ctrl+drop of a folder opens a new tab whose shell starts in it.

### IP-005 — Duplicate tab and "new tab here"

Design:

- A session remembers what it was started with beyond the configured shell:
  the program and arguments and extra environment variables (both only when
  Lua or IPC asked for them).
- **`duplicate_tab`** (default `Ctrl+Shift+D`): a new tab right after the
  current one, with one pane running the active pane's program and
  environment, in the active pane's folder. The folder is the one the shell
  last reported (OSC 7 / OSC 9;9); without shell integration it is the
  folder the pane started in. Pane titles set by the user are not copied.
- **`new_tab_here`** (unbound by default): a new tab at the end running the
  configured shell in the active pane's folder.
- `new_tab` keeps its behaviour: the configured shell in the configured
  `cwd`.
- **Reopen closed tab** also restores each pane's program and environment.
- Splits keep their behaviour (active pane's folder, configured shell).
- Mux sessions: the daemon owns the programs, so a duplicate starts the
  configured shell in the active pane's folder, at the end of the tab bar.
- Lua: `act.DuplicateTab` and `act.NewTabHere`.

Acceptance:

- Self tests: copying, replacing and freeing a spawn profile (argument and
  environment limits, allocation failure leaves it empty); a closed tab
  keeps each pane's profile.
- Manual check on Windows 11: duplicating a pwsh tab opens pwsh in the same
  folder next to it; duplicating a tab opened with `wsl -d <distro>` from
  Lua starts that distro; duplicating a cmd tab after `cd` (no integration)
  opens in the folder it started in; reopen of a closed Lua-spawned tab
  restarts its program.

### IP-006 — Tab attention badges

Design:

- Each pane keeps an attention record: a set of reasons and the order it was
  first raised. Reasons, highest first: **failed** (a command finished with a
  non-zero exit status, or OSC 9;4 reported an error), **notification**
  (OSC 9 / OSC 777, whether or not the desktop notification is allowed),
  **bell** (BEL), **done** (a command finished, OSC 133).
- A reason is raised only while the pane is not watched. A pane is watched
  when the window has input focus and the pane is visible in the active tab
  of the active workspace. Attention clears as soon as the pane is watched.
- A tab shows the highest reason among its panes as a coloured dot before
  its title: red for failed, accent for notification and bell, green for
  done. A tab whose pane reports OSC 9;4 progress shows a thin bar along its
  bottom edge (red for error; dimmed for paused, and full width for
  indeterminate).
- BEL in a background pane no longer flashes late when the pane is next
  focused: it is consumed at once and only raises attention.
- **`next_attention`** (default `Ctrl+Shift+A`) switches to the pane that
  has waited longest, across tabs and workspaces; a toast says when nothing
  needs attention.
- Lua: `pane:attention()` and the `attention` field of `format-tab-title`
  and `window:get_tabs()` give the highest reason as a string, or `nil`. IPC
  `list_tabs` reports it as well. This is the model IP-101, IP-108 and
  IP-203 extend.

Acceptance:

- Self tests: reason priority, raising and clearing, oldest-first choice
  for `next_attention`, and command-end classification by exit status.
- Manual check on Windows 11: `sleep 3; exit 1` style commands in a
  background tab give a red dot, a successful one a green dot; `printf
  '\a'` and an OSC 9 notification from a background tab give an accent dot;
  `Ctrl+Shift+A` jumps there and the dot clears; an OSC 9;4 progress
  sequence draws the bar.

### IP-008 — Scrollback save/copy

Design:

- One exporter, `term_export(term, scope, format)`, built on libghostty's
  formatter. Scopes: **all** (scrollback and screen), **visible** (the
  viewport) and **selection**. Formats: **text** (UTF-8, trailing spaces
  trimmed, soft-wrapped lines kept as the rows that were shown) and **html**
  (a standalone UTF-8 page: the formatter's styled cells inside a `<pre>`,
  with the pane's font family, background and foreground colours, and the
  tab title as the page title). IP-205 reuses it.
- **`save_scrollback`** (default `Ctrl+Shift+S`): takes a snapshot of the
  active pane's whole buffer, in both formats, then opens the system save
  dialog with *Text (`.txt`)* and *HTML (`.html`)* filters and a suggested
  name `termica-<yyyymmdd-hhmmss>` (no extension, so the chosen filter
  decides) in the Documents folder. An `.htm` or
  `.html` name, or the HTML filter, saves HTML; anything else saves text. A
  name with no extension gets the filter's. A toast reports the saved path
  or the error; cancel does nothing. Only one dialog is open at a time.
- The snapshot is taken when the action runs, so output arriving while the
  dialog is open is not included, and closing the pane meanwhile does not
  lose the save. The dialog's answer comes back on the main thread.
- **`copy_scrollback`** (default `Ctrl+Shift+Alt+C`): puts the whole buffer
  on the clipboard as text. On Windows the same clipboard entry also carries
  the HTML version (`HTML Format`), so rich editors paste the colours and
  plain editors paste text. A toast reports the number of lines copied.
- Lua: `pane:export_text{format = "text" | "html", scope = "all" |
  "visible" | "selection"}` returns the string (nil when the scope is
  empty); `act.SaveScrollback` and `act.CopyScrollback`.
- Files are written as UTF-8 without a BOM, through a temporary file in the
  same folder that replaces the target only when complete.
- Mux replicas export what the local replica holds.

Acceptance:

- Self tests: text export of scrollback plus screen, visible and selection
  scopes; HTML is a complete page that escapes `<`, `>`, `&` and keeps
  colours, bold and underline; a wide character and a wrapped line export
  correctly; the save-format choice from name and filter; the CF_HTML header
  offsets are correct; writing replaces the target only on success.
- Exporting 10,000 lines takes under 250 ms in a release build.
- Manual check on Windows 11: `Ctrl+Shift+S` saves a coloured `ls`/`git
  log` output as `.txt` and `.html` (the HTML opens in a browser with
  colours); `Ctrl+Shift+Alt+C` then paste into Notepad gives text and into
  Word gives colours.

### IP-007 — System appearance and theme picker

Design:

- **Follow the system.** `config.theme` also accepts a pair,
  `{ light = "<theme>", dark = "<theme>" }`. With a pair, termica uses the
  Windows app mode (light or dark) at start-up and switches every pane live
  when it changes. An unknown mode counts as dark. A side left out uses the
  built-in `light` or `dark` theme. A plain string keeps today's behaviour.
- While following, a theme chosen at runtime (cycle, picker, Lua
  `set_theme`) lasts until the next appearance change or restart and is not
  saved to `ui_overrides.toml`; a theme saved there earlier is ignored.
  Individual `config.colors` entries still apply on top of the theme picked
  at start-up and after a reload; an appearance change loads the other theme
  as it is.
- Lua: `termica.get_appearance()` returns `"light"` or `"dark"`.
- **Theme picker** (`theme_picker`, default `Ctrl+Shift+Alt+P`): a centred
  floating panel listing every theme (built-in and the themes folders),
  each with a swatch of its background, foreground and eight normal colours,
  its light/dark kind, and a mark on the current one.
  - Up/Down, PageUp/PageDown and Home/End move and preview the theme live,
    without saving. Typing filters by name; Backspace edits the filter.
  - Enter keeps the theme (saved like `cycle_theme`, unless following the
    system). Escape, or focus leaving the panel, restores the theme that
    was active when it opened.
  - A click previews a row; a double-click keeps it.
- The picker is a bundled Lua module built on the panel API. C adds
  `termica.list_themes()` (id, name, light/dark kind, background,
  foreground, 16 colours) and `termica.preview_theme(id)` (apply, not save).

Acceptance:

- Self tests: `config.theme` as a pair parses, a side left out falls back
  and an unknown theme is an error; the theme for each appearance; following
  ignores and does not write the saved theme override; `list_themes` gives
  the built-ins with their colours; the default key.
- Manual check on Windows 11: with a pair configured, switching *Settings >
  Personalization > Colors > Choose your app mode* changes the theme live;
  the picker previews while moving, Enter keeps the theme across a restart,
  Escape restores the previous one.

### v0.3.x exit criteria

- IP-001 and IP-002 are P0 and must be in the first patch release after this
  plan. (Both done.)
- A paste of `rm -rf` style text, an escape sequence, and a 1 MB paste are all
  handled without freezing the UI.
- Closing all tabs with running processes no longer terminates them silently.
- `termica doctor` output is safe to paste into an issue and contains no
  environment secrets. (Done: home directory, user and host names are
  replaced; `terminal.env` values and the Copilot host are never printed.)
- README, configuration, troubleshooting, and self tests are updated.

---

## 6. v0.4 — Command-aware workflows

**Goal:** use the semantic data the terminal already receives to make commands
visible, navigable, and shareable.

| ID | P | Item | Acceptance signal | Effort | Depends on | Status |
|---|---|---|---|---|---|---|
| IP-101 | P0 | **Program status (OSC 7501)** | Per-pane status records drive tab badges, progress rings, taskbar progress, and "needs attention" notifications. | M | IP-006 | **Done** (`01fd32d`; manual check passed; icons and scrolling `bb8e0ee` pending) |
| IP-102 | P0 | **Command blocks (OSC 133)** | Each command becomes a block with prompt, command, output, exit status, error, and duration; jump, copy, collapse, and rerun work. | M–L | IP-001 (rerun confirmation) | **Done** (`e74054a`; `tools/verify-v0.4.ps1` passes; user check pending) |
| IP-103 | P1 | **Command palette** | `Ctrl+Shift+P` opens a fuzzy palette over actions, themes, profiles, sessions, workspaces, tabs, recent CWDs, and Lua commands. | M | — | **Done** (`4c1f464`; `tools/verify-v0.4.ps1` passes; user check pending) |
| IP-104 | P1 | **File-path hyperlinks and editor jump** | `path:line:column` under the pointer is linkable and opens the configured editor at the right location. | S–M | Shell integration (OSC 7) for relative paths | **Done** (`078df90`; `tools/verify-v0.4.ps1` passes; user check pending) |
| IP-105 | P1 | **Keyboard copy mode and hints** | Keyboard-only selection, prompt navigation, yank, and labelled hints for links/paths work without a mouse. | M | — | **Done** (`4597510`; `tools/verify-v0.4.ps1` passes; user check pending) |
| IP-106 | P2 | **Global search** | Search across tabs and panes with result previews; filters for command output and failures. | M | IP-102 | — |
| IP-107 | P2 | **Broadcast input** | Selected panes receive the same input, with a visible group indicator and an easy off switch. | S–M | — | — |
| IP-108 | P1 | **Agent attention routing** | OSC 7501 `blocked` records notify and focus the right pane; "next attention" cycles pending work. | S–M | IP-006, IP-101 | **Done** (`bc6769f`; `tools/verify-v0.4.ps1` passes; user check pending) |
| IP-109 | P2 | **Selection file actions** | Copy path, reveal in file manager, and open in editor for a selected path or URL. | S–M | IP-104 | — |

### IP-101 — Program status (OSC 7501)

`libghostty-vt` parses OSC 7501 and calls `GHOSTTY_TERMINAL_OPT_PROGRAM_STATUS`
with a `GhosttyTerminalProgramStatus` (`state`, `kind`, `progress`, `id`,
`app`, `title`, `message`). It stores nothing: the record rules in its header
are the application's job. Registering the callback also makes termica answer
the support query `ESC ] 7501 ; ? ST`.

Design:

- **Model.** A pure module `src/term/program_status.{h,c}` (no SDL, unit
  tested like `attention`). Each pane keeps up to **64** records, allocated on
  the first report. A record holds `id` (128 bytes, the spec's limit), `app` (63), `title`
  (127), `message` (255), state, kind, progress and an update sequence. Longer
  titles and messages (the spec allows 192 and 2048 bytes) are cut on a UTF-8
  boundary, which the spec permits.
- **Rules** (from the libghostty header): a report replaces its record
  completely; `clear` removes the id and every `id/...` beneath it, and an
  empty id removes all; a record without `app` shows its nearest ancestor's;
  a new record over the cap evicts the least recently updated one.
- **Lifetime.** A primary prompt start (OSC 133 A) removes `working`,
  `blocked` and `idle` records. `done` and `error` stay until seen: they are
  removed when the pane becomes watched after being unwatched (window focused,
  pane visible in the active tab), or when the next command starts (OSC 133
  C). A full reset arrives as a clear from the library.
- **Sanitising, once, on store.** Bidi controls (U+061C, U+200E–U+200F,
  U+202A–U+202E, U+2066–U+2069) and zero-width characters (U+200B–U+200D,
  U+2060, U+FEFF) are removed, so the tab, status bar, notification and Lua
  all see the same clean text. Text is never markup.
- **Attention (IP-006).** A new reason `ATTENTION_BLOCKED`, the highest, with
  an amber dot and the Lua name `"blocked"`. A record entering `blocked`
  raises it, `error` raises `ATTENTION_FAILED`, `done` raises
  `ATTENTION_DONE`, through the existing `update_attention` (watched panes
  raise nothing). No second badge path.
- **Progress.** A pane's progress is its OSC 9;4 report when it has one;
  otherwise its most urgent record (blocked > error > working > done > idle,
  newest first): `blocked` shows as paused, `error` as error, `working` as a
  percentage or indeterminate. This drives the existing tab progress bar (the
  "ring") and the taskbar for the active pane; no new drawing.
- **Status bar.** A built-in `$program_status` module shows the most urgent
  record as `app: message` (the title, then the state word, when there is no
  message), with `style`, `style_warning` (blocked) and `style_critical`
  (error). It is empty when there are no records, and joins the default
  `right_format`.
- **Notifications.** While the window is not focused, a record entering
  `blocked` or `error` shows a desktop notification titled
  `termica · Tab N` with `app: message`, at most one per pane per 5 seconds.
  `config.program_status_notifications = false` turns it off. In a shared
  session only the controller notifies, as for OSC 9.
- **Lua.** `termica.on("program-status-changed", fn(window, pane, records))`
  runs at most once per pane per output batch, and `pane:program_status()`
  returns the same snapshot: an array sorted by id of `{ id, app, title,
  message, state, kind, progress, updated_ms }` (`kind` and `progress` are
  nil when absent, `app` is the inherited one).
- **Shared panes.** Mux replicas parse the same stream into their own `Term`,
  so they keep records too.
- **Manual fixture.** `tools/program-status-demo.ps1` emits working with
  progress, blocked:permission, done, error and clear, with pauses.

Acceptance:

- Self tests feed OSC 7501 bytes into a real `Term`: working 40% shows as a
  40% tab bar and taskbar state; blocked:permission in a background tab gives
  the amber badge; done and error give the green and red badges.
- A clear removes the record and its descendants; the 65th record evicts the
  least recently updated; a prompt start removes working and blocked records
  and keeps done and error until the pane is watched.
- 1,000 reports in one write are handled in under 50 ms in a release build,
  with no more than 64 records and one Lua event.
- The text given to the tab, status bar, Lua and notifications has bidi and
  zero-width characters removed.
- The support query gets a reply.

### IP-102 — Command blocks (OSC 133)

`src/term/term.c` already receives `command`, `has_exit_code`, `exit_code`,
and `error` from `GhosttyTerminalSemanticPrompt`, but currently only toggles
`command_running`, duration, and prompt-input state.

Design:

- Build a per-pane block model: prompt row, input row, output row range, command
  text, status, exit code, error text, start tick, end tick.
- Store row references in a form that survives resize/reflow; invalidate blocks
  that cannot be mapped safely.
- Render a subtle gutter and status dot. Hover actions: copy command, copy
  output, copy both, rerun.
- Keyboard: previous/next prompt, copy last command, copy last failure.
- Collapse successful output; keep failure output expanded.
- Rerun must refuse while a command is running or an alternate screen is active,
  and must confirm multi-line commands through the IP-001 paste guard dialog.
- Expose block snapshots to Lua for custom UIs.
- As built: the PowerShell integration sends the command with `133;C`
  (`cmdline_url`); libghostty drops an OSC longer than about 2 KiB, which
  would also lose the command's start, so a command whose encoded form is
  over 1,900 bytes is sent without it and read from the screen. A command
  longer than 1 KiB is stored cut and never rerun. Folding keeps the
  prompt in place and slides earlier rows down; those rows are painted from
  grid references, without the row cache.

Acceptance:

- Shell integrations with and without exit codes both produce correct blocks.
- Split OSC 133 writes, reflow, resize, and truncated command text are covered
  by self tests.
- Copy output excludes the prompt and the command line.
- `cat` of a 100 MB file and `yes` throughput do not regress beyond the agreed
  budget.

### IP-103 — Command palette

Design:

- One built-in overlay, not a Lua-only example. Keep `quick_actions.lua` as a
  demonstration module but make the core palette native.
- Sources: key actions, Lua callbacks, themes, shell profiles, saved sessions,
  workspaces, open tabs, recent CWDs, layout actions, and policy dialogs.
- Fuzzy match with score, match highlighting, and most-recently-used ordering.
- Empty state explains the available prefixes, for example `>` actions, `#`
  themes, `@` sessions, `/` paths.
- All destructive results show the existing confirmation path.
- Expose `termica.palette.register(name, fn, opts)` for modules.

Acceptance:

- Palette opens in under 50 ms with 1,000 entries on the reference machine.
- Every existing key action is reachable from the palette.
- No pointer is required; Escape restores focus and terminal state.
- Invalid or failing Lua entries are isolated and reported as a toast.

### IP-104 — File-path hyperlinks

`hyperlink_uri_allowed()` currently permits only `http`, `https`, and
`mailto`. Extend the scanner, not the security policy blindly.

Design:

- Detect conservative `path[:line[:column]]` forms for Windows, POSIX, `~/`,
  and relative paths. Do not match inside an existing URL.
- Require the path to exist and be a local file or directory before linking.
  Run the existence check on `fs_worker`, never on the UI thread during hover.
- Resolve relative paths against the pane's OSC 7 working directory; without
  shell integration, only absolute paths are linked.
- Add `editor.command` as an argv template with `{path}`, `{line}`, `{column}`;
  prefer a configured editor, then a safe fallback.
- Do not auto-open UNC/network paths, executables, or paths containing control
  characters. Ctrl+click only; no hover auto-open.
- Reuse the selection and hover infrastructure in `src/term/hyperlink.c`.

Acceptance:

- Compiler output such as `src\main.c:42:5:` and `C:\work\a file.rs:7:2` opens
  correctly, including paths with spaces. (POSIX forms such as
  `/tmp/a file.rs:7:2` are implemented but not gated; see section 2.1.)
- Ordinary prose, version numbers, times, and URLs do not become path links.
- Denied paths explain why in a toast rather than silently doing nothing.

### IP-105 — Keyboard copy mode and hints

Design:

- A modal selection mode with vi-style navigation, word/line/block selection,
  yank, search, and jump-to-prompt.
- Hint mode labels visible URLs, paths, hashes, and likely IDs; typing a label
  copies or opens the item.
- Escape always exits; terminal input is not forwarded while the mode is active.
- Mouse selection remains unchanged.

Acceptance:

- A keyboard-only user can select, copy, and open without touching the mouse.
- Hint labels never overlap or leave the viewport.
- Screen-reader focus order is defined for the overlay.

### IP-108 — Agent attention routing

IP-006 gives each pane attention reasons and `next_attention`; IP-101 adds
`blocked`. This item makes a waiting program hard to miss and quick to reach.

Design:

- **Order.** `next_attention` (`Ctrl+Shift+A`) picks the most urgent reason
  first (blocked > failed > notification > bell > done), then the pane that
  has waited longest. When no pane has attention, it cycles through panes
  whose most urgent OSC 7501 record is still `blocked` (pending work), in
  layout order, starting after the active pane. A toast still says when
  nothing is pending.
- **In-window routing.** While the window is focused, a background pane
  entering `blocked` shows an in-app toast, `Tab N · app: message —
  Ctrl+Shift+A` (the chord is the current binding). The amber tab dot alone
  is invisible when the tab bar is hidden.
- **Notification click.** A desktop notification from OSC 7501 (and from
  OSC 9/777) remembers its pane. Clicking it raises the window and focuses
  that pane, through the toast's WinRT `Activated` event. A pane that has
  closed since is ignored.
- **Lua.** `window:pending_attention()` returns the panes `next_attention`
  would visit, in order, as `{ pane, reason, waited_ms }`.

Acceptance:

- Self tests: ordering (blocked before an older failure), cycling through
  still-blocked panes, and the click route for a live and a closed pane.
- A background `blocked` record while focused shows the routing toast; while
  unfocused it shows one desktop notification naming the tab.

### v0.4 decisions (2026-12-13)

The items above stay as written; these choices fill in what they left open.

- **IP-102 blocks.** Each pane keeps a ring of the last 512 blocks. Every
  OSC 133 step anchors a libghostty tracked grid reference at the cursor, so
  rows follow scrolling, pruning and reflow without rescans; a block whose
  anchors no longer resolve is dropped. The command text is the shell's
  (`133;C;cmdline_url=`, now sent by `termica-pwsh.ps1`) or, without it, the
  grid text between input start and output start, cut at 1 KiB. A block has
  states prompt, input, running, done. Status shows as a 3 px bar left of the
  rows (green success, red failure, grey unknown exit). Hovering a prompt row
  shows *copy command*, *copy output*, *copy all*, *rerun* and *fold*.
  Actions: `prev_prompt` / `next_prompt` (`Ctrl+Alt+PageUp` /
  `Ctrl+Alt+PageDown`), and unbound `copy_last_command`,
  `copy_last_output`, `copy_last_failure`, `rerun_last_command`,
  `fold_successful` and `unfold_all` (all in the palette). Folding is per
  block and never automatic: a folded block draws as one summary row
  (`▸ 120 lines · exit 0 · 2.1 s`) and the rows above move down to fill the
  space, read from scrollback. `fold_successful` leaves failures open. Lua:
  `pane:blocks()` and the `command-finished` event.
- **IP-103 palette.** Native C overlay (`Ctrl+Shift+P`) drawn like the find
  bar; a pure `palette` module does the fuzzy scoring and MRU so it is unit
  tested. Sources: every key action (with its chord), Lua entries
  (`termica.palette.register`), themes, shells (`pwsh`, `powershell`,
  `cmd` as "new tab with ..."), tabs, workspaces, recent directories (the
  last 20 OSC 7 directories this run), and the session save/restore actions.
  Prefixes: `>` actions, `#` themes, `@` tabs and workspaces, `/`
  directories. The palette is the single launcher; the theme picker stays as
  its own overlay and is listed in it.
- **IP-104 paths.** A pure `pathlink` scanner reads the logical line under
  the pointer (with wrapped rows) and proposes candidates, longest first;
  a short-lived background thread picks the first that exists (built: the
  Lua-owned `fs_worker` queue only lists folders, so the check runs on its
  own thread and posts `APP_EVENT_PATH_PROBE`). Ctrl+click only; hover does
  not probe. Forms: `C:\a\b.c`, `C:/a/b.c`,
  `.\x`, `..\x`, `~\x`, `src\x.c`, `src/x.c`, bare `x.c` before `:line`,
  each with `:line`, `:line:col` or MSVC `(line,col)`. `config.editor.command`
  is an argv template with `{path}`, `{line}`, `{column}`; with none set,
  `code --goto` when VS Code is on `PATH`, else the default app (never for
  executables or scripts). Denied: UNC and device paths, control characters,
  and executables without an editor; each says why in a toast.
- **IP-105 copy mode and hints.** `copy_mode` (`Ctrl+Shift+X`): `h j k l`,
  `w b e`, `0 ^ $`, `g G`, `H M L`, `Ctrl+U/D`, `v` / `V` / `Ctrl+V`
  (character, line, block), `y` (copy and exit), `/` (find bar), `n N`,
  `[ ]` (previous/next prompt), Escape. `hints` (`Ctrl+Shift+Space`) labels
  visible URLs, paths, git hashes, UUIDs and IP addresses in reading order
  with home-row labels; a label copies its item, Shift plus the label opens
  it. The defined focus order is reading order (top to bottom, left to
  right); the current item is also exposed to Lua and IPC.
- **Automation.** With `TERMICA_AUTOMATION=1` in the environment (never by
  default), IPC adds `automation_keys`, `automation_mouse`,
  `automation_state`, `automation_focus`, `automation_screenshot` and
  `automation_click_notification`. Keys and mouse go through the same
  handlers as real input.
- **Verification.** `tools/verify-v0.4.ps1` runs an isolated termica (its
  own `APPDATA`, pipe and pwsh with shell integration, a recording editor),
  drives every acceptance check above through the automation IPC, and writes
  an HTML report with a screenshot per item. `-Perf` adds the throughput
  budget: five interleaved `cat` and `yes` runs of the `v0.4` build and of
  the pre-IP-102 build (`4887cb0`), compared by median.

### v0.4 exit criteria

- OSC 7501 and OSC 133 self tests pass, including split writes and reflow.
- Palette latency and memory targets pass on the reference machine.
- Path opening is covered by Windows tests.
- No throughput regression in `docs/perf.md`; no idle CPU regression.
- Documentation covers new config keys, actions, and Lua events.

---

## 7. v0.5 — Workspaces and navigation

**Goal:** make projects, tabs, sessions, notifications, and sharing feel like a
single workspace instead of separate features.

| ID | P | Item | Acceptance signal | Effort | Depends on |
|---|---|---|---|---|---|
| IP-201 | P1 | **Project workspaces** | A trusted `.termica.toml` applies layout, env, startup commands, and theme per project. | M–L | — (adds palette entries once IP-103 lands) |
| IP-202 | P1 | **Tab and pane UX** | Rename, color, drag-reorder, pin, close-others, move pane to tab, layout presets, and equalize. | M | IP-005 (duplicate) |
| IP-203 | P2 | **Notification inbox** | Notifications are retained per tab with read/unread state and jump-to-source. | S–M | IP-006, IP-101 |
| IP-204 | P1 | **Layout autosave and attach** | Opt-in autosave restores layout on exit; live sessions can be auto-attached on launch. | M | — |
| IP-205 | P2 | **Recording and export** | Asciinema cast recording plus HTML/PNG export, with a clear notice and redaction options. | M | IP-008 (exporter), IP-102 |
| IP-206 | P2 | **Multi-window and tear-off** | Tabs can move to a new window; each window owns its layout and menu state. | L | IP-202 |
| IP-207 | P3 | **Remote collaboration** | Read-only observers join a mux session over an authenticated transport. | L | IP-204, IP-304 (transport) |

### IP-201 — Project workspaces

Project-local configuration is the highest-stickiness feature in this plan,
but it is also the highest-trust feature.

- Use a declarative `.termica.toml` (schema-versioned) for project layout,
  environment, startup commands, theme, and status-bar overrides.
- Do not load arbitrary project Lua. If Lua is ever supported, require an
  explicit trust decision per path and show the file before execution.
- On first entry, show a trusted-folder prompt with the exact path and the
  keys that will apply. Store trust per canonical path and allow revocation.
- Startup commands are opt-in per pane and require confirmation the first time.
- Reuse `session_store` for layout serialization and `SessionSpawnOptions` for
  commands/CWD/env.

Acceptance:

- Opening a project with a config shows a trust prompt; declining leaves the
  current shell unchanged.
- Trust is not inherited by subdirectories unless the user chooses "trust
  children."
- A malformed file falls back with a clear toast and never blocks startup.
- Removing the project trust clears the applied workspace on next entry.

### IP-201 decisions (2026-12-13)

The user chose the first two; the rest fill in what the section leaves open.

- **Entry opens a workspace.** When the focused pane's directory changes
  (OSC 7), termica looks for the nearest `.termica.toml` in that folder or
  its parents (local paths only; network and device paths are skipped). A
  trusted project opens as its own workspace, named by `name` or the folder,
  with the file's tabs and splits, and becomes active; entering the project
  again from elsewhere switches back to it. The pane that changed directory
  stays where it was. Not available while attached to a mux session.
- **Trust is path plus content.** The trust store
  (`trusted_projects.toml` in the config folder) keeps the canonical folder
  path and the SHA-256 of the file. A changed file asks again. The prompt
  shows the path and everything the file would do: name, theme, every
  environment variable, every tab and pane with its folder and startup
  command. Choices: *Trust and open*, *Trust this folder and the projects
  below it*, *Not now* (asks again next run), *Never for this folder*.
  "Below it" trusts `.termica.toml` files in subfolders by path, including
  later edits, and the prompt says so. `revoke_project_trust` (palette)
  removes the current project's entry and releases its workspace at once
  (it stays open as a plain workspace, theme restored); the next entry asks.
- **Schema v1.** Top-level keys only: `version = 1` (required), `name`,
  `theme`, `[env]` (strings), and `[[tabs]]` with `title`, `cwd`, `run` and
  `[[tabs.panes]]` (`split = "right" | "down"`, `cwd`, `run`). Up to 8 tabs
  of up to 4 panes. A `cwd` is relative to the project folder and may not
  leave it. Unknown keys, a missing or newer `version`, or a wrong type are
  errors: a toast names the line, nothing applies, and startup is never
  blocked. Status bar overrides are deferred to a later schema version.
- **Startup commands** (`run`) are typed into the pane's shell at its first
  prompt (or after 5 s without shell integration); the shell stays when the
  command ends. Trusting the file is the first-time confirmation, and the
  content hash makes any changed command ask again.
- **Env and theme.** `[env]` applies to every pane started in the project's
  workspace, including later tabs and splits. `theme` applies while the
  workspace is active; switching to another workspace restores the previous
  colours (not saved to settings).
- **Automation.** The prompt can be answered through the automation IPC so
  `tools/verify-v0.4.ps1` covers IP-201 like the v0.4 items.

**Status: Done** (`feat/ip-201-project-workspaces`; `tools/verify-v0.4.ps1`
IP-201 section passes 13/13, full run 64/64; user check pending). Tab
`title` names the tab through the pane's name override. User guide:
[docs/projects.md](projects.md).

### IP-202 — Tab and pane UX

- Inline rename with keyboard commit/cancel and a reset-to-automatic action.
- Tab color and icon chosen from the palette or a small built-in set.
- Drag-reorder tabs; pin/unpin; close others. Duplicate is delivered by
  IP-005 and only gains a menu entry here.
- Move a pane to another tab or workspace; rotate layout; equalize splits.
- Layout presets: `2x2`, `main + stack`, `three columns`, saved custom presets.
- Activity semantics: running, attention, done, failed, progress.

Acceptance:

- Reorder and move operations never lose the pane's PTY or selection.
- Pinned tabs survive "close others" and session restore according to policy.
- Tab state stays consistent across workspaces and mux attach/detach.
- Keyboard equivalents exist for every mouse operation.

### IP-202 decisions (2026-12-13)

The user chose: build it all at once, full mux support, a drawn tab menu,
and compact pinned tabs. The rest fills in what the section leaves open.

- **Tab state** lives on the layout `Tab`: a name (the existing `title`,
  empty = automatic), a colour (none or one of 8), an icon (none or one of
  a built-in Nerd Font set), and a pinned flag. It travels everywhere a
  tab does: saved sessions (store v2, v1 still loads), reopen closed tab,
  and the mux daemon (protocol v3).
- **Names.** Double-click a tab, the menu's *Rename*, or `rename_tab`
  edits the name in place: Enter commits, Escape cancels, an empty name
  goes back to automatic (also *Reset name* / `reset_tab_name`). A name
  wins over `format-tab-title`.
- **Tab menu.** Right-click a tab, or `tab_menu` for the active one,
  opens a menu drawn in the window's style: Rename, Reset name, a colour
  row, an icon row, Pin/Unpin, Duplicate, Move to workspace (each other
  workspace), Close others, Close. Arrows, Enter and Escape drive it.
- **Pinned tabs** sit at the left as compact squares showing the icon (or
  the name's first letter) tinted by the colour. Tabs never cross the
  pinned/unpinned boundary when moved. *Close others* (`close_other_tabs`)
  closes every other unpinned tab in the workspace, through the IP-002
  guard and into the reopen stack. Pinned tabs come back pinned from a
  saved session.
- **Reorder** by dragging a tab, or `move_tab_left` / `move_tab_right`.
- **Panes.** `move_pane_to_new_tab`, `move_pane_to_next_tab` /
  `move_pane_to_prev_tab` (joins that tab beside its focused pane),
  `move_pane_to_next_workspace` (as a new tab there), `rotate_panes` /
  `rotate_panes_reverse` (panes cycle positions), and `equalize_panes`.
  The pane's shell, scrollback and selection move with it. An operation
  that would leave a workspace empty is refused.
- **Presets.** `layout_grid` (2x2, then a grid for more panes),
  `layout_main_stack` (main left, the rest stacked right) and
  `layout_columns` (three columns, or one per pane) rearrange the current
  tab, adding panes in the focused pane's folder to reach 4 / 2 / 3.
  `save_layout_preset` asks for a name and saves the tab's split shape to
  `layout_presets.toml` in the config folder; the palette lists saved
  presets as *Layout: name*. A saved preset needs the tab to have at most
  its number of panes, adding panes to reach it.
- **Activity.** The tab dot keeps the IP-006 order (blocked, failed,
  notification, bell, done); a tab with a running command and nothing
  else to report shows a ring; the progress bar stays. Automation reports
  each tab's activity.
- **Mux v3.** `LAYOUT_SYNC` carries the whole structure (tab order, tab
  state, pane trees across tabs and workspaces, new tabs); the daemon
  checks that every pane appears exactly once before applying it.
  Attaching to a daemon from another version fails with a dialog that
  says to stop it with `termica mux kill <name>`.

**Status: Done** (`feat/ip-202-tab-pane-ux`; `tools/verify-v0.4.ps1`
IP-202 section 20/20; layout, store v2, preset and mux v3 checks in
`--selftest`; user check pending). User guide:
[docs/tabs-and-panes.md](tabs-and-panes.md).

### IP-203 decisions (2026-12-13)

- The inbox keeps OSC 9 / OSC 777 notifications and OSC 7501 `blocked` /
  `error` reports, whatever the desktop notification policy (they never
  leave the window). Bells and finished commands stay badge-only.
- Bounded at 100 entries per window, oldest dropped; not saved or synced
  through the mux (each window keeps its own).
- Read state: an entry is read when its pane is being looked at (the same
  rule that clears attention), when you go to it, or with mark-all-read.
- UI: a palette mode (`Ctrl+Shift+I`) listing only the inbox, newest
  first, with an unread dot, source tab and time; Enter jumps, Delete
  dismisses, `Ctrl+R` marks all read, `Ctrl+Delete` clears. Entries from a
  closed pane stay and say so.

**Status: Done** (`feat/ip-203-notification-inbox`; `tools/verify-v0.4.ps1`
IP-203 section 10/10; inbox model checks in `--selftest`; user check
pending). User guide: [docs/troubleshooting.md](troubleshooting.md).

### IP-204 decisions (2026-12-13)

- Settings live under `config.terminal`: `autosave` (default `false`),
  `autosave_seconds` (5 to 3600, default 60) and `attach` (a mux session
  name, default empty). Turning `autosave` off disables both saving and
  restoring.
- The autosave reuses the session store (layout, names, pins, folders; no
  output) in its own slot, `session-autosave.bin`, written atomically and
  only when a fingerprint of the bytes changed. That is the bound: at most
  one small file, rewritten at most every `autosave_seconds`.
- One window per config folder owns the autosave (a named mutex); others
  start empty and take over when the owner exits. Closing the last tab
  deletes the save. Mux-attached windows never autosave.
- A plain launch attaches to `attach` when its daemon is listening, else
  restores the autosave, else opens a fresh window. `--fresh` skips both
  once; explicit `--session` / `--restore-session` / `mux attach` win.
- IP-206 and IP-207 are deferred out of v0.5 (user decision, 2026-12-13):
  IP-207 needs the IP-304 transport (v0.6); IP-206 needs the multi-window
  design called out under risks.

**Status: Done** (`feat/ip-204-autosave-attach`; `tools/verify-v0.4.ps1`
IP-204 section 10/10; fingerprint and removal checks in `--selftest`;
user check pending). User guide:
[docs/multiplexer.md](multiplexer.md#autosave-and-attach-on-launch).

### IP-205 — Recording and export

- Record output, input, resize, and timing as an asciinema v2 cast.
- Export the visible buffer or full scrollback as text, HTML with styles, and a
  PNG/SVG snapshot. Text and HTML reuse the IP-008 exporter; this item adds
  PNG/SVG and the redaction preview.
- Show a persistent recording indicator; stop and save are explicit.
- Offer a redaction preview for common secret patterns before export.
- Never record clipboard contents or environment variables unless explicitly
  requested.

Acceptance:

- A recorded cast replays correctly in asciinema.
- HTML export preserves colors, underline styles, and wide characters.
- Recording and export do not drop input or block the UI on large buffers.

### IP-205 decisions (2026-12-13)

- `toggle_recording` records the active pane (one recording per window)
  as asciinema v2: output, resizes and timing; keystrokes only with
  `terminal.record_input = true`. No environment or clipboard is written.
  The cast streams to `<config>/recordings` through a 64 KiB buffer
  flushed each second; stopping offers redaction, then a save dialog.
  Cancelling, closing the pane or quitting keeps the file there.
- `save_screen` saves the visible pane as text, HTML (the IP-008
  exporter) or a PNG captured from the next frame before overlays. SVG is
  not offered: the PNG covers the snapshot need.
- Redaction is a pattern scanner (`src/term/redact.c`): prefixed API keys,
  JWTs, private key blocks, Bearer tokens and secret assignments. Text and
  HTML exports and casts can be redacted (casts in JSON mode, so the file
  stays valid); PNGs only warn. The preview never shows a whole secret.
- Message boxes and save dialogs go through `app_ask` /
  `app_save_dialog`, which automation can answer, so the verifier covers
  them end to end.

**Status: Done** (`feat/ip-205-recording-export`; `tools/verify-v0.4.ps1`
IP-205 section 11/11, with casts checked as asciinema v2 by a parser;
cast and redaction checks in `--selftest`; user check pending). User
guide: [docs/troubleshooting.md](troubleshooting.md).

### v0.5 exit criteria

- Project trust is covered by tests for accept, decline, revoke, and malformed
  files.
- Tab/pane operations have model tests in `layout` and window tests for mouse
  and keyboard paths.
- Autosave is opt-in, bounded, and disabled when the config says so.
- Recording is off by default and visibly indicated when on.

**v0.5 status (2026-12-13):** IP-201 to IP-205 are done. Project trust,
the layout model, autosave and recording have `--selftest` coverage, and
`tools/verify-v0.4.ps1` drives every item's mouse and keyboard paths in a
real window. IP-206 (multi-window) and IP-207 (remote observers, which
needs the IP-304 transport) were moved out of v0.5 by the user and stay
open.

---

## 8. v0.6 — Ecosystem and reach

**Goal:** make Termica usable beyond the author's machine and extensible without
turning the config directory into an unaudited program store.

| ID | P | Item | Acceptance signal | Effort | Depends on |
|---|---|---|---|---|---|
| IP-301 | P1 | **Accessibility bridge** | Screen readers can read the active buffer, selection, and attention changes; high contrast and reduced motion are available. | L | IP-105 |
| IP-302 | P1 | **Localization** | Chrome strings, dialogs, and toasts use a message catalog; at least one non-English locale ships. | M | — |
| IP-303 | P2 | **Plugin manager and capabilities** | Plugins install with a manifest and explicit filesystem/network/process permissions; unsafe APIs are denied by default. | L | — |
| IP-304 | P2 | **SSH host manager and remote mux** | SSH config hosts are browsable; remote mux attach works over an authenticated transport. | L | IP-204 |
| IP-305 | P2 | **Signed updates and rollback** | Update checks, signature/hash verification, staged install, and rollback to the previous version. | M | CI release job (`release.yml`, done) |
| IP-306 | P1 | **Agent approval queue and run ledger** | Agent-proposed commands can be approved or denied with cwd and risk context; the ledger is searchable and exportable. | L | IP-101, IP-102, IP-201 |
| IP-307 | P2 | **Policy dashboard and secure input** | One place shows clipboard, notification, OSC 52, project-trust, and plugin policies; sensitive input mode is explicit. | M | IP-303 |

### IP-301 — Accessibility bridge

A custom-rendered terminal is not automatically accessible. Treat this as a
platform subsystem, not a theme toggle.

- Expose a text provider through UI Automation on Windows. At minimum: role,
  title, active row/column, current selection, scrollback range, and
  changed-line events. AT-SPI (Linux) and NSAccessibility (macOS) are deferred
  with those platforms (section 2.1).
- Add high-contrast palettes and a reduced-motion mode that disables animated
  glass, image animations, and non-essential redraws.
- Ensure every dialog, palette, panel, and overlay has a keyboard focus order
  and an accessible name.
- Test with NVDA and Narrator on Windows 11.

Acceptance:

- A screen reader announces the prompt, typed command, and new output without
  repeating the whole buffer.
- High contrast and reduced motion are configurable and persist.
- No feature requires a mouse.

Status: **done** on `feat/app-improvements` (2026-12-15), apart from the
manual NVDA/Narrator matrix, which needs a person with a screen reader
(`docs/accessibility.md` holds the table to fill in).

### IP-301 decisions (2026-12-15)

1. **Model:** one UI Automation document per window with a text pattern
   over the active pane's visible screen (ADR-030). No per-cell element
   tree; bounding rectangles and text attributes are not exposed yet.
2. **Caret and selection:** the terminal cursor when the viewport is at
   the bottom; in copy mode (IP-105) the copy cursor and its visual
   selection, which is how a keyboard user selects.
3. **Speech:** termica announces new lines through UIA notifications: not
   the row being typed on (readers echo keys), not full-screen programs,
   not while scrolled back. More than 12 lines become a count and the
   last three. Toasts are notifications; drawn overlays (palette, tab
   menu, rename, copy mode, hints, find, approval card) announce their
   focused item and are part of the window's name.
4. **Cost:** nothing runs until a UIA client asks for the window; then the
   snapshot is rebuilt at most every 120 ms.
5. **High contrast and reduced motion:** `"auto"` by default, following
   Windows (contrast themes; "Animation effects"). High contrast uses the
   system colours with a palette chosen for the background and an opaque
   window; forced on, a built-in white-on-black scheme. Reduced motion
   stops cursor animation and VFX, blinking, the status marquee, animated
   images, and replaces the live Liquid Glass backdrop with Mica. Toggles
   persist in `ui_overrides.toml`.
6. **Testing:** the verifier reads the window through the .NET UI
   Automation client (the same API readers use); the reader matrix stays
   manual.

### IP-302 — Localization

Status: **done** on `feat/app-improvements` (2026-12-15).

- Messages are English source text wrapped in `TR("...")`; counts use
  `TRN(n, singular, plural)` and table entries `N_("...")`. The English
  text is the catalog key (gettext style), so an untranslated message reads
  as it did before.
- `tools/i18n.py` extracts the messages into `locales/termica.pot` and
  generates `src/config/i18n_es.c` from `locales/es.po`. `--check` fails on
  a stale catalog, a missing translation, an obsolete entry, or a
  translation whose `%` conversions differ from its msgid.
- At run time a catalog is a hash table published atomically, so the IPC
  and pty threads can translate while the main thread switches language.
  Old tables are not freed.
- `config.window.language` (`"auto"` follows the Windows display language;
  only the primary subtag counts) and `TERMICA_LANGUAGE` select the
  language. A user catalog at `<config>/locales/<lang>.po` adds to and
  overrides the built-in one.
- Lua: `termica.tr(text)` and `termica.language()`.

Acceptance:

- `--selftest` covers placeholder parity, the built-in catalog, `.po`
  parsing and fallbacks.
- The IP-302 verifier section starts a window with `language = "es"` and
  checks a translated toast, a user override, a dropped unsafe entry,
  translated palette labels and the Lua API.

### IP-302 decisions (2026-12-15)

1. **Scope:** chrome a person reads is translated: toasts, dialogs, the
   palette, the tab menu, the approval card, paste review, close prompts.
   Config validation errors, CLI and `doctor` output, IPC/MCP replies,
   logs and stored data stay in English; they name keys or are parsed.
2. **Shipped locale:** Spanish, built in. Others come as user `.po` files.
3. **Plurals:** two msgids per counted message (`n == 1` or not). This
   fits English and Spanish; languages with more plural forms need
   `msgid_plural` support later.
4. **Safety:** a translation is a format string, so any entry whose
   conversions differ from the msgid is dropped at load and rejected by
   the checker; `%n` is never accepted.
5. **Default:** `"auto"`, so a Spanish Windows shows Spanish without
   configuration. The verifier pins `TERMICA_LANGUAGE=en`.

### IP-303 — Plugin manager and capabilities

Termica's config Lua currently has full `io`/`os` access and a 32 MiB cap. That
is acceptable for a trusted personal config; it is not a plugin ecosystem.

- Plugin manifest: name, version, minimum Termica version, entry module, and
  requested capabilities.
- Capabilities: filesystem roots, network hosts, process spawn, clipboard,
  notifications, and terminal read/write.
- Unsafe capabilities are denied unless the user grants them at install and on
  update when the manifest changes.
- Install from a local file or a pinned registry URL; verify a hash/signature;
  keep a lockfile; support uninstall and rollback.
- Keep the core Lua config trusted as today, but show a clear distinction
  between "config" and "plugin."

Acceptance:

- A plugin that requests `io` without a filesystem capability fails closed with
  a useful error.
- Updating a plugin with new capabilities requires re-approval.
- Removing a plugin leaves no watched files or scheduled callbacks behind.

Status: **done** on `feat/app-improvements` (2026-12-15). `--selftest`
covers the manifest, lockfile, grants, path checks and the sandbox; the
IP-303 verifier section (11 cases) installs, blocks, reinstalls, removes
and rolls back plugins against a running window. User guide:
[docs/plugins.md](plugins.md). ADR-032 records the threat model.

### IP-303 decisions (2026-12-15)

1. **Layout:** a plugin is `<config>/plugins/<name>/` with `plugin.toml`
   (`name`, `version`, `min_termica`, `entry`, `description`,
   `[capabilities]`). `plugins/plugins.lock` records each plugin's source,
   a SHA-256 over all its files, enabled, and the granted capabilities.
2. **Capabilities:** `terminal_read`, `terminal_write`, `process`,
   `clipboard`, `notifications`, `filesystem = [roots]`,
   `network = [hosts]`. termica has no Lua network API, so `network` is
   recorded and shown but grants nothing yet; `process` is described as
   the strongest grant because a program can reach anything.
3. **Integrity:** a plugin runs only while its files hash to the locked
   value and every capability it asks for is granted. An edited plugin, a
   folder copied in by hand, a missing grant or a too-old termica blocks
   it, says why, and shows one toast; nothing partial runs.
4. **Grants without prompts:** `termica plugin install` prints what the
   plugin asks for and installs only with `--grant all` or a list (a GUI
   exe cannot read a console prompt reliably). An update keeps the grants
   that still apply; anything new blocks it until granted. `grant` and
   `revoke` change grants later.
5. **Sources:** a local folder, or `--from https://…zip --sha256 HEX`
   (pinned; downloaded with the updater's WinHTTP code, unpacked with
   `tar.exe`). No registry yet.
6. **Sandbox:** each plugin runs in its own `_ENV` with copies of the safe
   standard libraries, `io.open`/`io.lines`/`os.remove` limited to granted
   roots (its own folder read-only), no `debug`, `package`, `dofile`,
   `loadfile`, `os.execute`/`getenv`, text-only `load`, a private
   `require` for its own modules, and a `termica` facade. Window and pane
   objects are wrapped so each method checks its capability. Every refusal
   raises an error naming the capability and the `termica plugin grant`
   command.
7. **Coexistence with the config:** plugins load after `termica.lua` and
   cannot change settings. Palette entries are prefixed `<plugin>: ` with
   "plugin <name>" in the detail; logs are prefixed `[<plugin>]`. Events
   (not render hooks or tab titles) go through one dispatcher per event:
   plugin handlers first, each in `pcall` and switched off on error, then
   the config's own handler, whose return value is kept.
8. **Unload:** every change rewrites `plugins.lock`, which the config
   watcher follows; the reload rebuilds the Lua VM, so a removed or
   disabled plugin leaves no callbacks, palette entries or watches.
9. **Rollback:** install and uninstall move the replaced copy and its lock
   entry to `plugins/.previous/`; `rollback` swaps them back (twice is a
   no-op).

### IP-304 — SSH host manager and remote mux

Status: **done** on `feat/app-improvements` (2026-12-15). `--selftest`
covers the SSH config parser, relay naming, remote command quoting and
frame headers; the IP-304 verifier section (11 cases) drives the host
browser and attaches a window to a mux session through the relay, with a
loopback transport in place of ssh. User guide:
[docs/multiplexer.md](multiplexer.md#sessions-on-another-machine-ssh).
ADR-033 records the transport and trust boundary.

- `ssh_hosts` lists `~/.ssh/config` hosts (with `Include`); Enter opens an
  `ssh HOST` tab, Ctrl+Enter a window attached to the host's `default`
  session.
- `termica mux attach --ssh HOST [SESSION]` and `termica mux ls --ssh HOST`,
  with `--remote-termica PATH`.

Acceptance: hosts are listed without wildcards; attach over the transport
replays the session, carries input and output, and leaves the session
running when the window closes; a missing session or a bad host is
reported without opening a window.

### IP-304 decisions (2026-12-15)

1. **Transport is the user's OpenSSH client**, run as
   `ssh -T -o BatchMode=yes -o ServerAliveInterval=15 -- HOST termica mux
   proxy SESSION`. No termica network listener; SSH does authentication,
   host keys, jump hosts and agents. BatchMode means keys or an agent are
   required and an unknown host key fails instead of prompting invisibly.
2. **Relay, not a new client:** a hidden `termica mux relay` exposes the
   SSH stream as a local, current-user-only mux pipe for one connection,
   so the existing attach path, protocol and replica code are unchanged.
   Frames cross SSH as `type, length, payload` with READY/ERROR control
   frames; the proxy connects to the real session only when the client's
   HELLO arrives (the server expects it within two seconds).
3. **Inputs are validated** before they reach ssh: host (no leading `-`,
   whitespace or shell characters), session name (`[A-Za-z0-9_-]`), and the
   remote termica path (quoted if it has spaces, no shell metacharacters).
4. **Windows only** for now; other platforms print how to use
   `ssh -t HOST termica mux attach`.
5. **Testing:** with `TERMICA_AUTOMATION=1` and
   `TERMICA_TEST_SSH_LOOPBACK=1` the relay runs `termica mux proxy` locally
   instead of ssh, which exercises everything but ssh itself.
6. **IP-207** (read-only observers over an authenticated transport) can
   build on this relay; it stays deferred.
### IP-305 — Signed updates and rollback

Status: **done** on `feat/app-improvements` (2026-12-15). Releases are
signed once the maintainer generates the key (`tools/update-signing-key.ps1`)
and sets the `TERMICA_UPDATE_SIGNING_KEY` secret and `src/app/update_key.h`.

- `termica update status | check | apply | rollback`, with `--version`,
  `--from <https URL | folder>` and `--public-key`.
- Trust: `SHA256SUMS` signed with ECDSA P-256 (DER, from openssl in the
  publish job), verified with CNG against a compiled-in public key; the
  zip must match its signed SHA-256. HTTPS only (WinHTTP).
- Install: extract with `%SystemRoot%\System32\tar.exe` into
  `<install>.staged`, move replaced entries to `<install>.previous` and
  the new ones in; undo on any failure. A manifest in `.previous` lists
  the entries that belong to the installed version, so rollback swaps
  exactly those back.

Acceptance (the IP-305 verifier section, against a locally signed
release folder): no key, a wrong key and a tampered zip install nothing;
`apply` installs while the updating termica runs and keeps the old
version; rollback after a failed update reinstalls the previous release.

### IP-305 decisions (2026-12-15)

1. **No background checks:** nothing touches the network unless the user
   runs `termica update`. A palette entry or notification can come later.
2. **Signature scheme:** one ECDSA P-256 signature over `SHA256SUMS`, not
   Authenticode: it needs no certificate purchase and verifies with CNG.
   ADR-031 records the trust model.
3. **Swap, not installer:** files move within the install volume; no
   service, no elevation, no reboot. Running windows keep the old files.
4. **Downgrades** only when the user names `--version`.
5. **Key:** generated by the maintainer (user action); until then the
   updater refuses and says why.

### IP-306 — Agent approval queue and run ledger

Agents already tell termica they are waiting (OSC 7501 `blocked:permission`,
`AGENT_STATE=approval` user variables), and IP-101/IP-108 make that visible
and reachable. But termica cannot answer them: the approval happens inside
each harness's own TUI, and the one path where termica runs model output
itself, IPC `send_text` and `new_tab` with a command, runs it with no check.
This item gives agents one place to ask, one place for the user to decide,
and a record of what was asked, decided and run. It follows the non-goal in
section 15: termica does not silently execute model output.

Design:

- **Scope.** Two kinds of request, one queue:
  - *Commands termica would run for an agent:* IPC/MCP `send_text` whose
    text holds `\r` or `\n` or uses `submit`, and `new_tab` with a
    `command`. termica runs these, so it enforces the decision.
  - *Commands a harness would run itself* (for example Claude Code's Bash
    tool): the harness asks termica through a new `termica ctl approve`
    from its hook and obeys the answer. termica can only advise here; the
    adapter in `integrations/` makes it binding for that harness (see
    *Integrations*).
  - Programs that only report `blocked` through OSC 7501 are listed in the
    queue as *waiting in pane*, with *Go to pane* and no approve button,
    because nothing termica could send would be a safe answer.
- **Who decides.** Only the user, through keys or clicks in the window that
  received the request. No IPC or MCP method approves or denies, so an
  agent cannot answer its own request. The one exception is the automation
  IPC (`TERMICA_AUTOMATION=1`, never by default), which drives the real key
  handlers for `tools/verify-v0.4.ps1`; while it is on, the queue shows an
  "automation can answer" line. Lua can read the queue but not decide in
  this version.
- **Origin.** The IPC listener records the client's process id
  (`GetNamedPipeClientProcessId`) with each request. On the main thread the
  request's *origin pane* is the pane whose PTY job object holds that
  process (`IsProcessInJob` against each `pty->job`; ADR-005 jobs allow no
  breakaway, so harness hooks and `termica ctl mcp` stay inside their
  tab's job). A request from no pane is shown as "from outside termica". The
  claimed `TERMICA_TAB_ID` is never trusted for the origin. The *target
  tab* of `send_text` is shown separately and highlighted when it differs
  from the origin, because today a `send_text` without `tab_id` goes to the
  active tab.
- **Request model.** A pure module `src/mux/approvals.{h,c}` (no SDL, unit
  tested like `inbox`). Per window, at most **32** pending requests and
  **8** per origin pane; one over the cap is denied at once with "queue
  full" and still recorded. A request holds: `id` (uint32, grows, never 0),
  `kind` (`command`, `send_text`, `new_tab`, `prompt`), `source` (`hook`,
  `ipc`, `mcp`, `osc7501`), origin pane and tab, target tab, `agent` (the
  request's value, else the origin pane's `AGENT_NAME`, else the OSC 7501
  `app`), `command` (up to 4 KiB, bigger is denied as too long), `cwd` (the
  request's, and the origin pane's OSC 7 directory when they differ),
  `shell`, `reason` (256 bytes), risk, `created_ms`, `deadline_ms`, state.
  Agent, reason and cwd are sanitised once on store with
  `program_status_sanitize`.
- **Risk context.** A pure classifier `src/term/command_risk.{h,c}` gives
  a level (`low`, `review`, `high`) and named flags, shown on the card and
  stored in the ledger. It reuses `paste_guard_inspect` (line breaks,
  control, bidi and invalid bytes: always `high`) and the IP-205 `redact`
  scanner (a secret in the command: `review`, and the secret is masked in
  the card). Its own patterns cover PowerShell, cmd and POSIX shells:
  recursive or forced deletes, `format`/`diskpart`, `git push --force`,
  `git reset --hard`, `git clean -fdx`, downloads piped to a shell
  (`iwr … | iex`, `curl … | sh`), elevation (`sudo`, `-Verb RunAs`),
  registry and service changes, and a `cwd` outside the origin pane's
  directory or a project workspace root. The classifier only explains; it
  never approves. Anything it cannot parse is `review`.
- **The card.** A non-modal overlay drawn in the window's style (like the
  tab menu), never `app_ask`, which blocks the main thread. It shows the
  agent, origin tab and target tab, cwd, risk level and flags, the reason,
  and the command through `paste_guard_preview`, so control and bidi
  characters appear as `^X` and `<U+XXXX>` instead of being hidden. Keys:
  `A` approve once, `S` approve this exact command in this cwd for this
  agent until the window closes, `D` deny, `Tab` next request, `G` go to
  the origin pane, Escape closes and leaves it pending. Approve keys arm
  500 ms after a card appears or changes, so typing in the terminal cannot
  run through it, and Enter alone never approves. A `high` request has no
  `S`.
- **Getting there.** A pending request raises `ATTENTION_BLOCKED` on its
  origin pane, adds an `INBOX_BLOCKED` entry, and while the window is
  unfocused sends the IP-101 desktop notification, so the amber dot,
  `next_attention` (`Ctrl+Shift+A`), the routing toast and the inbox all
  reach it with no new path. Going to a pane with a pending request opens
  its card. A new action `approval_queue` (`Ctrl+Shift+J`, in the palette)
  opens the queue: pending requests first, oldest first. A notification
  click focuses the pane and opens the card; it never approves.
- **Flow for `termica ctl approve`.** The IPC server answers one connection
  at a time and waits for the main thread, so a request never blocks it:
  1. `approval_request` (`command`, `cwd`, `shell`, `agent`, `reason`,
     `timeout_s`) returns `{ request_id }` at once.
  2. The client polls `approval_status` every 250 ms and gets `pending`,
     `approved`, `denied`, `expired` or `cancelled`, with `decided_by`
     (`user`, `session_rule`, `project_rule`, `timeout`, `queue_full`,
     `closed`).
  3. `approval_cancel` withdraws a request; only its origin pane's
     processes may cancel it.
  4. `approval_report` (`request_id`, `exit_code`, `duration_ms`) lets a
     harness record how a command it ran itself ended.
- **`termica ctl approve`.** `termica ctl approve [--cwd D] [--agent A]
  [--reason R] [--timeout S] [--json] -- <command>` wraps steps 1 and 2
  above and exits 0 approved, 1 denied, 2
  expired or cancelled, 3 when termica or IPC is unavailable. The adapter
  never maps an error to *allow*: on exit 2 or 3 it hands the decision back
  to the harness's own prompt.
- **Flow for `send_text` and `new_tab`.** With approval on, a gated call is
  queued and the IPC reply is `{ "pending": request_id }`. `termica ctl
  send-text`/`new-tab` and the MCP tools poll like `approve`, so the agent
  sees one call that returns once the user decides; denied returns an error
  naming the decision. Text without a line break is not gated but is
  recorded. A gated `\r` on its own shows the target pane's current input
  line, read from the grid as IP-102 does without `cmdline_url`. Before
  sending an approved request termica checks again that the target tab
  still exists and is not in the alternate screen or running a command; if
  it is, the request becomes `cancelled` ("target busy").
- **Expiry and cleanup.** A request expires at its deadline
  (`terminal.agent_approval_timeout`, default 120 s, 10 to 3600; a request
  may ask for less, not more). Closing its origin pane or the window
  cancels it. Session rules (`S`) live in memory only and end with the
  window; saved rules come only from project files (next item). Requests are not synced through the mux; each window keeps its
  own, like the inbox.
- **Project rules (`.termica.toml`).** Saved allow rules live in the
  IP-201 project file, so they are reviewed and trusted with the rest of
  the project. Schema version 2 adds one optional table; version 1 files
  still load, and a version 2 file on an older termica is refused as
  today. Up to 32 rules. A rule applies only to a request whose origin
  pane is in that project's workspace and whose cwd is inside the project
  folder (or the rule's `cwd`). `prefix` matches on a word boundary and
  only for a single-line command with no `;`, `&`, `|`, `` ` ``, `$(` or
  redirection; anything else needs an exact `command`. A rule never
  matches a `high` request, which always goes to the card. The trust
  prompt lists every rule, and because trust is path plus content hash, an
  edited rule asks again. A rule-approved request is recorded with
  `decided_by = "project_rule"`, the rule's number and the file's hash. A
  project file cannot turn approvals off; only the user's own
  `termica.lua` can. Example:

  ```toml
  version = 2

  [[agents.allow]]
  command = "zig build test"   # exact match
  [[agents.allow]]
  prefix = "git status"        # this command, with or without arguments
  agent  = "claude"            # optional: only this agent
  cwd    = "."                 # optional: relative, may not leave the project
  ```

- **Run ledger.** Every request and every ungated `send_text` becomes a
  ledger entry when it is decided. Each entry: `v` (1), `id`, `created`,
  `decided` (ISO 8601 UTC), `kind`, `source`, `agent`, `origin_tab`,
  `target_tab`, `cwd`, `shell`, `command` (masked by `redact` before it is
  written), `command_sha256` (of the unmasked text, so a repeat can be
  matched without keeping it), `reason`, `risk` `{ level, flags[] }`,
  `state` (`approved`, `denied`, `expired`, `cancelled`, `sent`,
  `observed`), `decided_by`, and when known `block_id`, `exit_code`,
  `duration_ms`. When an approved command runs in a termica pane with shell
  integration, the next OSC 133 C in the target pane within 10 s whose
  command matches is linked, and its 133 D fills `exit_code` and
  `duration_ms`; for a hook request they come from `approval_report`, or
  stay empty. OSC 7501 waits are `observed` entries with the app and
  message.
- **Ledger storage.** On disk by default: `agent-ledger.jsonl` in the
  config folder, one JSON object per line, appended off the UI thread
  through a 16 KiB buffer flushed at most once a second and at exit. At 4
  MiB it rotates to `agent-ledger.1.jsonl` (one old file kept), so the
  bound is about 8 MiB. `terminal.agent_ledger = false` keeps it in memory
  only (last 500 entries). A line that does not parse is skipped when
  read, never fatal.
- **Search and export.** `agent_ledger` (palette, unbound) opens a palette
  mode over the ledger, newest first, with the palette's fuzzy match and
  filters `agent:`, `state:`, `risk:`, `tab:` and `cwd:`; Enter shows the
  entry, `G` goes to its pane when it still exists. `export_agent_ledger`
  saves the ledger, or the current search result, as JSON Lines or CSV
  through `app_save_dialog`, after the IP-205 redaction preview.
- **Config.** `terminal.agent_approval` = `"ask"` (the default: gate as
  above) or `"off"` (no gating, ledger still records),
  `agent_approval_timeout`, `agent_ledger` (default `true`). The keys are
  additive, but the default changes what IPC `send_text` with `submit`
  and `new_tab` with a command do, so 0.6 ships a migration note in the
  CHANGELOG and `docs/agent-integrations.md`: agents that type into tabs
  now wait for approval, and `agent_approval = "off"` restores the old
  behaviour.
- **Lua.** `window:approval_queue()` returns pending requests as
  `{ id, kind, agent, origin_tab, target_tab, cwd, command, risk, created_ms }`;
  events `approval-requested` and `approval-decided`; `termica.agent_ledger(query, limit)`
  returns ledger entries. No decide function.
- **Integrations.** Every harness termica integrates with gets an
  adapter in 0.6, through a shared `approve` action in
  `integrations/lib/termica-agent.ps1` and `.sh`, which runs `termica ctl
  approve --json` and turns the answer into the harness's own decision.
  An adapter never turns an error or a timeout into *allow*. Where the
  harness has no way to block a tool call before it runs, the adapter
  reports the call to the ledger as `observed` and the harness keeps its
  own prompt; the adapter's README line says so.

  | Harness | Today in `integrations/` | IP-306 adapter |
  |---|---|---|
  | Claude Code | `PreToolUse`/`PostToolUse` command hooks | `PreToolUse` (matcher `Bash`) returns the decision; `PostToolUse` sends `approval_report` *(decision output assumed)* |
  | GitHub Copilot CLI | `preToolUse`/`postToolUse` command hooks | Same shape as Claude Code *(whether `preToolUse` can deny assumed)* |
  | OpenCode | Plugin: `tool.execute.before`/`after`, `permission.updated` event | `tool.execute.before` asks termica and blocks a denied call *(blocking from this hook, or a `permission` hook, assumed)* |
  | Pi | Extension: `tool_call`/`tool_result` events | `tool_call` handler asks and blocks *(that a handler can block assumed; the repo's handlers return nothing)* |
  | Oh My Pi | Extension: same events as Pi | As Pi *(same assumption)* |
  | Codex CLI | `notify` hook (after a turn) and MCP | No pre-run hook found in the repo: observe-only unless Codex offers one *(assumed)* |
  | Antigravity CLI | Launch wrapper `agy-termica.ps1`/`.sh` | Wrapper sees no tool calls: observe-only unless `agy` offers a hook *(assumed)* |

- **Manual fixture.** `tools/approval-demo.ps1` sends a low, a review and a
  high request through `termica ctl approve`, a gated `send_text`, and an
  OSC 7501 `blocked:permission` record, with pauses.

Acceptance:

- Self tests (`approvals`, `command_risk`): caps (33rd pending and 9th per
  pane are denied as queue full), expiry, cancel on pane close, session
  rule matching (exact command, cwd and agent only), the risk level and
  flags for a table of PowerShell, cmd and POSIX commands, and ledger
  lines that round-trip through the JSON parser with the secret masked.
- No IPC or MCP method changes a request's state except `approval_cancel`
  from the origin pane; a test calls each method with a pending id and the
  state stays `pending`.
- A request whose process is in pane A's job shows pane A as origin even
  when it claims pane B's `TERMICA_TAB_ID`; a request from outside
  termica says so.
- With approval on, `send_text` with `submit` from an agent pane runs
  nothing until approved; denied sends nothing and the caller gets an
  error; expired after the timeout counts as denied.
- The card shows a bidi override and a control character in a command as
  `<U+202E>` and `^X`; an approve key pressed within 500 ms of the card
  appearing does nothing.
- A pending request in a background tab gives the amber dot, the routing
  toast while focused and one desktop notification while unfocused;
  `Ctrl+Shift+A` reaches it.
- An approved command run in a shell-integrated pane gets its block's exit
  code and duration in the ledger.
- The ledger survives a restart, rotates at 4 MiB, finds an entry by
  agent, state and text, and exports JSON Lines and CSV with secrets
  masked.
- With a default config, approvals are on: a gated `send_text` waits;
  with `agent_approval = "off"` it runs as in 0.5 and is still recorded.
- Project rules: a trusted version 2 file auto-approves a matching exact
  and prefix command from a pane in its workspace; the same command from
  another workspace, with a `;` or `|`, or with `high` risk goes to the
  card; editing a rule brings back the trust prompt, which lists the
  rules; a version 1 file still loads.
- `termica ctl approve` exits 3 within 2 s when termica is not running,
  and each adapter then falls back to its harness's own prompt.
- Adapter matrix, recorded by hand with each harness's version: for every
  harness with a blocking adapter, an approved command runs, a denied one
  does not, and a stopped termica falls back to the harness's prompt; for
  observe-only harnesses, the call appears in the ledger as `observed`.
- `tools/verify-v0.4.ps1` IP-306 section drives the queue through the
  automation IPC; no throughput or idle-CPU regression (no timer runs while
  nothing is pending).

### IP-306 decisions (2026-12-14)

The user answered the spec's open questions on review; each is part of the
section above.

1. **Default:** approvals are on (`"ask"`), with a migration note.
2. **Remembered rules:** saved allow rules are configured in the
   workspace TOML (`.termica.toml`, schema version 2).
3. **Ledger:** kept on disk by default.
4. **Harnesses:** adapters for OpenCode, Codex CLI, Copilot CLI, Pi, Oh My
   Pi and Antigravity CLI as well as Claude Code.
5. **Shortcut:** `Ctrl+Shift+J` opens the queue.

### v0.6 exit criteria

- Accessibility manual matrix is recorded with the platform and screen-reader
  versions used.
- Plugin threat model and capability list are documented as an ADR.
- Remote mux uses an authenticated transport and documents its trust boundary.
- Update rollback is tested by installing the previous release after a failed
  update.

---

### IP-307 — Policy dashboard and secure input

Status: **done** on `feat/app-improvements` (2026-12-15). The IP-307
verifier section (7 cases) and one IP-303 case cover it; `--selftest`
checks that a paused cast writer drops input. User guide:
[docs/security.md](security.md).

- `policy_dashboard` opens the palette on one list: secure input, OSC 52
  clipboard reads, copy on select, OSC 9/777 and OSC 7501 notifications,
  agent approval, the IPC pipe, recording and `record_input`, project
  trust counts, and each plugin with its state and grants. Enter explains
  where a setting changes, why a plugin is blocked, forgets the current
  project's trust answer, or toggles secure input.
- `toggle_secure_input`: while on, keystrokes are left out of recordings,
  Lua key bindings do not run, plugins cannot read the terminal or receive
  events carrying its text, `read_screen` over IPC/MCP fails, and a badge
  stays on the active pane.

Acceptance: the dashboard shows the live values; with secure input on, a
recording started then leaves keystrokes out, `read_screen` and a Lua key
binding are refused, a plugin's terminal read fails; turning it off
restores all of them.

### IP-307 decisions (2026-12-15)

1. **Read-only dashboard:** the settings stay in `termica.lua` (one source
   of truth, live reload); the dashboard shows them and says which key to
   change, rather than writing overrides.
2. **Secure input is explicit and per window:** no automatic detection
   (ConPTY gives no reliable "echo off" signal); never saved, so it cannot
   stay on unnoticed across restarts. The badge is drawn on the active pane
   like the REC badge.
3. **What it pauses** is everything in termica that could capture what you
   type or read it back: recording input, Lua key bindings, plugin terminal
   reads and text-carrying events, and IPC screen reads. It does not change
   what the program in the pane receives and is not an OS keyboard guard.
4. Policy values are in `automation_state.policy`.
## 8b. v0.7 — Devices and appearance

Released 2026-12-22. These items came from use, not from the original plan, so
they have no separate specs; the documents named here describe them.

| ID | Item | Documented in |
|---|---|---|
| IP-401 | Serial consoles (`termica.serial`, `serial_console.lua`) | [scripting.md](scripting.md#serial-consoles-termicaserial), ADR-034 |
| IP-402 | Window background image (`window.background_image`) | [configuration.md](configuration.md) |
| IP-403 | Tab shape, window padding and a tab bar that blends with the backdrop | [configuration.md](configuration.md) |
| IP-404 | Idle times for overlay hooks and the Matrix screensaver module | [scripting.md](scripting.md) |

Not done: a check of unplugging a real serial device, and serial consoles in
mux sessions.

---

## 9. v1.0 — Stable

`v1.0` is a quality statement, not a feature theme.

- The configuration schema is frozen and documented. Breaking changes require
  a major version.
- Every P0/P1 item in this plan is closed or explicitly deferred with a
  written decision.
- No known crash bugs; open issues are triaged.
- The release gates below pass on a clean Windows 11 machine. Whether
  Windows 10, Linux and macOS are supported at `v1.0` is decided by a plan
  revision before the `v1.0` gate (section 2.1).
- Migration guidance exists for every deprecated key and action.
- The split decision is recorded: native panes are the recommendation, or the
  docs clearly direct users to tmux/zellij for a specific workflow.

---

## 10. Definition of done

A work item is done only when all of the following are true:

0. **Spec:** a P0 or P1 item has a design and acceptance section in this plan
   before work starts. A one-line table entry is enough only for P2/P3.
1. **Behavior:** implemented and verified on Windows 11. Code for deferred
   platforms (section 2.1) keeps its platform branches but is not gated;
   known gaps there are documented.
2. **Tests:** a `--selftest` check for pure/model logic; a window, platform, or
   manual check for UI and OS behavior.
3. **Safety:** untrusted text is sanitized, destructive actions are confirmed,
   and no new implicit network/clipboard/process access is introduced.
4. **Performance:** no regression beyond the budget in section 11; memory is
   bounded and released on pane/tab close.
5. **Docs:** README feature table, configuration reference, scripting API,
   troubleshooting, and relevant ADR are updated.
6. **Build:** no new warnings; `zig build test`, window tests, and the sanitizer
   self test pass.
7. **Review:** the change is isolated enough to review and revert.

## 11. Release gates and budgets

### Gates

| Gate | Requirement |
|---|---|
| Build | `zig build` clean under `-Wall -Wextra -pedantic` for Termica sources. |
| Tests | `zig build test` and `zig build window-test` pass. |
| Sanitizers | `zig build test -Dsanitize=true -Doptimize=Debug` reports 0 failures and no UBSan messages. The two from vendored SDL_ttf (`SDL_ttf.c:1291`, `SDL_ttf.c:467`) are fixed by backporting upstream commits through `build-support/graphics/patches/` (2026-12-21). |
| Self test | New features have named checks; release build reports no failures. |
| Packaging | `scripts/package.ps1` staged folder passes the full self test. |
| Docs | `python tools/generate-reference.py --check` passes; no stale key/action docs. |
| Platform | Windows 11 required. Windows 10, Linux and macOS are deferred (section 2.1) and not gated. |

Every item runs the Build, Tests, Sanitizers and Docs gates before it merges;
Packaging runs once per release.

### Budgets

These are targets to validate during implementation, not measurements yet.

- The `docs/perf.md` numbers are single samples, so run-to-run noise may
  exceed the 5% throughput budget. Before IP-102 lands, record at least five
  runs of each workload and use the median as the baseline.
- The **reference machine** is the Windows 11 development machine whose
  hardware is recorded in `docs/perf.md` with that baseline. Budgets are
  checked on it, not on CI runners.

| Area | Budget |
|---|---|
| Input-to-render | No regression against the current frame-time baseline. |
| Throughput | `cat` and `yes` within 5% of the current `docs/perf.md` numbers. |
| Idle CPU | No wakeups added when no command, animation, or status is active. |
| Palette | Open under 50 ms with 1,000 entries on the reference machine. |
| Program status | 256 records per pane maximum; O(1) update and bounded memory. |
| Command blocks | Bounded per-pane ring; no full-scrollback rescan on every output chunk. |
| Recording | No dropped input; disk writes off the UI thread. |

## 12. Versioning and branching

### Product versions

Termica uses semantic versioning:

- **Major** (`1.0.0`): breaking configuration or behavior changes.
- **Minor** (`0.4.0`): new features, backward-compatible config additions.
- **Patch** (`0.3.2`): fixes and hardening only.

Before `v1.0`, a minor release may deprecate a key, but it must keep an alias
and emit a migration note. A key is never silently reinterpreted.

### Plan versions

- Plan `1.0` is this document.
- Plan `1.1` refines items without changing the release sequence.
- Plan `2.0` changes the milestone scope or ordering.
- Every revision adds a row to the revision table and updates the date.

### Branches and commits

- **Main branch:** `main` holds this plan and all finished items; plan
  revisions are committed there directly. Until 2026-12-21 the work went
  through an integration branch, `feat/app-improvements` (named
  `docs/improvements-plan` until 2026-12-14); it was fast-forwarded into
  `main` and deleted, so "done on `feat/app-improvements`" in the items
  above now means on `main`. The remote keeps only `main`.
- **Item branches:** one per item, named `feat/ip-101-program-status` or
  `fix/ip-001-paste-guard`, branched from `main`. When the per-item gates
  (section 11) pass, the item merges back with `--no-ff`, `main` is pushed,
  and the item branch is deleted locally and remotely.
- **Releases:** when a milestone's items are done and the full release
  gates pass, a `release: <version>` commit on `main` bumps `.version` in
  `build.zig.zon` and dates the CHANGELOG section. The release `v<version>`
  is then published from that commit as AGENTS.md describes (Linux packages
  from the build host; Windows zips from `.github/workflows/release.yml`,
  which runs only when started by hand).- Release stabilization: `release/v0.4`, with only fixes and docs.
- Commit prefixes follow the existing history: `feat(ip-101): ...`,
  `fix(ip-001): ...`, `docs: ...`, `test: ...`, `refactor: ...`.

The **Status** column in this plan is the record of progress. Issues are
optional; when one exists it carries the item's ID, priority, milestone,
acceptance signal, dependencies, and docs checklist.

## 13. Metrics and feedback

Termica does not add telemetry by default. Progress is judged from:

- Release gate results and self-test coverage.
- The dogfood log and issue labels (`regression`, `p0`, `workflow`).
- Manual timings recorded in `docs/perf.md`.
- Accessibility and platform checklists.
- Opt-in user reports, never silent collection.

Leading indicators for this plan:

- Number of commands with a usable block after shell-integration setup.
- Percentage of actions reachable from the palette.
- Number of P0/P1 items closed per milestone.
- Paste-guard and close-confirmation overrides (should be rare in dogfooding),
  counted by hand in the dogfood log; nothing is collected automatically.

## 14. Risks and mitigations

| Risk | Impact | Mitigation |
|---|---|---|
| OSC 7501 adoption is slow | Program-status UI looks empty. | Ship adapters in `integrations/`; make the status bus useful for OSC 9;4 and semantic prompts too. |
| OSC 133 reflow invalidates rows | Command blocks misalign after resize. | Store stable row references where possible; invalidate safely; self-test split writes and resize. |
| Palette scope grows without bound | Slow, undiscoverable, hard to test. | Fixed core sources, Lua registration, 1,000-entry latency test, clear prefixes. |
| Path detection opens something unexpected | Security and trust regression. | Existence checks, local-only default, no auto-open, explicit editor command, deny network paths. |
| Accessibility is deferred too long | Product remains unusable for some users. | Make IP-301 P1 in `v0.6`; build keyboard-first features in `v0.4` so the foundation exists. |
| Plugin capabilities are too coarse | Users grant more access than intended. | Start with explicit filesystem roots, network hosts, and process spawn; re-approve on manifest changes. |
| Multi-window refactor destabilizes input | Crashes or cross-window state bugs. | Keep IP-206 P2; land after tab/pane model tests and with a dedicated review. |
| Deferred platforms drift while ungated | POSIX code stops compiling or Windows 10 regresses unnoticed; catching up later costs more. | Keep platform branches in new code; when a platform is re-enabled, the plan revision lists the catch-up work before new features. |
| Project config becomes an execution vector | Arbitrary code runs on `cd`. | Declarative TOML only; explicit trust prompt; no project Lua; startup commands confirmed. |

## 15. Non-goals and deferred work

These are intentionally outside this plan:

- **Sixel:** blocked on `libghostty-vt` parsing; do not add a second parser.
- **Process restore in saved sessions:** use the live mux daemon instead.
- **A new VT parser:** the Ghostty core is the parser; surface its data.
- **Arbitrary project Lua:** project files stay declarative unless a future
  trusted-sandbox design lands.
- **Quake-style drop-down mode:** already in the backlog; revisit after `v0.5`
  if window management work lands.
- **Full IME preedit reflow:** tracked in the existing backlog; not a release
  gate for this plan.
- **Built-in AI command execution:** Termica integrates agents; it should not
  silently execute model output. Approval and redaction come first.

## 16. Immediate next actions

Done: IP-001, IP-002 and IP-003 are merged into `docs/improvements-plan`.

1. Finish `v0.3.x`: IP-004, then IP-005, IP-006, IP-008 and IP-007. Write
   the design and acceptance sections for IP-004–IP-006 and IP-008 before
   starting each (section 10, rule 0).
2. Build IP-006's attention model so IP-101 and IP-108 can extend it.
3. When `v0.3.x` is complete, run the full release gates on Windows 11 and
   open one pull request from `docs/improvements-plan` to `main`.
4. Record a five-run perf baseline and the reference machine in
   `docs/perf.md` before IP-102.
5. Prototype IP-101 and IP-102 behind a config flag, with self tests, before
   building UI polish.
6. Build IP-103 as the single entry point for the `v0.4` features; do not add
   a second launcher.
7. ~~Add a CI release job~~ Done: `release.yml` builds, self-tests and
   publishes the zips. IP-305 still needs code signing on top of it.
8. Review this plan after the `v0.4` gate and revise it to `1.2`, including
   whether to move a minimal UI Automation text provider ahead of `v0.6`.
