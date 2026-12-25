# Changelog

Release packages for Windows 11 (x64 and arm64) and Linux arm64 (.deb and
.tar.gz) are attached to each
[GitHub release](https://github.com/peniel-r/termica/releases). The version
comes from `.version` in `build.zig.zon`.

## Unreleased

### Changed

- The Matrix screensaver module falls like `cmatrix`: streams of random length
  grow, drop and slide off the bottom, several to a column. A `spacing` option
  sets how dense they are. It now starts after a time without keyboard or mouse
  input even while a program is printing, and covers the terminal completely;
  it no longer waits for output to stop. The installer keeps an existing
  `modules/screensaver.lua`; delete that file before installing to get this one.

### Fixed

- A Lua loop around `pcall` or a coroutine could catch the time limit's error
  and freeze the window, also from a sandboxed plugin. Catching the error no
  longer lifts the limit. A plugin's event handler that runs out of time is
  switched off without stopping other handlers.
- An `xpcall` handler, a `__close` handler in `coroutine.wrap` or nested
  coroutines could still outlast the time limit and freeze the window.

## 0.7.0 — 2026-12-22

### Added

- Configurable window image backdrop via `config.window.background_image` in
  `termica.lua` (path string or table with `path`, `opacity`, `fit`
  `cover`/`contain`/`stretch`/`tile`/`center`, and `align_x`/`align_y`),
  clipped cleanly to custom squircle window corners, live-reloaded on file
  changes, and automatically disabled in high-contrast mode.
- `config.window.tab_shape = "squircle"` draws tabs as rounded pills that
  match the window corners; `"rect"` (the default) keeps flat tabs. Liquid
  Glass backdrops always use capsules.
- `config.window.padding` sets the window insets: one number for all sides or
  a table with `left`, `right`, `top` and `bottom` (0 to 64). The tab bar, top
  bar, status bar and terminal share the left and right insets, so they line
  up.
- Lua Matrix screensaver module (`examples/modules/screensaver.lua`)
  with configurable timeout and Matrix colors. It activates only after both
  keyboard/mouse inactivity and active-grid inactivity. The starter
  `termica.lua` that a new Windows install gets turns it on after 5 minutes;
  remove its `require` line to turn it off. Existing configs do not change.
- Overlay and background hooks get `ctx.idle_ms`, `ctx.input_idle_ms` and
  `ctx.grid_idle_ms`: the time since the last input or output, the last input,
  and the last output.
- Serial consoles: open COM ports and tty devices in a tab, as in PuTTY or
  Tera Term. The Lua module `examples/modules/serial_console.lua` adds a panel
  (`Ctrl+Shift+L`) and command palette entries to pick a port, save device
  profiles, change speed, framing, flow control, line endings and echo while
  connected, send a break, and drive DTR/RTS. An unplugged device keeps its
  tab; Enter reconnects. Scripts can use the new `termica.serial` functions.

### Changed

- The tab bar blends with the `panel`, `mica`, `mica_alt` and `acrylic`
  backdrops instead of lying under a white wash, and the line below it is gone.

### Fixed

- The tab bar no longer paints square corners over the window's rounded top
  corners.
- Text rendering no longer does pointer arithmetic on the missing bitmap of
  an empty glyph or reads colour (emoji) glyphs through misaligned pointers:
  two upstream SDL_ttf fixes not yet in an SDL_ttf release are applied to the
  vendored 3.2.2 at build time. The sanitizer build now reports nothing.
- Answer XTWINOPS size queries (`CSI 14/16/18/19 t`) and mode `2048` in-band
  size reports by registering `GHOSTTY_TERMINAL_OPT_SIZE` in `term.c`,
  unblocking TUI programs (such as `kew`) that wait for pixel-size replies on
  startup.
- Implement per-codepoint system font fallback on Windows via DirectWrite
  (`IDWriteFontFallback::MapCharacters`), so missing script glyphs outside the
  default fallback list resolve automatically like on Linux and macOS.

## 0.6.0 — 2026-12-16

### Added

- Remote mux over SSH (IP-304). `termica mux attach --ssh HOST [SESSION]`
  attaches a window to a mux session on another machine through your
  OpenSSH client (keys or an agent; nothing new listens on the network),
  and `termica mux ls --ssh HOST` lists them. **Browse SSH hosts**
  (`ssh_hosts`) lists the hosts in `~/.ssh/config`: Enter opens an SSH
  tab, Ctrl+Enter attaches to the host's `default` session. See
  `docs/multiplexer.md`.
- Security and privacy dashboard (IP-307). `policy_dashboard` in the
  palette lists what programs, agents and plugins may do: OSC 52
  clipboard reads, copy on select, notifications, agent approval, the IPC
  pipe, recording, project trust and each plugin's grants, with where to
  change each. `toggle_secure_input` is for typing secrets: while it is on,
  keystrokes are left out of recordings, Lua key bindings, plugins and
  IPC `read_screen` cannot see the terminal, and a badge shows it. See
  `docs/security.md`.
- Plugins (IP-303). `termica plugin install PATH` (or `--from https://…zip
  --sha256 HEX`) shows the capabilities a plugin asks for in its
  `plugin.toml` (terminal read/write, process, clipboard, notifications,
  filesystem roots, network hosts) and installs it only with `--grant`.
  `plugins/plugins.lock` pins each plugin's files by SHA-256; an edited
  plugin, a missing grant or a hand-copied folder does not run. Plugins run
  in a Lua sandbox where anything not granted fails with an error naming
  the capability; their palette commands are prefixed with the plugin name
  and their event handlers run beside `termica.lua`'s own. `list`, `grant`,
  `revoke`, `enable`, `disable`, `uninstall` and `rollback` manage them,
  and a running termica reloads after each change. See `docs/plugins.md`.
- Signed updates and rollback (IP-305). `termica update check` and
  `termica update apply` fetch a release only when you run them, verify
  the ECDSA P-256 signature of its `SHA256SUMS` with the key built into
  termica and the zip's SHA-256 against it, then stage it next to the
  install folder and swap it in while termica keeps running.
  `termica update rollback` returns to the previous version (and back);
  `termica update status` shows both. `--version` picks a release,
  `--from` reads one from another https URL or a folder. See
  `docs/updating.md`.
- Releases carry `SHA256SUMS` and, when the repository has the
  `TERMICA_UPDATE_SIGNING_KEY` secret, `SHA256SUMS.sig`.
  `tools/update-signing-key.ps1` makes the key pair and signs locally.

- Screen reader support (IP-301). termica exposes the active pane to UI
  Automation as a document, so NVDA, Narrator and JAWS can review the
  visible screen by character, word and line, with the terminal cursor as
  the caret (the copy-mode cursor and selection in copy mode). New output
  and the next prompt are announced as they appear, without the line you
  are typing on; toasts are announced; the command palette, tab menu,
  copy mode, hints, find bar and approval card announce their focused item.
- High contrast: `window.high_contrast` (`"auto"` by default) follows the
  Windows contrast themes with their colours and an opaque window; `true`
  forces a built-in white-on-black scheme. Reduced motion:
  `window.reduced_motion` (`"auto"` follows Windows "Animation effects")
  stops cursor animation and effects, blinking, the status marquee,
  animated images and the live Liquid Glass backdrop. The palette commands
  `toggle_high_contrast` and `toggle_reduced_motion` remember the choice.
  See `docs/accessibility.md`.

- Localization (IP-302). Menus, dialogs, toasts, the command palette, the
  tab menu, the approval card and queue, the paste review and the close
  confirmation now appear in your language. English and Spanish are built
  in. The new `window.language` setting is `"auto"` by default, which
  follows the Windows display language; set it to a tag such as `"es"`
  (`"es-MX"` also works). `TERMICA_LANGUAGE` overrides it for one launch.
- User translations: a gettext `.po` file at
  `<config>/locales/<language>.po` adds a language or overrides built-in
  entries. termica drops any entry whose `%` conversions differ from the
  English text, so a catalog cannot change how a message is formatted.
  The release zip ships `locales/termica.pot` as a template. See
  `docs/localization.md`.
- In Lua, `termica.language()` returns the language and `termica.tr(text)`
  translates a chrome string. `automation_state` reports `language`.
- `scripts/package-linux.sh` turns a staged Linux release build into a
  `.deb` and a portable `.tar.gz` (arm64 or amd64), each with a `.sha256`.
  With `--publish` it uploads them to the GitHub release. See
  `docs/building.md`.
- Releases now include Linux arm64 packages (`.deb` and `.tar.gz`).

### Changed

- Configuration errors, command-line output and IPC replies stay in
  English, as they name config keys and are read by scripts.
- Releases are built on the project's Linux build host. GitHub Actions no
  longer builds on push or pull request; the Windows zips come from a
  Release workflow run started by hand. `AGENTS.md` describes the flow.

### Fixed

- The Linux build compiles and links again: four sources now request the
  POSIX declarations they use under strict C23, the POSIX hyperlink self
  test no longer defines `hyperlink_line_at` twice, and the notification
  shortcut self test has a stub on Linux and macOS.

## 0.5.3 — 2026-12-15

### Added

- Agent approval queue and run ledger (IP-306). Agents now ask before
  termica runs a command for them: IPC and MCP `send_text` with a line
  break and `new_tab` with a command wait on a card in the window, and
  harness hooks ask through the new `termica ctl approve` (exit 0
  approved, 1 denied, 2 expired or cancelled, 3 termica unavailable or
  approvals off) or `termica ctl hook`. Only keys in the window decide:
  `A` approve, `S` approve this command for the session, `D` deny, `G` go
  to the pane, `Tab` next; the keys arm 500 ms after the card appears. The
  card shows the agent, origin and target tab, folder, a risk level with
  its reasons, and the command with control and bidi characters made
  visible. `Ctrl+Shift+J` (`approval_queue`) lists pending requests.
- Run ledger: every request, decision and ungated `send_text` is kept in
  `agent-ledger.jsonl` in the config folder (rotates at 4 MiB, secrets
  masked), with the exit code and duration of approved commands where
  known. `agent_ledger` searches it in the palette (`agent:`, `state:`,
  `risk:`, `tab:`, `cwd:`) and `export_agent_ledger` saves JSON Lines or
  CSV.
- New settings `terminal.agent_approval` (`"ask"`, default, or `"off"`),
  `terminal.agent_approval_timeout` (default 120 s) and
  `terminal.agent_ledger` (default `true`).
- Project files (`.termica.toml`) version 2 accept `[[agents.allow]]`
  rules that approve an exact command or a simple command prefix from
  panes in that project. Version 1 files still load.
- Lua: `window:approval_queue()`, `termica.agent_ledger(query, limit)`,
  and the `approval-requested` and `approval-decided` events.
- Approval adapters for Claude Code, Copilot CLI, Codex, Antigravity CLI,
  OpenCode, Pi and Oh My Pi in `integrations/`, and
  `tools/approval-demo.ps1`.

### Changed

- **Migration:** with the default `terminal.agent_approval = "ask"`, an
  agent that types a command into a tab through `termica ctl send-text`,
  `new-tab` or the MCP tools now waits until you approve it in the window.
  Set `config.terminal.agent_approval = "off"` to get the 0.5 behaviour
  back; calls are still recorded in the ledger.

## 0.5.2 — 2026-12-14

Fixes from the 0.5.0 user verification, and the kit used for it. Command
blocks on screen are now off by default (see Changed).

### Added

- User verification kit (`tools/user-verification`): one command creates an
  isolated sandbox, runs the self tests and the end-to-end verifier, and
  writes a checklist of every 0.5.0 feature with its tier (core or
  additional), how to enable it, the automated results and the manual steps.
  `tools/verify-v0.4.ps1` now also writes `results.json`. `-Review` lists
  what is still open in a checklist you filled in.
- Ctrl+click on a file with no app registered for its type opens the
  Windows "Open with" dialog instead of only showing an error.
- A window attached to a mux session that ends (for example after
  `termica mux kill`) says so before it closes, instead of vanishing.

### Changed

- Command blocks on screen are now opt-in: `config.terminal.command_blocks`
  (default `false`) shows the coloured bar beside each command, the hover
  buttons and folding. Prompt jumps, `copy_last_*`, `rerun_last_command`,
  `pane:blocks()` and the `command-finished` event work either way.

### Fixed

- Messages from two termica processes sharing a console (a window and
  `termica mux kill`) no longer interleave letter by letter: console output
  is buffered and written out whole.
- termica no longer sends its stderr to the console when the program that
  started it redirected stderr but not stdout.

## 0.5.1 — 2026-12-13

### Fixed

- Windows showed termica as "termica notifications" in the taskbar and
  Task Manager. Desktop notifications need a Start menu shortcut that
  carries termica's app ID, and termica created a second one with that
  name. It now gives the app ID to the `termica` shortcut instead (the
  installer's, keeping its target, or a new one) and removes the old
  "termica notifications" shortcut. A shortcut that points at another
  termica.exe is only retargeted once that exe is gone, so a second build
  no longer takes over the installed one's shortcut.

## 0.5.0 — 2026-12-13

The v0.4 (agents and navigation) and v0.5 (workspaces) items of the
improvements plan. 0.4 was not released on its own. Multi-window tabs
(IP-206) and remote observers (IP-207) are not in this release.

### Added

- Program status (IP-101, OSC 7501). Build tools and coding agents can
  report what they are doing. A program waiting for you gives its tab an
  amber dot, the most urgent badge; failed and finished work give red and
  green ones. Working and blocked reports fill the tab's progress bar and
  the taskbar button, and `$program_status` (in the default status bar)
  shows the most urgent one as `app: message`. While the window is not
  focused, blocked and error reports show a desktop notification naming the
  tab (`terminal.program_status_notifications = false` turns it off). Lua:
  `termica.on("program-status-changed", ...)` and `pane:program_status()`.
  `tools/program-status-demo.ps1` shows every state. Common programs show a
  Nerd Font icon instead of their name (set your own with
  `config.program_status.icons`), and messages longer than
  `config.program_status.width` (32 columns) scroll from right to left
  (`marquee = false` cuts them instead).
- Agent attention routing (IP-108). `Ctrl+Shift+A` now goes to the most
  urgent pane first (a program waiting for you, then a failure, then a
  notification, a bell, a finished command), oldest first within each; with
  nothing pending it cycles through panes whose program is still waiting.
  While the window is focused, a program in another tab that starts waiting
  shows a toast naming the tab and the chord. Clicking a desktop
  notification brings termica forward on the pane that sent it. Lua:
  `window:pending_attention()`.
- Command palette (IP-103). `Ctrl+Shift+P` (`command_palette`) opens a
  searchable list of every action (with its shortcut), Lua commands, themes,
  shells for a new tab, open tabs, workspaces and the last 20 folders your
  shell reported. Letters match in order anywhere in a name, so `splrig`
  finds *Split pane right*; what you used recently comes first. Start the
  query with `>` for actions, `#` for themes, `@` for tabs, workspaces and
  shells, or `/` for folders. Lua: `termica.palette.register{ label = ...,
  detail = ..., action = function(window, pane) ... end }`.
- File path links (IP-104). Ctrl+click a file path in the terminal to open
  it: `src/main.c:12:5`, `main.c(7,3)` (MSVC), `"C:\a b\run.py", line 9`
  (Python), `~/x`, `.\x` and paths with spaces. Relative paths are read from
  the shell's folder (OSC 7). Files open in `config.editor.command` (an
  argument list with `{path}`, `{line}` and `{column}`), else in VS Code at
  the line when it is installed, else in their default app. Folders open in
  the file manager. Network (`\\server\share`) and device paths are refused,
  and so are programs and scripts unless an editor is set; a toast says why.
- Recording and export (IP-205). `Ctrl+Shift+Alt+R` (`toggle_recording`)
  records the active pane as an asciinema v2 cast, with a REC badge on the
  pane; keystrokes only with `terminal.record_input = true`.
  `Ctrl+Shift+Alt+S` (`save_screen`) saves the visible screen as text,
  HTML or a PNG. Before a recording or an export is written, likely
  secrets (API keys, tokens, private keys, passwords) are listed and can
  be redacted. See [docs/troubleshooting.md](docs/troubleshooting.md).
- Notification inbox (IP-203). `Ctrl+Shift+I` (`notification_inbox`)
  lists the notifications panes raised (OSC 9 / OSC 777, and blocked or
  failed program status), newest first, with read/unread state per tab.
  Enter goes to the pane that sent one; Delete, `Ctrl+R` and
  `Ctrl+Delete` dismiss, mark all read and clear. Viewing a pane marks
  its entries read. See [docs/troubleshooting.md](docs/troubleshooting.md).
- Layout autosave and attach on launch (IP-204), both opt-in. With
  `terminal.autosave = true`, termica saves the window's layout while it
  runs and when it closes, and the next plain launch restores it with new
  shells; closing the last tab deletes the save, and only one window saves
  at a time. `terminal.attach = "name"` attaches to that mux session on
  launch when it is running. `termica --fresh` skips both once. See
  [docs/multiplexer.md](docs/multiplexer.md#autosave-and-attach-on-launch).
- Tab and pane UX (IP-202). Tabs can be renamed in place (double-click or
  `rename_tab`), coloured, given an icon, pinned (compact, at the left,
  kept by *Close other tabs*), reordered by dragging or
  `move_tab_left`/`move_tab_right`, and moved to another workspace, from a
  right-click menu that also works from the keyboard (`tab_menu`). Panes
  can move to a new tab, the next or previous tab, or the next workspace,
  keeping their shell; `rotate_panes` and `equalize_panes` rearrange them;
  `layout_grid`, `layout_main_stack` and `layout_columns` apply presets,
  and `save_layout_preset` saves your own to `layout_presets.toml`. A tab
  running a command shows a ring. Tab names, colours, icons and pins are
  kept by saved sessions, reopened tabs and mux sessions. See
  [docs/tabs-and-panes.md](docs/tabs-and-panes.md).
- Project workspaces (IP-201). A `.termica.toml` in a project folder
  describes its tabs and splits (each with a folder and an optional startup
  command), environment variables and a theme. When a pane enters the
  folder, termica shows everything the file would do and asks first; a
  trusted project opens as its own workspace, and entering it again
  switches back. Trust is tied to the file's content, so a changed file
  asks again; "Trust folder and below" covers subfolders. Mistakes in the
  file show as a notification and never block anything. Answers live in
  `trusted_projects.toml`; `revoke_project_trust` forgets the current
  project's. See [docs/projects.md](docs/projects.md).
- Command blocks (IP-102). With shell integration, every command becomes a
  block: a thin bar left of the prompt shows whether it is running (blue),
  succeeded (green) or failed (red). Hovering a block shows buttons to copy
  its command, its output or both, run it again, or fold its output into
  one summary row (`▸ 12 lines · exit 0 · 1.4 s`; click it to unfold).
  New actions: `copy_last_command`, `copy_last_output`, `copy_last_failure`
  (the last failed command with its output), `rerun_last_command` (refused
  while a command runs, on a full-screen program, or for a command longer
  than 1 KiB; several lines go through the paste confirmation),
  `fold_successful`, `unfold_all`, and `prev_prompt`/`next_prompt`
  (`Ctrl+Alt+PageUp`/`PageDown`). Copied output never includes the prompt or
  the command line. Lua: `pane:blocks()` and
  `termica.on("command-finished", function(window, pane, block) ... end)`.
  The PowerShell integration now sends the command line with OSC 133 `C`
  (`cmdline_url`); other shells' commands are read from the screen.
- Copy mode and hints (IP-105). `Ctrl+Shift+X` (`copy_mode`) puts a cursor
  on the screen, scrollback included, that moves with vi keys: `h j k l`,
  `w b e`, `0 ^ $`, `gg G`, `H M L`, `Ctrl+U`/`Ctrl+D`, a count prefix,
  `[` `]` for the previous and next prompt, `/` to search and `n` `N` to
  move between matches. `v`, `V` and `Ctrl+V` select characters, lines or a
  block; `y` or Enter copies and leaves (`y` alone copies the line);
  Escape leaves. `Ctrl+Shift+Space` (`hints`) labels the links, file paths,
  git hashes, UUIDs and IP addresses on screen with home-row letters: type
  a label to copy it, or type it in capitals to open the link or file.
- Automation for testing (opt-in): with `TERMICA_AUTOMATION=1` in its
  environment, termica accepts `automation_*` IPC methods that send keys and
  pointer events through the normal input path, report UI state and save
  screenshots. `tools/verify-v0.4.ps1` uses them to check every v0.4
  feature in an isolated window and writes an HTML report.

### Changed

- The mux protocol is now version 3 (IP-202). A mux daemon started by an
  older termica must be stopped (`termica mux kill <name>`) before a new
  client can attach to it. Saved sessions from older versions still load.

### Fixed

- The release zip and the installed folder now include the shell integration
  scripts (`shell\termica-pwsh.ps1`, bash and zsh). After installing, add
  `. "$env:LOCALAPPDATA\Programs\termica\shell\termica-pwsh.ps1"` to your
  PowerShell profile; before, the scripts were only in the source tree.
- A command that started and finished within one batch of output (a fast
  command) raised no done or failed attention.
- A self test of ConPTY output backpressure gave up after 5 s, which a cold
  CI runner can need just to start PowerShell; it now waits up to 20 s.

## 0.3.3 — 2026-12-12

Completes the v0.3.x items of `docs/improvements-plan.md`.

### Added

- Save or copy a pane's scrollback (IP-008). `Ctrl+Shift+S` saves the whole
  buffer as text or as an HTML page with colours; `Ctrl+Shift+Alt+C` copies
  it, with an HTML version on Windows for rich editors. Lua:
  `pane:export_text{format, scope}`, `act.SaveScrollback`,
  `act.CopyScrollback`.
- Follow the system appearance and pick themes (IP-007).
  `config.theme = { light = "...", dark = "..." }` switches with the Windows
  app mode, live. `Ctrl+Shift+Alt+P` opens a theme picker with colour
  swatches that previews as you move. Lua: `termica.list_themes()`,
  `termica.preview_theme(name)`, `termica.get_appearance()`,
  `act.ThemePicker`.

### Fixed

- The PowerShell integration reported the previous program's exit code for
  later commands, so a command after a failure showed as failed.
- OSC 9;4 progress left behind by a finished command no longer stays on the
  tab bar and taskbar.
- A Lua callback that declared fewer parameters than termica passes (for
  example a status-bar `update` function) could let termica write to freed
  memory after the call.

## 0.3.2 — 2026-12-12

First published release. Items refer to `docs/improvements-plan.md`.

### Added

- **Paste safety gate (IP-001):** pastes with line breaks (without bracketed
  paste), control or text-direction characters, or an end-of-paste marker
  show a preview with Paste / Paste and run / Cancel.
- **Close confirmation and reopen closed tab (IP-002):** closing a tab, pane
  or window with a running command asks first. `Ctrl+Shift+Alt+T` reopens
  the last 10 closed tabs with their splits, titles, folders and programs.
- **`termica doctor` (IP-003):** one command reports configuration, shell,
  shell integration, ConPTY, fonts, backdrop and policy status, with user
  details redacted so the output can go into a bug report.
- **Drag and drop (IP-004):** dropped files and folders are inserted as
  paths quoted for the pane's shell (PowerShell, cmd, bash/zsh/fish, Git
  Bash, WSL). `Ctrl`+drop opens a tab in the folder.
- **Duplicate tab and new tab here (IP-005):** `Ctrl+Shift+D` opens a tab
  next to the current one running the same program in the same folder;
  `new_tab_here` (unbound) opens the configured shell there.
- **Attention badges (IP-006):** background tabs show a dot for a failed or
  finished command, a bell or a notification, and a bar for OSC 9;4
  progress. `Ctrl+Shift+A` jumps to the pane that has waited longest.
- **Pane shortcuts:** `Ctrl+Shift+→`/`↓` split, `Alt+Shift+Arrow` moves
  focus, `Ctrl+Alt+Shift+Arrow` resizes.
- Lua: `act.DuplicateTab`, `act.NewTabHere`, `act.NextAttention`,
  `pane:attention()`, and an `attention` field for tab titles and tab lists.

### Changed

- Line scrolling moved from `Ctrl+Shift+↑`/`↓` to `Ctrl+Shift+PgUp`/`PgDn`.
  If your config binds `Ctrl+Shift+D` or the new pane chords to something
  else, your binding still wins.
- A bell in a background tab no longer flashes later when that tab is
  focused; it marks the tab instead.

### Fixed

- A selection no longer stays highlighted over different text when a
  mouse-tracking program (for example Claude Code) scrolls with the wheel.

### Build and release

- GitHub Actions builds, self-tests and packages x64 and arm64 zips on every
  push and pull request, and publishes a release when `main` gets a new
  version.
