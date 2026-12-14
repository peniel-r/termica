# termica 0.5.0 — user verification checklist

Blank template. Run `pwsh -File tools\user-verification\Invoke-UserVerification.ps1` to get a copy with the automated boxes ticked from a real run (it lands in the sandbox's `results` folder).

## How to use this checklist

1. Run the automated part once (it creates the sandbox, runs the self tests and the end-to-end verifier, and writes this file with the automated boxes ticked).
2. Start the sandbox termica with `Start-Termica.cmd` (or `Start-Termica.ps1`) in the sandbox folder. It uses its own config folder (`appdata`), so your own termica settings, sessions and trust answers are not touched.
3. Work through each feature's **Manual steps**: do what the step says, compare with **Expect**, tick the box. Write anything odd under **Notes**.
4. Tick **Accepted** for each feature and sign off at the end.

**Tier** says whether a feature is *Core* (on by default, nothing to configure) or *Additional* (off by default; it is turned on in `termica.lua` or the config panel, and the step says how). The sandbox profile `all` turns every additional feature on; profile `core` leaves them off so you test the defaults.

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

## Sign-off

- [ ] Every feature above is accepted, or its problems are written down
- [ ] Release notes (CHANGELOG.md) match what was tested
- Tested by: ____________________   Date: ____________
