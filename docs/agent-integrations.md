# Agentic LLM Harness Integrations

Termica supports three tiers of integration for terminal-based LLM coding harnesses:

1. **Tier 1 — Lua Agent Hub & Harness Hooks (`examples/modules/agent_hub.lua` + `integrations/`):**
   Tab status badges, an overlay agent HUD, a 7-harness quick launcher (`Ctrl+Shift+A`), and one-key "send selection/screen to agent" (`Ctrl+Shift+E`).
2. **Tier 2 — PTY-Native Metadata & Lua Pane APIs:**
   Streaming **OSC 1337 `SetUserVar`** parser (works over local shells, WSL, and SSH without temp files), `user-var-changed` Lua event, `window:new_tab(opts)` / `window:get_tabs()` / `window:focus_tab_by_id()` / `window:send_text_to_tab()`, and `pane:get_tab_id()` / `pane:get_user_vars()` / `pane:get_selection()` / `pane:get_visible_text()` / `pane:get_screen_text()`.
3. **Tier 3 — Opt-in Local IPC, `termica ctl` CLI, and Built-in MCP Server (`termica ctl mcp`):**
   Zero-dependency local Named Pipe (Windows) / Unix domain socket (Linux/macOS) control plane plus a native stdio MCP server built directly into the `termica` binary.

---

## Enabling in `termica.lua`

```lua
local termica = require("termica")
local config = termica.config_builder()

-- Allow harness notifications and opt-in local IPC for `termica ctl` / MCP
config.terminal.notifications = "allow"
config.terminal.ipc = true

-- Optional: Agent Hub HUD, tab badges, 7-harness launcher, and context send
require("modules.agent_hub").setup(config, {
  toggle_key = "Ctrl+Shift+A",
  send_context_key = "Ctrl+Shift+E",
  toast_on_background_attention = true,
  show_hud = true,
  format_tabs = true,
})

return config
```

You can also enable IPC for a single launch with `termica --ipc`.

Every tab automatically exports `TERMICA_TAB_ID=<id>` and (when IPC is enabled) `TERMICA_IPC_SOCKET=<pipe-or-socket>` to its child process environment.

---

## Supported User Variables (`OSC 1337 SetUserVar`)

Harnesses report structured state by emitting `ESC ] 1337 ; SetUserVar=<NAME>=<BASE64> BEL` (or `ST`), or by calling `termica ctl set-var <NAME> <VALUE>`:

| Variable | Values / Purpose |
|---|---|
| `AGENT_NAME` | `opencode`, `omp`, `pi`, `claude`, `codex`, `antigravity`, `copilot` |
| `AGENT_STATE` | `thinking`, `running`, `tool`, `waiting`, `approval`, `done`, `error`, `idle` |
| `AGENT_TASK` | Optional short label of the current tool call or task |
| `AGENT_MODEL` | Optional active model name |

Shared helper scripts for hooks and wrappers live in `integrations/lib/termica-agent.ps1` (PowerShell) and `integrations/lib/termica-agent.sh` (POSIX sh).

---

## Harness Setup

