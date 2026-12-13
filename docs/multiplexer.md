# Splits, saved sessions, and multiplexing

A tab can contain multiple panes, each with its own shell. Workspaces group tabs. Pane selection and scrollback navigation are independent; click a pane to focus it, or bind the directional focus actions. Drag a divider to resize adjacent panes. The usual keyboard bindings are unchanged; in particular, `Ctrl+B` still reaches the shell.

Split panes use rounded cards by default. An unsplit tab has no pane outline or card padding. Set `config.window.pane_cards = false` in `termica.lua` for flat splits, or tune the gutter, padding, and radius in the [window settings](configuration.md#configwindow).

Add bindings to `config.keys` in `termica.lua`, for example:

```lua
config.keys = {
  ["Ctrl+Shift+D"] = "split_right",
  ["Ctrl+Alt+D"] = "split_down",
  ["Ctrl+Alt+Left"] = "focus_pane_left",
  ["Ctrl+Alt+Right"] = "focus_pane_right",
  ["Ctrl+Alt+Up"] = "focus_pane_up",
  ["Ctrl+Alt+Down"] = "focus_pane_down",
  ["Ctrl+Alt+Z"] = "toggle_pane_zoom",
  ["Ctrl+Alt+W"] = "close_pane",
  ["Ctrl+Alt+N"] = "new_workspace",
  ["Ctrl+Alt+PageDown"] = "next_workspace",
  ["Ctrl+Alt+PageUp"] = "prev_workspace",
  ["Ctrl+Alt+S"] = "save_session",
  ["Ctrl+Alt+R"] = "restore_session",
}
```

Other actions include `resize_pane_left`, `resize_pane_right`, `resize_pane_up`, `resize_pane_down`, `swap_pane_next`, and `swap_pane_prev`.

## Save a layout and start fresh shells later

`save_session` saves workspace and split layout, focus, and each pane's reported working directory. Use `termica --session NAME` to select the save slot (default: `default`). Use `termica --restore-session NAME` to open that slot, or use the `restore_session` binding to replace the current layout after confirmation. Names can contain ASCII letters, digits, `_`, and `-`.

Saved sessions do **not** persist commands, running processes, or scrollback. Use a live mux session when you need processes to survive window closure.

## Autosave and attach on launch

Both are off until you turn them on in `termica.lua`:

```lua
config.terminal.autosave = true          -- save the layout, restore it next time
config.terminal.autosave_seconds = 60    -- how often to check (5 to 3600)
config.terminal.attach = "work"          -- attach to this mux session if it is running
```

With `autosave` on, termica saves the window's layout (the same things as
`save_session`: workspaces, tabs and their names, colours and pins, splits,
focus and each pane's folder) while it runs and when you close the window.
The next time you start termica without arguments, it restores that layout
with new shells. Nothing else is saved: no output, commands or environment.

- It only writes when the layout changed, to
  `sessions/session-autosave.bin` in the config folder. Your
  `save_session` slots are separate.
- Closing the last tab deletes the save, so the next launch starts fresh.
- With two windows open, only the first one saves and restores; the other
  starts empty and takes over when the first one closes.
- `termica --fresh` starts one window without restoring or attaching.
- Turning `autosave` off stops both saving and restoring. The last save
  stays in the sessions folder until you delete it.
- A window attached to a mux session does not autosave: the daemon keeps
  its layout.

With `attach` set, starting termica without arguments attaches to that mux
session when its daemon is running (start it with `termica mux start work`).
When it is not running, you get a normal window (restored from the autosave
when that is on). `--session`, `--restore-session`, `mux attach` and
`--fresh` always win over both settings.

## Keep running shells in a daemon

```sh
termica mux start work
termica mux attach work
termica mux ls
termica mux kill work
```

Closing an attached window detaches it. The daemon keeps its shells running; attach again to resume them. The first client controls input and terminal size. Additional clients observe; the oldest observer takes over when the controller detaches. `mux kill` stops the daemon and closes its shells. Closing the last pane also stops that session. `termica mux serve NAME` runs the same daemon in the foreground for diagnostics.

Attach requires a compatible Termica build. Checkpoints have a 4 MiB per-pane
wire limit; a session whose checkpoint exceeds this limit refuses attach
rather than replaying incomplete terminal state. The daemon keeps running.

Mux endpoints are local and restricted to the current account. The daemon loads the Lua configuration when started; restarting the daemon is required for changes to its launch settings to take effect. The existing `termica ctl`/MCP service remains separately opt-in. Terminal clipboard escape requests are not serviced in daemon mode; explicit copy and paste from the UI remain available to the controlling client.

## Synced Lua UI panels & layouts

Split navigation (`focus_pane_*`, clicking a pane) and OSC 7 directory updates notify Lua via `pane-focus-changed` and `pane-cwd-changed`, and `termica.workspace.apply_layout` coordinates docked panels and splits together. See [Scripting › Declarative UI Panels](scripting.md#declarative-ui-panels--async-filesystem-termicapanel-termicafs-termicaworkspace) and [`examples/modules/folder_tree.lua`](../examples/modules/folder_tree.lua).
