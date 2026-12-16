# Security and privacy

termica decides, on your behalf, what programs in the terminal, agents and
plugins may do beyond drawing text. This page lists those decisions and
how to see them all at once.

## The dashboard

Run **Show security and privacy settings** (`policy_dashboard`) from the
command palette (Ctrl+Shift+P). It lists, with their current values:

| Row | Setting | What it controls |
| --- | --- | --- |
| Secure input | `toggle_secure_input` | See below |
| Programs reading the clipboard (OSC 52) | `terminal.osc52` | Whether a program may read your clipboard: `deny` (default), `ask`, `allow` |
| Copy on select | `terminal.copy_on_select` | Selecting text copies it |
| Desktop notifications from programs (OSC 9/777) | `terminal.notifications` | `deny` (default), `ask`, `allow` |
| Agent status notifications (OSC 7501) | `terminal.program_status_notifications` | Agents reporting busy, blocked or done |
| Approve agent commands before they run | `terminal.agent_approval` | The approval queue ([agent-integrations.md](agent-integrations.md)) |
| Control pipe for scripts and agents (IPC) | `terminal.ipc` | `termica ctl` and MCP clients can drive this window |
| Recording | `terminal.record_input` | Whether a pane is being recorded, and whether keystrokes go in |
| Project folders | trust store | How many project folders you trusted or refused ([projects.md](projects.md)) |
| Plugin *name* | `termica plugin` | Each plugin, whether it runs and what it was granted ([plugins.md](plugins.md)) |

Type to filter. Enter on a row says which `termica.lua` setting changes it
(the file reloads by itself), shows why a plugin is blocked, forgets the
trust answer for the current project, or turns secure input on or off.

`automation_state` reports the same values under `policy` for scripts.

## Secure input

Turn it on before typing a password or a token, and off afterwards:
**Turn secure input on or off** (`toggle_secure_input`) in the palette,
the dashboard's first row, or a key you bind:

```lua
config.keys = { ["Ctrl+Alt+S"] = "toggle_secure_input" }
```

While it is on, an amber **Secure input** badge stays on the active pane and:

- keystrokes are left out of recordings, even with
  `terminal.record_input = true`;
- Lua key bindings from `termica.lua` do not run (a toast says so);
- plugins cannot read terminal text, titles, folders or selection, and do
  not receive `command-finished`, `user-var-changed` or approval events;
- IPC and MCP clients get an error from `read_screen`.

It is per window, lasts until you turn it off or close the window, and
is never saved. It does not change what the program in the pane sees,
and it is not an OS-level keyboard guard: other software on your
computer that can read keystrokes still can.