| Harness | Hooks / Plugin / Wrapper | MCP Config (`termica ctl mcp`) |
|---|---|---|
| **OpenCode** | Copy `integrations/opencode/termica-plugin.ts` to `~/.config/opencode/plugins/` | Merge `integrations/opencode/opencode.json` into `opencode.json` |
| **OMP (Oh My Pi)** | Copy `integrations/omp/termica-extension.ts` to `~/.omp/agent/extensions/termica.ts` | Merge `integrations/omp/mcp.json` into OMP MCP settings |
| **Pi (`pi-coding-agent`)** | Copy `integrations/pi/termica-extension.ts` to `~/.pi/agent/extensions/termica.ts` | Merge `integrations/pi/mcp.json` into Pi MCP settings |
| **Claude Code** | Merge `integrations/claude/settings.hooks.json` into `~/.claude/settings.json` | Merge `integrations/claude/mcp.json` into `.mcp.json` (or `claude mcp add termica -- termica ctl mcp`) |
| **Codex CLI** | Copy `integrations/codex/notify-hook.ps1` / `.sh` and set `notify` in `~/.codex/config.toml`; for approvals see [Adapters](#adapters) | Merge `[mcp_servers.termica]` from `integrations/codex/config.toml` |
| **Antigravity-CLI** | Launch via `integrations/antigravity/agy-termica.ps1` / `.sh` (or `Ctrl+Shift+A` → `6`); for approvals see [Adapters](#adapters) | Merge `integrations/antigravity/mcp.json` |
| **GitHub Copilot CLI** | Copy `integrations/copilot/hooks.json` to `.github/hooks/termica.json` | Merge `integrations/copilot/mcp-config.json` into `~/.copilot/mcp-config.json` |

---

## `termica ctl` CLI Reference

```sh
termica ctl ping
termica ctl list-tabs
termica ctl new-tab [--cwd <dir>] [--no-activate] [--var K=V]... [-- <cmd>...]
termica ctl close-tab [--tab <id>]
termica ctl focus-tab --tab <id>
termica ctl send-text [--tab <id>] [--submit] <text>
termica ctl read-screen [--tab <id>] [--scope visible|selection|scrollback] [--max-lines 200]
termica ctl set-var [--tab <id>] <name> [value]
termica ctl get-vars [--tab <id>]
termica ctl notify [--title <t>] [--level info|warning|error] [--desktop] <body>
termica ctl progress [--tab <id>] <none|normal|error|indeterminate|paused> [0-100]
termica ctl approve [--cwd <dir>] [--agent <name>] [--reason <text>] [--shell <name>] [--timeout <s>] [--observe] [--json] -- <command>
termica ctl approval-report <request_id> <exit_code> [duration_ms]
termica ctl hook <claude|codex|copilot|antigravity> <pre|post|post-failure> [--timeout <s>]
termica ctl mcp
```

Pass `--socket <path>` to target a specific instance; otherwise `termica ctl` uses `TERMICA_IPC_SOCKET` or the active discovery file.

---

## Built-in MCP Tools (`termica ctl mcp`)

| Tool | Description |
|---|---|
| `termica_list_tabs` | List open tabs with `tab_id`, `title`, `cwd`, `command_running`, `attention`, dimensions, and `user_vars` |
| `termica_new_tab` | Open a new tab with optional `command`, `cwd`, `env`, `user_vars`, and `activate` |
| `termica_close_tab` | Close a tab by `tab_id` |
| `termica_focus_tab` | Focus a tab by `tab_id` or 1-based `tab_index` |
| `termica_send_text` | Send text/keystrokes to a tab (optional `submit: true` appends Enter) |
| `termica_read_screen` | Read `visible`, `selection`, or `scrollback` plain text from a tab |
| `termica_set_user_var` | Set or clear a tab user variable (`AGENT_NAME`, `AGENT_STATE`, etc.) |
| `termica_notify` | Show an in-window toast and optionally a desktop notification |
| `termica_set_progress` | Set taskbar/Dock progress state (`none`, `normal`, `error`, `indeterminate`, `paused`) |

---

## Agent approvals

> **Migration from 0.5.** Approvals are on by default
> (`terminal.agent_approval = "ask"`). An agent that types a command into a
> tab through `termica ctl send-text` (text with a line break, or
> `--submit`), `termica ctl new-tab -- <cmd>` or the MCP tools
> `termica_send_text` / `termica_new_tab` now waits until you approve it in
> the window, and gets an error if you deny it or it expires. Set
> `config.terminal.agent_approval = "off"` in `termica.lua` to run them
> straight away as in 0.5; they are still recorded in the run ledger.

termica shows an approval card for each request: the agent, the tab it
came from and the tab it targets, the folder, a risk level (`low`,
`review`, `high`) with its reasons, and the command with control and bidi
characters shown as `^X` and `<U+XXXX>`. Only keys in the window decide,
never IPC or MCP, so an agent cannot answer its own request:

| Key | Does |
|---|---|
| `A` | Approve once |
| `S` | Approve this exact command, in this folder, for this agent, until the window closes (not for `high` risk) |
| `D` | Deny |
| `Tab` | Next pending request |
| `G` | Go to the pane that asked |
| `Escape` | Close the card; the request stays pending |

The keys arm half a second after the card appears, so typing cannot run
through it. A request in a background tab gives the tab an amber dot and
an inbox entry (and a desktop notification while the window is
unfocused); `Ctrl+Shift+A` takes you there and opens the card.
`Ctrl+Shift+J` opens the queue. A request expires after
`terminal.agent_approval_timeout` seconds (default 120) and counts as
denied. Saved allow rules live in the project file; see
[projects.md](projects.md#agent-allow-rules-version-2).

### Asking from a harness hook

`termica ctl approve -- <command>` asks and waits. It exits 0 approved,
1 denied, 2 expired or cancelled, and 3 when termica cannot be reached or
approvals are off. With `--json` it prints
`{"request_id","state","decided_by","message"}`. After running an approved
command, `termica ctl approval-report <request_id> <exit_code>
[duration_ms]` records how it ended. Requests are tied to the pane whose
process asked, never to a claimed `TERMICA_TAB_ID`, so the hook must run
inside a termica tab, and `config.terminal.ipc` must be on.

`termica ctl hook <harness> <pre|post|post-failure>` reads a Claude Code,
Codex, Copilot CLI or Antigravity CLI hook payload on stdin, asks for
shell tool calls, and prints that harness's own allow or deny answer. The
shared scripts wrap it: `integrations/lib/termica-agent.ps1 approve
<harness> <phase> [timeout_s]` and the same in `termica-agent.sh`. If
termica is not on `PATH`, or answers 2 or 3, the hook prints nothing and
the harness asks you itself. An error never becomes *allow*.

### Adapters

Replace `<TERMICA_REPO>` in the hook files with the path to your termica
checkout.

| Harness | Install | What it does |
|---|---|---|
| **Claude Code** | Merge `integrations/claude/settings.hooks.json` into `~/.claude/settings.json` | `PreToolUse` on `Bash` and `PowerShell` returns termica's allow or deny; `PostToolUse` and `PostToolUseFailure` report the exit code. |
| **GitHub Copilot CLI** | Copy `integrations/copilot/hooks.json` to `.github/hooks/termica.json` | `preToolUse` on `bash` and `powershell` returns allow or deny (300 s wait). Copilot's hooks give no call id or exit code, so nothing is reported after the run. |
| **Codex CLI** | Merge `integrations/codex/hooks.json` into `~/.codex/hooks.json` (or `.codex/hooks.json` in a project), then open `/hooks` in Codex and trust the hooks | `PreToolUse` on `Bash` denies what you deny. On approve it says nothing, so Codex's own approval policy still applies after yours. `PostToolUse` reports the exit code. |
| **Antigravity CLI** | Merge `integrations/antigravity/hooks.json` into `~/.gemini/config/hooks.json` (or `.agents/hooks.json` in a project). On Windows, enable `termica-approval-windows` and disable `termica-approval` | `PreToolUse` on `run_command` returns allow or deny (300 s wait). `agy` lets a command run if the hook fails or times out, so a stopped termica means no check. |
| **OpenCode** | Copy `integrations/opencode/termica-plugin.ts` to `~/.config/opencode/plugins/` | `tool.execute.before` asks for `bash` calls and stops denied ones; the exit code is reported after. |
| **Pi** | Copy `integrations/pi/termica-extension.ts` to `~/.pi/agent/extensions/termica.ts` | The `tool_call` handler asks for `bash` calls and blocks denied ones; `tool_result` reports the exit code. |
| **Oh My Pi** | Copy `integrations/omp/termica-extension.ts` to `~/.omp/agent/extensions/termica.ts` | As Pi. |

OpenCode, Pi and Oh My Pi have no per-command prompt of their own to fall
back to, so their adapters also block a request that expired or was
cancelled; when termica cannot be reached (exit 3) the call runs as before.

Try the card with `pwsh -File tools/approval-demo.ps1` in a termica tab.

### The run ledger

Every request and decision, and every ungated `send_text`, is a line in
`agent-ledger.jsonl` in the config folder (`%APPDATA%\termica` on
Windows), with secrets masked. It rotates to `agent-ledger.1.jsonl` at
4 MiB. Run `agent_ledger` from the palette to search it (`agent:claude`,
`state:denied`, `risk:high`, `tab:3`, `cwd:src` and free text);
`export_agent_ledger` saves it, or the current search, as JSON Lines or
CSV. `terminal.agent_ledger = false` keeps it in memory only. From Lua,
`termica.agent_ledger(query, limit)` returns entries and
`window:approval_queue()` the pending requests.

---

## Security Model

- **IPC is off by default** (`config.terminal.ipc = false`).
- When enabled, Windows uses a local-only Named Pipe (`PIPE_REJECT_REMOTE_CLIENTS`) and Linux/macOS uses an owner-only Unix domain socket (`0600`).
- Desktop notifications remain gated by `config.terminal.notifications` (`"deny"` by default).
- With `config.terminal.agent_approval = "ask"` (default), termica runs no command for an agent until you approve it in the window; no IPC or MCP method can approve. `TERMICA_AUTOMATION=1` (test automation only, never on by default) lets automation press the card's keys.

---

## GitHub Enterprise Copilot Budget / Remaining Usage HUD

For GitHub Enterprise accounts (e.g. `https://aptv.ghe.com/settings/copilot/features`), Termica includes a non-blocking usage poller and overlay HUD (`examples/modules/copilot_usage.lua`) that displays your remaining Copilot quota, percentage bar, and reset date without ever blocking the 4 ms Lua render hook.

### 1. Authenticate once with GitHub CLI

```powershell
gh auth login --hostname aptv.ghe.com
```

(Alternatively, set `GH_TOKEN` / `GITHUB_TOKEN`, or rely on an existing local Copilot CLI / VS Code OAuth token in `%LOCALAPPDATA%\github-copilot\apps.json`.)

### 2. Enable automatic background polling in `termica.lua`

Termica can automatically launch and stop the hidden poller for you (no manual background process needed):

```lua
config.terminal.copilot_host = "aptv.ghe.com"
config.terminal.copilot_poll_seconds = 60 -- 15..86400 (default 60)
```

(Or run a manual one-shot check: `pwsh -NoProfile -File "$env:APPDATA\termica\integrations\copilot\ghe-usage-poll.ps1" -HostName aptv.ghe.com -Once`.)
### 3. Enable the HUD in `termica.lua`

```lua
require("modules.copilot_usage").setup(config, {
  host = "aptv.ghe.com",
  position = "bottom_right", -- "top_right" | "bottom_right"
  visible = true,            -- set false to start hidden
  toggle_key = "Ctrl+Shift+G",
  warn_percent = 25,
  critical_percent = 10,
  detail_key = "Ctrl+Shift+U",
})
```

The poller queries `https://api.<host>/copilot_internal/user` and writes only non-sensitive quota metrics (`remaining`, `entitlement`, `percent_remaining`, `overage`, `reset_date`) to `%APPDATA%\termica\integrations\copilot\copilot-usage.json` (`$XDG_CONFIG_HOME/termica/integrations/copilot/copilot-usage.json` on Unix). No tokens are ever written to disk or logged.

### 4. Or display live in `top_bar.toml` / `statusbar.toml` (native `$copilot` module)

Add `$copilot` to `format`, `center_format`, or `right_format` in `top_bar.toml` or `statusbar.toml`:

```toml
right_format = "$copilot  $time"

[copilot]
format = "[$symbol$value]($style)"   # also supports $free, $used, $total, $percentage
symbol = " "
style = "fg:#9ece6a"
style_warning = "fg:#e0af68"
style_critical = "fg:#f7768e bold"
warn_percent = 25
critical_percent = 10
# path = ""  # optional custom JSON snapshot path
```

The bar polls the local JSON snapshot every 5 seconds only when `$copilot` is present in a visible bar (and falls back to the active tab's `COPILOT_BUDGET` user variable if no snapshot file exists).
