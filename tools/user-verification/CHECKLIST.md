# termica 0.7.0 — user verification checklist

Blank template. Run `pwsh -File tools\user-verification\Invoke-UserVerification.ps1` to get a copy with the automated boxes ticked from a real run (it lands in the sandbox's `results` folder).

## How to use this checklist

1. Run the automated part once (it creates the sandbox, runs the self tests and the end-to-end verifier, and writes this file with the automated boxes ticked).
2. Start the sandbox termica with `Start-Termica.cmd` (or `Start-Termica.ps1`) in the sandbox folder. It uses its own config folder (`appdata`), so your own termica settings, sessions and trust answers are not touched.
3. Work through each feature's **Manual steps**: do what the step says, compare with **Expect**, tick the box. Write anything odd under **Notes**.
4. Tick **Accepted** for each feature and sign off at the end.

**Tier** says whether a feature is *Core* (on by default, nothing to configure) or *Additional* (off by default, or invoked on demand from the command palette or CLI; the step says how). The sandbox profile `all` turns every additional `termica.lua` feature on; profile `core` leaves them off so you test the defaults.

## Summary

| ID | Feature | Release | Tier | How to enable | Automated | Manual | Accepted |
| --- | --- | --- | --- | --- | --- | --- | --- |
| IP-101 | Program status (OSC 7501) | 0.4 | Core | nothing (default) | self tests only | 5 steps | [ ] |
| IP-102 | Command blocks (OSC 133) | 0.4 | Additional | termica.lua | 16 checks | 6 steps | [ ] |
| IP-103 | Command palette | 0.4 | Core | nothing (default) | 11 checks | 5 steps | [ ] |
| IP-104 | File-path links | 0.4 | Core | nothing (default) | 6 checks | 6 steps | [ ] |
| IP-105 | Keyboard copy mode and hints | 0.4 | Core | nothing (default) | 10 checks | 5 steps | [ ] |
| IP-108 | Agent attention routing | 0.4 | Core | nothing (default) | 7 checks | 4 steps | [ ] |
| IP-201 | Project workspaces (.termica.toml) | 0.5 | Core | nothing (default) | 13 checks | 6 steps | [ ] |
| IP-202 | Tab and pane UX | 0.5 | Core | nothing (default) | 18 checks | 7 steps | [ ] |
| IP-203 | Notification inbox | 0.5 | Core | nothing (default) | 8 checks | 5 steps | [ ] |
| IP-204 | Layout autosave and attach on launch | 0.5 | Additional | termica.lua | 9 checks | 6 steps | [ ] |
| IP-205 | Recording and export | 0.5 | Core | nothing (default) | 9 checks | 5 steps | [ ] |
| IP-301 | Accessibility: screen readers, high contrast, reduced motion | 0.6 | Core | nothing (default) | 7 checks | 6 steps | [ ] |
| IP-302 | Localization | 0.6 | Core | nothing (default) | 7 checks | 5 steps | [ ] |
| IP-303 | Plugin manager and capabilities | 0.6 | Additional | CLI | 10 checks | 5 steps | [ ] |
| IP-304 | SSH host manager and remote mux | 0.6 | Additional | command palette | 9 checks | 5 steps | [ ] |
| IP-305 | Signed updates and rollback | 0.6 | Additional | CLI | 6 checks | 4 steps | [ ] |
| IP-306 | Agent approval queue and run ledger | 0.5.3 | Core | nothing (default) | 14 checks | 4 steps | [ ] |
| IP-307 | Policy dashboard and secure input | 0.6 | Additional | command palette | 7 checks | 5 steps | [ ] |
| IP-401 | Serial consoles | 0.7 | Additional | termica.lua | self tests only | 5 steps | [ ] |
| IP-402 | Window background image | 0.7 | Additional | termica.lua | self tests only | 3 steps | [ ] |
| IP-403 | Tab shape and window padding | 0.7 | Additional | termica.lua | self tests only | 2 steps | [ ] |
| IP-404 | Matrix screensaver | 0.7 | Additional | termica.lua | self tests only | 3 steps | [ ] |

## Automated part

- [ ] Built-in self tests (`termica --selftest`) pass
- [ ] termica answers on its own pipe
- [ ] the shell starts with integration (OSC 7 directory)
- [ ] End-to-end verifier (`tools\verify-v0.4.ps1`): every check passed

## Prerequisites

- [ ] **Shell integration** — Tier: Additional, set in termica.lua. Needed by command blocks (IP-102), recent folders in the palette (IP-103), relative path links (IP-104) and project workspaces (IP-201). Outside the sandbox you dot-source shell\termica-pwsh.ps1 from your $PROFILE instead. The sandbox sets it up for you.
- [ ] **Tab bar and status bar visible** — Tier: Core, toggled in the config panel. Both are on by default. Ctrl+Shift+H toggles the tab bar; the choice is kept in ui_overrides.toml. The tab bar only shows with two or more tabs.

## IP-101 — Program status (OSC 7501)

Programs and coding agents report working / blocked / done / error with progress; termica shows it on the tab, the progress bar, the status bar ($program_status) and as a desktop notification while unfocused.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on |
| How to enable | Nothing to do. |
| Docs | [docs/status-bar.md](../../docs/status-bar.md) |

**Options**

| Option | Tier | Default | How to enable | In the sandbox | Note |
| --- | --- | --- | --- | --- | --- |
| Desktop notification for blocked / error | Core | on | `config.terminal.program_status_notifications = true` | on (profile all) | Set to false to turn the notifications off. |

### Automated checks

- Covered by the built-in self tests only (see the automated part above).

### Manual steps

- [ ] **1.** Open a second tab (Ctrl+Shift+T). In the first tab run `pwsh -NoProfile -File ..\tools\program-status-demo.ps1 -Pause 6`, then switch to the second tab (Ctrl+Tab).
  - *Expect:* The first tab shows a progress bar while it is working, then an amber dot once it is blocked. The amber dot stays for the rest of the demo: a tab shows its most urgent reason (blocked > failed > notification > bell > done) until you look at it.
- [ ] **2.** Stay in the first tab while the demo runs again.
  - *Expect:* The status bar (bottom right) shows `app: message` for the most urgent record, amber while blocked and red on error.
- [ ] **3.** Run the demo again and click another window (for example Explorer) while it waits on the blocked step.
  - *Expect:* One Windows notification titled `termica · Tab 1` with the app and message. No more than one every 5 seconds per pane.
- [ ] **4.** Press Enter at the prompt after the demo ends.
  - *Expect:* Working and blocked records disappear at the new prompt; done and error stay until you look at the pane.
- [ ] **5.** Green dot: in tab 1 run `Start-Sleep 5; 'ok'` and switch to tab 2 straight away. Then in tab 1 run `Start-Sleep 5; cmd /c exit 1` and switch away again.
  - *Expect:* After 5 seconds tab 1 shows a green dot (finished), and the second time a red dot (failed). Going back to tab 1 clears the dot.

### Result

- [ ] **IP-101 accepted**
- Notes:

## IP-102 — Command blocks (OSC 133)

Each command becomes a block with its command line, output and exit code. With terminal.command_blocks on: a coloured bar beside each command, hover buttons and folding. Always on, from the keyboard and palette: jump between prompts, copy last command / output / failure, rerun, and pane:blocks() in Lua.

| Field | Value |
| --- | --- |
| Tier | **Additional: off by default, enabled in termica.lua** |
| Default | off (the on-screen part); prompt jumps, copy-last, rerun and Lua always work |
| How to enable | termica.lua: `config.terminal.command_blocks = true` |
| In the sandbox | on with profile `all`, off with profile `core` |
| Requires | Shell integration |
| Docs | [docs/configuration.md](../../docs/configuration.md) |

### Automated checks (16, verifier section `IP-102`)

- [ ] a command becomes a block with its command line and exit code
- [ ] the block output excludes the prompt and the command line
- [ ] copy_last_output copies only the output
- [ ] copy_last_command copies the command
- [ ] a failing command records its exit code
- [ ] copy_last_failure copies the command and its output
- [ ] the command-finished Lua event receives the block
- [ ] rerun_last_command runs the last command again
- [ ] rerun is refused while a command is running
- [ ] rerun is refused on the alternate screen
- [ ] hovering a block shows its buttons, and "out" copies the output
- [ ] fold_successful folds exit-0 blocks and leaves failures open
- [ ] clicking a summary row unfolds that block
- [ ] unfold_all unfolds everything
- [ ] prev_prompt scrolls up to an earlier prompt
- [ ] with terminal.command_blocks off: no gutter buttons or folding, but copy_last_command still works

### Manual steps

- [ ] **1.** Run `Get-ChildItem` then `cmd /c exit 3`.
  - *Expect:* A thin green bar left of the first command's rows and a red bar left of the second.
- [ ] **2.** Hover the prompt row of the first command.
  - *Expect:* Buttons appear: copy command, copy output, copy all, rerun, fold. `out` copies only the output (paste it in Notepad to check: no prompt, no command line).
- [ ] **3.** Run several commands, then press Ctrl+Alt+PageUp a few times and Ctrl+Alt+PageDown.
  - *Expect:* The view jumps from prompt to prompt.
- [ ] **4.** Ctrl+Shift+P, type `fold successful`, Enter. Then `unfold all`.
  - *Expect:* Successful blocks collapse into one summary row (`▸ N lines · exit 0 · time`); the failed one stays open. Unfold all restores them; clicking a summary row unfolds just that block.
- [ ] **5.** Ctrl+Shift+P → `rerun last command` while `Start-Sleep 10` is running.
  - *Expect:* Refused with a toast while a command runs; works once the prompt is back.
- [ ] **6.** Default check: in `appdata\termica\termica.lua` put `-- ` before `config.terminal.command_blocks = true` and save. Hover a command, then palette → `fold successful`, then `copy last command` and paste.
  - *Expect:* No coloured bars or hover buttons; folding says it needs `config.terminal.command_blocks = true`; copy last command still works. Remove the `-- ` again afterwards.

### Result

- [ ] **IP-102 accepted**
- Notes:

## IP-103 — Command palette

Ctrl+Shift+P lists every action (with its chord), Lua commands, themes, shells, tabs, workspaces and recent folders, with fuzzy search and most-recently-used order.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on |
| How to enable | Nothing to do. |
| Docs | [docs/configuration.md](../../docs/configuration.md) |

### Automated checks (11, verifier section `IP-103`)

- [ ] Ctrl+Shift+P opens the palette with actions, shells, tabs, folders and themes
- [ ] Escape closes it
- [ ] fuzzy text finds an action, with its chord
- [ ] Enter runs the action (new tab)
- [ ] the action just used comes first next time
- [ ] # lists only themes
- [ ] @ lists tabs and shells; choosing a tab focuses it
- [ ] / lists recent folders from OSC 7
- [ ] a Lua command registered with termica.palette.register runs
- [ ] Backspace edits the query; Ctrl+Backspace clears it
- [ ] a click outside closes it

### Manual steps

- [ ] **1.** Press Ctrl+Shift+P.
  - *Expect:* The palette opens instantly; its hint line reads `Type a command  > actions  # themes  @ tabs  / folders`.
- [ ] **2.** Type `splt rght`.
  - *Expect:* `Split pane right` is found despite the typos, with its chord (Ctrl+Shift+Right) shown.
- [ ] **3.** Type `#` then pick a theme with the arrows and Enter.
  - *Expect:* Only themes are listed; the theme applies.
- [ ] **4.** Type `@` and pick another tab; type `/` and pick a folder.
  - *Expect:* `@` focuses that tab; `/` lists folders you visited this run ("new tab here"); Enter opens a tab in that folder.
- [ ] **5.** Press Escape; type in the shell.
  - *Expect:* The palette closes and keystrokes reach the shell again, without the mouse.

### Result

- [ ] **IP-103 accepted**
- Notes:

## IP-104 — File-path links

Ctrl+click a path such as `src\main.c:42:5` or `C:\work\a file.rs(7,2)` to open it in your editor at that line.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on |
| How to enable | Nothing to do. |
| Docs | [docs/configuration.md](../../docs/configuration.md) |

**Options**

| Option | Tier | Default | How to enable | In the sandbox | Note |
| --- | --- | --- | --- | --- | --- |
| Editor command | Additional | VS Code (code --goto) if on PATH, else the file's default app | `config.editor = { command = { "notepad.exe", "{path}" } }` | on when no-vscode | Any argv template with {path}, {line}, {column}. |

### Automated checks (6, verifier section `IP-104`)

- [ ] compiler form path:line:col opens the editor at the line (relative to the shell folder)
- [ ] MSVC form path(line,col) with an absolute path
- [ ] a path with a space opens as one file
- [ ] a missing file shows a toast and opens nothing
- [ ] a network path is refused with a toast
- [ ] Ctrl+click on an ordinary word does nothing

### Manual steps

- [ ] **1.** Run `Get-Content paths.txt` in the sandbox home folder.
  - *Expect:* The file lists a relative compiler path, an MSVC path, a path with spaces, a missing file and a network path.
- [ ] **2.** Ctrl+click `src\main.c:42:5`.
  - *Expect:* VS Code opens main.c at line 42. Without VS Code the sandbox uses Notepad (`config.editor`), which opens the file but cannot jump to the line.
- [ ] **3.** Ctrl+click the path with a space (`a file.rs:7:2`).
  - *Expect:* Opens as one file, not two.
- [ ] **4.** Ctrl+click the missing file and the `\\server\share` path.
  - *Expect:* A toast says why each was not opened; nothing opens.
- [ ] **5.** Ctrl+click an ordinary word, a version number such as 1.2.3, and a time such as 12:30.
  - *Expect:* Nothing happens.
- [ ] **6.** Fallback without an editor (skip if VS Code is installed): put `-- ` before the `config.editor` line in termica.lua, save, and Ctrl+click `src\main.c:42:5`.
  - *Expect:* A toast says no app opens this file type, and the Windows "Open with" dialog appears. Picking an app opens the file; Cancel closes the dialog quietly.

### Result

- [ ] **IP-104 accepted**
- Notes:

## IP-105 — Keyboard copy mode and hints

Ctrl+Shift+X selects text with vi keys; Ctrl+Shift+Space labels URLs, paths, hashes, UUIDs and IPs so a label copies (or with Shift opens) the item.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on |
| How to enable | Nothing to do. |
| Docs | [docs/configuration.md](../../docs/configuration.md) |

### Automated checks (10, verifier section `IP-105`)

- [ ] Ctrl+Shift+X enters copy mode at the terminal cursor
- [ ] H j w v e y copies one word
- [ ] V y copies the whole line
- [ ] Ctrl+V selects a block
- [ ] gg goes to the top of the scrollback and G back to the bottom
- [ ] Escape leaves copy mode and typing reaches the shell again
- [ ] Ctrl+Shift+Space labels the link, hash, UUID, address and path
- [ ] typing a label copies it
- [ ] typing a label in capitals opens it (a path opens in the editor)
- [ ] Escape closes the hints

### Manual steps

- [ ] **1.** Run `Get-Content hints.txt`, then press Ctrl+Shift+X.
  - *Expect:* A copy-mode cursor appears at the terminal cursor; typing no longer reaches the shell.
- [ ] **2.** Move with `k`, `w`, `e`; press `v`, `e`, `y`.
  - *Expect:* One word is selected and copied; copy mode exits.
- [ ] **3.** Ctrl+Shift+X, `V`, `y`; then Ctrl+Shift+X, Ctrl+V, `jjll`, `y`.
  - *Expect:* A whole line, then a rectangular block, are copied.
- [ ] **4.** Press Ctrl+Shift+Space.
  - *Expect:* Short labels appear on the URL, the hash, the UUID, the IP address and the path; none overlap or leave the window.
- [ ] **5.** Type a label; open hints again and type a label in capitals.
  - *Expect:* Lower case copies the item; capitals open it (the path opens in the editor, the URL in the browser). Escape always exits.

### Result

- [ ] **IP-105 accepted**
- Notes:

## IP-108 — Agent attention routing

Ctrl+Shift+A goes to the pane that needs you most (blocked > failed > notification > bell > done); a background pane that blocks shows a routing toast; clicking a notification focuses its pane.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on |
| How to enable | Nothing to do. |
| Docs | [docs/configuration.md](../../docs/configuration.md) |

**Options**

| Option | Tier | Default | How to enable | In the sandbox | Note |
| --- | --- | --- | --- | --- | --- |
| Desktop notifications from OSC 9 / OSC 777 | Additional | deny | `config.terminal.notifications = "allow"` | on (profile all) | `ask` prompts per program. Program status (OSC 7501) notifications do not need this. |

### Automated checks (7, verifier section `IP-108`)

- [ ] unfocused: blocked shows one desktop notification naming the tab
- [ ] next_attention visits blocked before an older failure
- [ ] then the failure, then the finished command
- [ ] with nothing pending it cycles back to the pane still blocked
- [ ] focused: a background pane becoming blocked shows a routing toast
- [ ] clicking the notification focuses its pane
- [ ] a click for a pane that has closed does nothing

### Manual steps

- [ ] **1.** Open three tabs. In tab 1 run `pwsh -NoProfile -File ..\tools\program-status-demo.ps1 -Pause 20`; stay in tab 3.
  - *Expect:* When tab 1 becomes blocked, a toast says `Tab 1 · app: message — Ctrl+Shift+A`.
- [ ] **2.** In tab 2 run `cmd /c exit 1`, go back to tab 3, press Ctrl+Shift+A twice.
  - *Expect:* First the blocked pane (tab 1), then the failed one (tab 2).
- [ ] **3.** Run the demo again in tab 1, switch to tab 3, then click another window while it is blocked. Click the Windows notification.
  - *Expect:* termica comes to the front with tab 1's pane focused.
- [ ] **4.** Press Ctrl+Shift+A with nothing pending.
  - *Expect:* A toast says `No tab needs attention`.

### Result

- [ ] **IP-108 accepted**
- Notes:

## IP-201 — Project workspaces (.termica.toml)

Entering a folder with a trusted .termica.toml opens it as its own workspace: tabs, splits, folders, environment, startup commands and theme.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on (asks before applying any project file) |
| How to enable | Nothing to do. |
| Requires | Shell integration |
| Docs | [docs/projects.md](../../docs/projects.md) |

### Automated checks (13, verifier section `IP-201`)

- [ ] entering a project asks first, showing the folder, variables and commands
- [ ] declining leaves the current shell and workspace unchanged
- [ ] "not now" does not ask again for the same file
- [ ] trusting opens the project as its own workspace with its tabs and splits
- [ ] the startup command runs at the first prompt with the project environment
- [ ] a split pane starts in its folder inside the project
- [ ] the project theme shows in its workspace and is restored outside it
- [ ] entering the project again switches to its workspace without asking
- [ ] the trust store records the folder and the file hash
- [ ] a changed file asks again before applying
- [ ] revoke_project_trust forgets the folder and releases its workspace
- [ ] a malformed file shows a toast naming the problem and applies nothing
- [ ] "never" is remembered and the folder is not asked about again

### Manual steps

- [ ] **1.** `cd demo-project` in the sandbox home folder.
  - *Expect:* A prompt shows the folder, the workspace name, the theme, every variable and every tab/pane with its command. Buttons: Trust and open, Trust folder and below, Not now, Never.
- [ ] **2.** Choose Not now, `cd ..`, `cd demo-project` again.
  - *Expect:* Not asked again for the same file during this run.
- [ ] **3.** Restart termica (Start-Termica), `cd demo-project`, choose Trust and open.
  - *Expect:* A new workspace `uv-demo` opens with tabs `code` (split down) and `notes`; `code` printed `project-ready UV_DEMO=on` at its first prompt; the light theme shows only in this workspace.
- [ ] **4.** Edit demo-project\.termica.toml (change a title), `cd ..`, `cd demo-project`.
  - *Expect:* Asked again before the changed file is applied.
- [ ] **5.** Ctrl+Shift+P → `Forget the trust answer for this project folder`.
  - *Expect:* The workspace stays as a normal one, its theme goes away, and the next `cd demo-project` asks again.
- [ ] **6.** `cd ..\broken-project`.
  - *Expect:* A notification names the bad line; nothing is applied.

### Result

- [ ] **IP-201 accepted**
- Notes:

## IP-202 — Tab and pane UX

Rename, colour, icon, pin, drag-reorder and close-others for tabs; move / rotate / equalize panes; layout presets (2x2, main + stack, columns, saved).

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on |
| How to enable | Nothing to do. |
| Docs | [docs/tabs-and-panes.md](../../docs/tabs-and-panes.md) |

### Automated checks (18, verifier section `IP-202`)

- [ ] double-clicking a tab edits its name in place; Enter keeps it
- [ ] Escape cancels a rename (rename_tab), and an empty name goes back to automatic
- [ ] right-clicking a tab opens its menu; a colour swatch colours the tab
- [ ] the tab menu works from the keyboard (tab_menu, arrows, Enter) and sets an icon
- [ ] pinning moves a tab to the left as a compact tab and keeps its shell
- [ ] dragging a tab reorders it, and the pane keeps its shell
- [ ] a tab cannot be dragged into the pinned group
- [ ] move_tab_left / move_tab_right reorder from the keyboard
- [ ] Close other tabs keeps the pinned tab, and the closed ones can be reopened
- [ ] move_pane_to_new_tab gives a pane its own tab with the same shell
- [ ] move_pane_to_prev_tab joins the previous tab and removes the emptied one
- [ ] equalize_panes gives side-by-side panes equal widths
- [ ] rotate_panes moves each pane one position on; rotate_panes_reverse undoes it
- [ ] layout_grid makes a 2x2 grid, adding a pane in the same folder
- [ ] layout_main_stack puts the focused pane large on the left and stacks the rest
- [ ] save_layout_preset asks for a name and saves the shape; the palette applies it in another tab
- [ ] a tab with a running command reports running activity
- [ ] the tab menu moves a tab to another workspace

### Manual steps

- [ ] **1.** Open 3 tabs. Double-click a tab, type `build`, Enter. Ctrl+Shift+R on another, type something, Escape.
  - *Expect:* The first tab is named `build`; the second keeps its automatic name.
- [ ] **2.** Right-click a tab: pick a colour, an icon, then Pin. Press Ctrl+Shift+M and drive the menu with the arrows and Enter.
  - *Expect:* The pinned tab moves to the left as a small square with the icon tinted by the colour; the keyboard menu works the same.
- [ ] **3.** Drag an unpinned tab to another position; try dragging it into the pinned group. Ctrl+Shift+Alt+PageUp / PageDown.
  - *Expect:* Reordering works and the shell keeps its history; it cannot enter the pinned group.
- [ ] **4.** Tab menu → Close others. Then Ctrl+Shift+Alt+T.
  - *Expect:* Only pinned tabs and the current one remain; each Ctrl+Shift+Alt+T brings one closed tab back.
- [ ] **5.** Split twice (Ctrl+Shift+Right, Ctrl+Shift+Down). Palette: `rotate panes`, `equalize`, `layout grid`, `layout main stack`, `layout columns`.
  - *Expect:* Panes move without losing their output; the grid adds panes in the same folder to reach 4.
- [ ] **6.** Palette: `save layout preset`, name it `uv`. In a new tab, palette → `Layout: uv`.
  - *Expect:* The new tab takes the saved shape.
- [ ] **7.** Palette: `move pane to new tab`, then `move pane to previous tab`.
  - *Expect:* The pane (with its scrollback) moves; an emptied tab disappears.

### Result

- [ ] **IP-202 accepted**
- Notes:

## IP-203 — Notification inbox

Ctrl+Shift+I lists the window's notifications and blocked / failed programs, newest first, with unread state and jump-to-source. Kept whatever the desktop notification policy.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on |
| How to enable | Nothing to do. |
| Docs | [docs/troubleshooting.md](../../docs/troubleshooting.md) |

### Automated checks (8, verifier section `IP-203`)

- [ ] a notification from a background tab stays in the inbox, unread, on its tab
- [ ] a blocked program goes in the inbox too
- [ ] notification_inbox lists them newest first; Enter goes to the source pane and marks it read
- [ ] looking at the pane marks the rest of its notifications read
- [ ] a notification in the pane you are looking at arrives already read
- [ ] Delete dismisses an entry; Ctrl+R marks all read
- [ ] notifications from a closed tab stay; going to one says the pane was closed
- [ ] mark_notifications_read and clear_notifications

### Manual steps

- [ ] **1.** Open 2 tabs. In tab 2 run ``Start-Sleep 3; Write-Host "`e]9;Build finished`a"`` and switch to tab 1 within 3 seconds.
  - *Expect:* Tab 2 gets a notification dot.
- [ ] **2.** Press Ctrl+Shift+I.
  - *Expect:* The inbox lists `● Build finished` with `Tab 2` and the time, and the hint shows `1 unread`.
- [ ] **3.** Press Enter on it.
  - *Expect:* Tab 2 is focused and the entry is now read.
- [ ] **4.** Make a few more (``Write-Host "`e]777;notify;Deploy;Done`a"``). In the inbox press Delete on one, Ctrl+R, then Ctrl+Delete.
  - *Expect:* Delete dismisses one, Ctrl+R marks all read, Ctrl+Delete clears the list.
- [ ] **5.** Send a notification from tab 2, close tab 2, open the inbox and press Enter on it.
  - *Expect:* The entry stays, marked `closed`; going to it says the pane was closed.

### Result

- [ ] **IP-203 accepted**
- Notes:

## IP-204 — Layout autosave and attach on launch

Saves the window layout while it runs and restores it on the next plain launch; can also attach to a running mux session on launch.

| Field | Value |
| --- | --- |
| Tier | **Additional: off by default, enabled in termica.lua** |
| Default | off |
| How to enable | termica.lua: `config.terminal.autosave = true`<br>`config.terminal.autosave_seconds = 10` |
| In the sandbox | on with profile `all`, off with profile `core` |
| Docs | [docs/multiplexer.md](../../docs/multiplexer.md) |

**Options**

| Option | Tier | Default | How to enable | In the sandbox | Note |
| --- | --- | --- | --- | --- | --- |
| Attach to a mux session on launch | Additional | off | `config.terminal.attach = "uvsandbox"` | off | Start the daemon first with `Start-Termica.ps1 mux start uvsandbox`; stop it with `Start-Termica.ps1 mux kill uvsandbox`. |

### Automated checks (9, verifier section `IP-204`)

- [ ] with terminal.autosave on, the layout is saved while termica runs
- [ ] a second window neither restores the autosave nor writes it
- [ ] quitting saves; the next launch restores the tabs, names and splits with new shells
- [ ] closing every tab removes the autosave, so the next launch starts fresh
- [ ] with terminal.autosave off, nothing is restored or written
- [ ] --fresh skips the autosave once
- [ ] terminal.attach attaches to a running mux session on launch
- [ ] killing the attached mux session: the window says the session ended, then closes
- [ ] terminal.attach falls back to a normal window when the session is not running

### Manual steps

- [ ] **1.** Check `appdata\termica\termica.lua` in the sandbox.
  - *Expect:* `config.terminal.autosave = true` is present (profile all); with profile core it is commented out.
- [ ] **2.** Open 3 tabs, rename one, split one, wait 10 s, close the window (Ctrl+Shift+Q).
  - *Expect:* `appdata\termica\sessions\session-autosave.bin` exists.
- [ ] **3.** Start-Termica again.
  - *Expect:* The same tabs, name, split and folders come back with new shells (no old output).
- [ ] **4.** Run `Start-Termica.ps1 --fresh`.
  - *Expect:* One plain window; the autosave is not restored.
- [ ] **5.** Close every tab one by one, then Start-Termica.
  - *Expect:* The autosave file is gone and the window starts fresh.
- [ ] **6.** Add `config.terminal.attach = "uvsandbox"`, run `Start-Termica.ps1 mux start uvsandbox`, then Start-Termica.
  - *Expect:* The window attaches to the mux session. `Start-Termica.ps1 mux kill uvsandbox` prints `killed mux session 'uvsandbox'` cleanly (not mixed with other text); the attached window says the session ended and closes when you press Close. The next launch falls back to a normal window.

### Result

- [ ] **IP-204 accepted**
- Notes:

## IP-205 — Recording and export

Ctrl+Shift+Alt+R records the pane as an asciinema v2 cast with a REC badge; Ctrl+Shift+Alt+S saves the screen as text, HTML or PNG; secrets are found and can be redacted before saving.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on |
| How to enable | Nothing to do. |
| Docs | [docs/troubleshooting.md](../../docs/troubleshooting.md) |

**Options**

| Option | Tier | Default | How to enable | In the sandbox | Note |
| --- | --- | --- | --- | --- | --- |
| Record keystrokes too | Additional | off | `config.terminal.record_input = true` | off | Adds asciinema "i" events. Off by default so passwords you type are not recorded. |

### Automated checks (9, verifier section `IP-205`)

- [ ] toggle_recording records the active pane and shows a REC badge
- [ ] stopping saves a valid asciinema v2 cast with the output, wide characters and no keystrokes
- [ ] a recording with a secret in it offers redaction; Redact and save masks it
- [ ] "Keep in folder" leaves the recording in the recordings folder
- [ ] recording a burst of output loses nothing and the window keeps answering
- [ ] save_screen saves the visible pane as a PNG of the pane's size
- [ ] save_screen as HTML keeps colours, underline styles and wide characters
- [ ] save_scrollback with a secret: Redact and save masks it; Cancel writes nothing
- [ ] a PNG with a visible secret warns first, since it cannot be redacted

### Manual steps

- [ ] **1.** Press Ctrl+Shift+Alt+R, run `Get-Content wide.txt`, press Ctrl+Shift+Alt+R again.
  - *Expect:* A REC badge shows on the pane while recording; stopping opens a save dialog for a .cast file.
- [ ] **2.** Open the saved .cast in a text editor (or `asciinema play` it if installed).
  - *Expect:* First line is an asciinema v2 header; output events follow; the wide characters are intact; no keystrokes.
- [ ] **3.** Record again and run `Get-Content secrets.txt` before stopping.
  - *Expect:* A review lists the found secrets, partly masked, with Keep in folder / Save as is / Redact and save. Redact and save writes `[REDACTED]` in their place.
- [ ] **4.** Press Ctrl+Shift+Alt+S and save as HTML, then as PNG.
  - *Expect:* The HTML keeps colours, underlines and wide characters; the PNG has the pane's size. With secrets on screen the PNG warns first (it cannot be redacted).
- [ ] **5.** Ctrl+Shift+S (save scrollback) with secrets on screen.
  - *Expect:* The same redaction review; Cancel writes nothing.

### Result

- [ ] **IP-205 accepted**
- Notes:

## IP-301 — Accessibility: screen readers, high contrast, reduced motion

Screen readers (NVDA, Narrator) read the active pane through UI Automation and hear new output, toasts and the focused palette row; high contrast and reduced motion follow Windows or are toggled from the palette.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on (auto) |
| How to enable | Nothing to do. |
| Docs | [docs/accessibility.md](../../docs/accessibility.md) |

**Options**

| Option | Tier | Default | How to enable | In the sandbox | Note |
| --- | --- | --- | --- | --- | --- |
| Force high contrast or reduced motion | Additional | auto | `config.window.high_contrast = true`<br>`config.window.reduced_motion = true` | off | "auto" follows Windows; the palette commands "Turn high contrast on or off" and "Turn reduced motion on or off" remember the choice. |

### Automated checks (7, verifier section `IP-301`)

- [ ] the window is a UI Automation document with a text pattern
- [ ] a screen reader reads the visible text, and new output is announced once
- [ ] the caret is a degenerate selection on the prompt line
- [ ] moving a range by words and lines works
- [ ] the palette selection is announced as focus
- [ ] reduced motion toggles, is saved, and stops the cursor animation
- [ ] high contrast toggles to an opaque high-contrast scheme and back

### Manual steps

- [ ] **1.** Start Narrator (Ctrl+Win+Enter), focus termica, run `Write-Output hello`.
  - *Expect:* Narrator reads "hello" and the new prompt once, not the whole screen.
- [ ] **2.** With Narrator on, open the palette (Ctrl+Shift+P) and arrow through the results.
  - *Expect:* Each row is read with its position, e.g. "Next theme (1/3)".
- [ ] **3.** Run the palette command "Turn high contrast on or off".
  - *Expect:* The window turns opaque white-on-black with a yellow cursor; running it again restores your theme. The choice survives a restart.
- [ ] **4.** Turn on a Windows contrast theme (Settings > Accessibility > Contrast themes).
  - *Expect:* termica switches to the theme's colours at once; turning it off restores your theme.
- [ ] **5.** Run "Turn reduced motion on or off" with cursor effects on (for example `config.cursor.vfx_mode = "railgun"` in `termica.lua`).
  - *Expect:* The cursor stops gliding, emitting effects and blinking; the status marquee stops scrolling.
- [ ] **6.** Fill in the NVDA/Narrator table in `docs/accessibility.md`.
  - *Expect:* Each row passes, with the reader versions recorded.

### Result

- [ ] **IP-301 accepted**
- Notes:

## IP-302 — Localization

Menus, dialogs, toasts, the palette, the tab menu and the approval card follow the Windows display language; English and Spanish are built in, and a user .po file adds or overrides translations.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on (auto) |
| How to enable | Nothing to do. |
| Docs | [docs/localization.md](../../docs/localization.md) |

**Options**

| Option | Tier | Default | How to enable | In the sandbox | Note |
| --- | --- | --- | --- | --- | --- |
| Choose the language | Additional | auto | `config.window.language = "es"` | off | "auto" follows the Windows display language; "en" keeps English. |

### Automated checks (7, verifier section `IP-302`)

- [ ] the main test window runs in English (TERMICA_LANGUAGE=en)
- [ ] config.window.language = "es" selects the Spanish catalog
- [ ] a toast is shown in Spanish
- [ ] a user locales/es.po overrides a built-in entry
- [ ] a user entry whose conversions differ is dropped (built-in text used)
- [ ] palette action labels are translated
- [ ] Lua sees termica.language() and termica.tr()

### Manual steps

- [ ] **1.** Uncomment `config.window.language = "es"` in `appdata\termica\termica.lua` and save.
  - *Expect:* Toasts and the palette switch to Spanish without a restart (e.g. Ctrl+Shift+H shows "Barra de pestañas oculta").
- [ ] **2.** Open the command palette (Ctrl+Shift+P) and type `pestaña`.
  - *Expect:* Action labels are in Spanish and the matching ones are listed.
- [ ] **3.** Close a tab running a long command (e.g. `ping -t localhost`).
  - *Expect:* The confirmation is in Spanish with the buttons Cancelar / Cerrar pestaña.
- [ ] **4.** Copy `..\locales\termica.pot` to `..\appdata\termica\locales\es.po`, translate one `msgstr`, and restart.
  - *Expect:* Your text replaces the built-in Spanish one for that message.
- [ ] **5.** Comment out `config.window.language = "es"` (or set it to `"auto"`) and save.
  - *Expect:* termica follows the Windows display language (English on an English Windows).

### Result

- [ ] **IP-302 accepted**
- Notes:

## IP-303 — Plugin manager and capabilities

termica plugin install/list/grant/revoke/enable/disable/uninstall/rollback: plugins declare capabilities in plugin.toml, install only with --grant, are pinned by SHA-256 in plugins.lock and run in a Lua sandbox that refuses anything not granted.

| Field | Value |
| --- | --- |
| Tier | **Additional: on demand from the command line** |
| Default | off (no plugins installed) |
| How to enable | Command line (`Start-Termica.ps1` or `..\bin\termica.exe`). |
| In the sandbox | ready to try via `Start-Termica.ps1` (or `..\bin\termica.exe`) |
| Docs | [docs/plugins.md](../../docs/plugins.md) |

### Automated checks (10, verifier section `IP-303`)

- [ ] install without --grant lists the capabilities and installs nothing
- [ ] install --grant all copies the plugin and records its hash and grants
- [ ] a granted plugin loads; one missing a grant is blocked
- [ ] plugin palette entries are labelled with the plugin; blocked ones never ran
- [ ] a plugin reads what it was granted and is refused what it was not
- [ ] secure input (IP-307) pauses a plugin's terminal reads
- [ ] editing an installed plugin blocks it on the next reload
- [ ] reinstalling reviews the files again and the running window picks it up
- [ ] uninstall removes it; rollback restores the previous copy
- [ ] termica plugin list --json reports state, asks and grants

### Manual steps

- [ ] **1.** In a sandbox tab (which starts in `home\`, where `demo-plugin\` is ready), run `..\bin\termica.exe plugin install demo-plugin`.
  - *Expect:* It lists `notifications` as requested and installs nothing, telling you to pass `--grant`.
- [ ] **2.** Run `..\bin\termica.exe plugin install demo-plugin --grant all`, then open the command palette (Ctrl+Shift+P) and run "hello: Hi".
  - *Expect:* The open window picks the plugin up without a restart; the entry is labelled with the plugin name and shows the toast.
- [ ] **3.** Add `termica.spawn_async({"cmd"}, function() end)` to the installed copy at `..\appdata\termica\plugins\hello\init.lua`, then run `..\bin\termica.exe plugin list`.
  - *Expect:* `hello` is blocked because its files changed; the window shows that a plugin did not load. Reinstalling from `demo-plugin` makes it run again.
- [ ] **4.** Put the `spawn_async` line in `demo-plugin\init.lua`, reinstall with `--grant all`, and run "hello: Hi".
  - *Expect:* Loading fails with an error naming the `process` capability (`..\bin\termica.exe plugin list` shows it); nothing is run.
- [ ] **5.** Run `..\bin\termica.exe plugin uninstall hello`, then `..\bin\termica.exe plugin rollback hello`.
  - *Expect:* The palette entry disappears, then comes back with the earlier copy.

### Result

- [ ] **IP-303 accepted**
- Notes:

## IP-304 — SSH host manager and remote mux

Browse SSH hosts lists ~/.ssh/config hosts (Enter: SSH tab, Ctrl+Enter: attach their default mux session); termica mux attach --ssh HOST SESSION and mux ls --ssh HOST reach mux sessions on another machine through your OpenSSH client.

| Field | Value |
| --- | --- |
| Tier | **Additional: on demand from the command palette** |
| Default | on demand |
| How to enable | Command palette (`Ctrl+Shift+P`). |
| In the sandbox | ready to try from the command palette |
| Docs | [docs/multiplexer.md](../../docs/multiplexer.md) |

### Automated checks (9, verifier section `IP-304`)

- [ ] ssh_hosts lists the concrete hosts of the SSH config with their details
- [ ] Enter opens a tab running ssh to that host
- [ ] Ctrl+Enter starts a window attached to the host's mux session
- [ ] mux ls --ssh lists the sessions on the far side
- [ ] attach --ssh to a missing session explains and opens nothing
- [ ] attach --ssh with an option-like host is refused
- [ ] mux attach --ssh attaches the window through the relay
- [ ] typing reaches the remote session and its output comes back
- [ ] closing the window ends the relay; the session keeps running

### Manual steps

- [ ] **1.** With hosts in `~/.ssh/config`, open the command palette (Ctrl+Shift+P) and run "Browse SSH hosts".
  - *Expect:* Each concrete host is listed with `user@address:port`; wildcard patterns are not.
- [ ] **2.** Press Enter on a host you can reach.
  - *Expect:* A new tab runs `ssh` to that host.
- [ ] **3.** On a machine you reach with an SSH key and that has termica: run `termica mux start work` there (for example in that SSH tab), then locally run `..\bin\termica.exe mux ls --ssh HOST`.
  - *Expect:* The remote `work` session is listed.
- [ ] **4.** Run `..\Start-Termica.ps1 mux attach --ssh HOST work`, type a command, then close the window and attach again.
  - *Expect:* A window shows the remote session and runs what you type; after closing, the session keeps running and the second attach shows the same shells.
- [ ] **5.** Run `..\bin\termica.exe mux attach --ssh HOST nosuchsession`.
  - *Expect:* No window opens; the message says there is no such mux session there.

### Result

- [ ] **IP-304 accepted**
- Notes:

## IP-305 — Signed updates and rollback

termica update check/apply/rollback/status: on request only, verifies the signed SHA256SUMS and the zip's hash, swaps the new version in while termica runs and keeps the previous one for rollback.

| Field | Value |
| --- | --- |
| Tier | **Additional: on demand from the command line** |
| Default | off (manual CLI only) |
| How to enable | Command line (`Start-Termica.ps1` or `..\bin\termica.exe`). |
| In the sandbox | ready to try via `Start-Termica.ps1` (or `..\bin\termica.exe`) |
| Docs | [docs/updating.md](../../docs/updating.md) |

### Automated checks (6, verifier section `IP-305`)

- [ ] without a signing key (this build has none) nothing is installed
- [ ] check finds the newer signed release
- [ ] a SHA256SUMS signed by another key is refused
- [ ] apply installs it while this termica runs, keeping the old version
- [ ] a download that does not match its signed hash fails and changes nothing
- [ ] after the failed update, rollback reinstalls the previous release

### Manual steps

- [ ] **1.** Run `..\bin\termica.exe update status` in a sandbox tab (or `Start-Termica.ps1 update status`).
  - *Expect:* Shows the installed version and architecture, the previous version (or none) and whether this build has a signing key.
- [ ] **2.** Run `..\bin\termica.exe update check` on a build without a signing key.
  - *Expect:* It refuses and says to install the release zip with `install.ps1`; nothing is downloaded or changed.
- [ ] **3.** Once releases are signed: `..\bin\termica.exe update check`, then `..\bin\termica.exe update apply` with a termica window open.
  - *Expect:* `check` names the newer version; `apply` verifies, installs and says the old version is kept; the open window keeps working; a new window runs the new version.
- [ ] **4.** Run `..\bin\termica.exe update rollback`, then `..\bin\termica.exe update status`.
  - *Expect:* The previous version is installed again; `status` lists the newer one as previous. Running `rollback` again returns to it.

### Result

- [ ] **IP-305 accepted**
- Notes:

## IP-306 — Agent approval queue and run ledger

Agents asking termica to run a command wait on an approval card (A approve, S session, D deny, G go to pane) with a 500 ms arming delay; Ctrl+Shift+J opens the queue, and agent-ledger.jsonl records every request and decision.

| Field | Value |
| --- | --- |
| Tier | **Core: on by default** |
| Default | on (terminal.agent_approval = "ask", terminal.agent_ledger = true) |
| How to enable | Nothing to do. |
| Docs | [docs/agent-integrations.md](../../docs/agent-integrations.md) |

**Options**

| Option | Tier | Default | How to enable | In the sandbox | Note |
| --- | --- | --- | --- | --- | --- |
| Control pipe for scripts and agents (IPC) | Additional | off | `config.terminal.ipc = true` | on (profile all) | Needed by `termica ctl` (used by `approval-demo.ps1` and IP-307's `read-screen` check) and MCP clients. |
| Turn off agent approvals | Additional | ask | `config.terminal.agent_approval = "off"` | off | Restores the 0.5 behaviour; requests are still recorded in the ledger. |

### Automated checks (14, verifier section `IP-306`)

- [ ] with agent_approval = "off", send_text runs as in 0.5 and is still recorded
- [ ] by default approvals are on: send_text with submit returns pending and types nothing
- [ ] an approve key pressed within 500 ms of the card appearing does nothing
- [ ] once armed, A approves and the text is typed
- [ ] D denies: nothing is sent
- [ ] a request from outside termica says so, and cannot be cancelled from outside
- [ ] a pending request expires after the timeout and counts as denied
- [ ] no timer runs while nothing is pending
- [ ] the card shows a bidi override and a control character as <U+202E> and ^X
- [ ] the origin is the pane whose process asked, even when it claims another tab
- [ ] an approved command reports its exit code and duration to the ledger
- [ ] a pending request in a background tab: amber dot, and Ctrl+Shift+A reaches it
- [ ] Ctrl+Shift+J opens the queue
- [ ] the ledger survives a restart

### Manual steps

- [ ] **1.** In a sandbox tab run `pwsh -NoProfile -File ..\tools\approval-demo.ps1 -Exe ..\bin\termica.exe`.
  - *Expect:* Step 1 (low risk) shows a card; pressing `A` within 500 ms does nothing, then `A` approves. Step 2 approved with `S` auto-approves the repeat without a card. Step 3 (high risk) denied with `D`. Step 4 (`send-text --submit`) denied with `D` types nothing. Step 5 shows an amber dot.
- [ ] **2.** Open a second tab, start the demo in tab 1 and switch to tab 2 before a card appears. Press Ctrl+Shift+A, then Ctrl+Shift+J.
  - *Expect:* Tab 1 shows an amber dot; Ctrl+Shift+A routes to it; Ctrl+Shift+J opens the approval queue.
- [ ] **3.** Open the command palette (Ctrl+Shift+P) and run "Search the agent run ledger". Filter with `risk:high` and `state:denied`.
  - *Expect:* Every request from the demo is listed with its agent, risk, state and command; filtering narrows the list.
- [ ] **4.** Run "Export the agent run ledger" from the palette and save as CSV or JSONL.
  - *Expect:* The exported file contains the ledger entries with any secrets masked.

### Result

- [ ] **IP-306 accepted**
- Notes:

## IP-307 — Policy dashboard and secure input

policy_dashboard lists clipboard, notification, OSC 52, agent approval, IPC, recording, project-trust and plugin policies; toggle_secure_input keeps keystrokes out of recordings and stops Lua key bindings, plugins and IPC from reading the terminal while you type a secret.

| Field | Value |
| --- | --- |
| Tier | **Additional: on demand from the command palette** |
| Default | on demand |
| How to enable | Command palette (`Ctrl+Shift+P`). |
| In the sandbox | ready to try from the command palette |
| Docs | [docs/security.md](../../docs/security.md) |

### Automated checks (7, verifier section `IP-307`)

- [ ] policy_dashboard lists every policy with its current value
- [ ] Enter on a setting row says where to change it
- [ ] toggle_secure_input turns it on, shows a badge and a toast
- [ ] while it is on, IPC cannot read the screen
- [ ] while it is on, Lua key bindings do not run
- [ ] a recording started now leaves keystrokes out
- [ ] the dashboard row turns it off again; everything comes back

### Manual steps

- [ ] **1.** Open the command palette (Ctrl+Shift+P) and run "Show security and privacy settings".
  - *Expect:* One list shows secure input, OSC 52, copy on select, notifications, agent approval, IPC, recording, project folders and plugins with their current values; typing filters it.
- [ ] **2.** Select the OSC 52 row and press Enter.
  - *Expect:* A toast names `terminal.osc52` in `termica.lua` as the place to change it.
- [ ] **3.** Run "Turn secure input on or off" and type something.
  - *Expect:* An amber "Secure input" badge appears on the active pane and a toast explains what is paused; the program still receives your typing.
- [ ] **4.** With secure input on, run `..\bin\termica.exe ctl read-screen` (with `terminal.ipc = true`, on in profile `all`) from another terminal, or press a Lua key binding.
  - *Expect:* `read-screen` fails saying secure input is on; a Lua binding does not run and a toast says it is paused.
- [ ] **5.** Turn secure input off from the dashboard's first row.
  - *Expect:* The badge disappears; `read-screen` and Lua bindings work again.

### Result

- [ ] **IP-307 accepted**
- Notes:

## IP-401 — Serial consoles

Open COM ports and tty devices in a tab like PuTTY or Tera Term: Ctrl+Shift+L opens a panel with ports, profiles and line settings. Needs a serial device; opening a port can reset a development board.

| Field | Value |
| --- | --- |
| Tier | **Additional: off by default, enabled in termica.lua** |
| Default | off |
| How to enable | termica.lua: `require("modules.serial_console").setup(config, {})` |
| In the sandbox | on with profile `all`, off with profile `core` |
| Docs | [docs/scripting.md](../../docs/scripting.md) |

### Automated checks

- Covered by the built-in self tests only (see the automated part above).

### Manual steps

- [ ] **1.** Plug in a serial device and press Ctrl+Shift+L.
  - *Expect:* The panel lists its port with the device name. If you plugged it in while the panel was open, Refresh shows it.
- [ ] **2.** Click the port, then press - or + next to Baud until it matches the device.
  - *Expect:* A tab named like `COM3 115200 8N1` shows the device's output; text is garbled at a wrong speed and readable at the right one.
- [ ] **3.** Type a command the device answers.
  - *Expect:* The answer appears. If each line starts further right, turn on "LF returns to column 1"; if you cannot see what you type, turn on Local echo.
- [ ] **4.** Unplug the device, plug it in again, click the terminal and press Enter.
  - *Expect:* The tab stays open with its text and says it is disconnected; Enter connects again.
- [ ] **5.** Click Disconnect, then open the port in another program.
  - *Expect:* The other program can open it; the tab stays.

### Result

- [ ] **IP-401 accepted**
- Notes:

## IP-402 — Window background image

Draws an image behind the terminal and the bars, with opacity, fit and alignment.

| Field | Value |
| --- | --- |
| Tier | **Additional: off by default, enabled in termica.lua** |
| Default | off |
| How to enable | termica.lua: `config.window.background_image = { path = "wallpaper.png", opacity = 0.25, fit = "cover" }` |
| In the sandbox | off; add the lines above to try it |
| Docs | [docs/configuration.md](../../docs/configuration.md) |

### Automated checks

- Covered by the built-in self tests only (see the automated part above).

### Manual steps

- [ ] **1.** Copy an image to `appdata\termica\wallpaper.png` in the sandbox, remove the `-- ` before `config.window.background_image` in `termica.lua` and save.
  - *Expect:* The image appears behind the text without a restart; text stays readable.
- [ ] **2.** Change `fit` to `contain`, `tile` and `center`, saving each time.
  - *Expect:* The image changes at each save.
- [ ] **3.** Run "Turn high contrast on or off" from the palette (Ctrl+Shift+P), then again.
  - *Expect:* The image is hidden in high contrast and comes back.

### Result

- [ ] **IP-402 accepted**
- Notes:

## IP-403 — Tab shape and window padding

Rounded pill tabs, and window insets shared by the tab bar, top bar, status bar and terminal. The tab bar also blends with the backdrop, without a line below it.

| Field | Value |
| --- | --- |
| Tier | **Additional: off by default, enabled in termica.lua** |
| Default | off (flat tabs, automatic padding) |
| How to enable | termica.lua: `config.window.tab_shape = "squircle"`<br>`config.window.padding = { left = 24, right = 24, top = 8, bottom = 8 }` |
| In the sandbox | off; add the lines above to try it |
| Docs | [docs/configuration.md](../../docs/configuration.md) |

### Automated checks

- Covered by the built-in self tests only (see the automated part above).

### Manual steps

- [ ] **1.** With two tabs open, look at the tab bar and the window's top corners.
  - *Expect:* The tab bar has the backdrop's colour, no line below it, and does not cover the rounded corners.
- [ ] **2.** Remove the `-- ` before both IP-403 lines in `termica.lua` and save.
  - *Expect:* Tabs become rounded pills; tab bar, terminal and status bar move in and line up on both sides.

### Result

- [ ] **IP-403 accepted**
- Notes:

## IP-404 — Matrix screensaver

cmatrix-style rain over the terminal after a time without keyboard or mouse input, also while a program is printing.

| Field | Value |
| --- | --- |
| Tier | **Additional: off by default, enabled in termica.lua** |
| Default | off (on after 5 minutes in the starter termica.lua of a new install) |
| How to enable | termica.lua: `require("modules.screensaver").setup({ timeout_seconds = 10 })` |
| In the sandbox | off; add the lines above to try it |
| Docs | [examples/modules/README.md](../../examples/modules/README.md) |

### Automated checks

- Covered by the built-in self tests only (see the automated part above).

### Manual steps

- [ ] **1.** Remove the `-- ` before the IP-404 line in `termica.lua`, save, and leave the window alone for 10 seconds.
  - *Expect:* Green Matrix rain covers the terminal.
- [ ] **2.** Press a key such as Shift.
  - *Expect:* The rain disappears and the terminal looks as before.
- [ ] **3.** Run `1..20 | % { $_; Start-Sleep 1 }` and leave the window alone.
  - *Expect:* The rain starts after about 10 seconds although output keeps arriving; a key brings the terminal back with every line there.

### Result

- [ ] **IP-404 accepted**
- Notes:

## Sign-off

- [ ] Every feature above is accepted, or its problems are written down
- [ ] Release notes (CHANGELOG.md) match what was tested
- Tested by: ____________________   Date: ____________
