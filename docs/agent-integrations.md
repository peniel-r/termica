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
| **Codex CLI** | Copy `integrations/codex/notify-hook.ps1` / `.sh` and set `notify` in `~/.codex/config.toml` | Merge `[mcp_servers.termica]` from `integrations/codex/config.toml` |
| **Antigravity-CLI** | Launch via `integrations/antigravity/agy-termica.ps1` / `.sh` (or `Ctrl+Shift+A` → `6`) | Merge `integrations/antigravity/mcp.json` |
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

## Security Model

- **IPC is off by default** (`config.terminal.ipc = false`).
- When enabled, Windows uses a local-only Named Pipe (`PIPE_REJECT_REMOTE_CLIENTS`) and Linux/macOS uses an owner-only Unix domain socket (`0600`).
- Desktop notifications remain gated by `config.terminal.notifications` (`"deny"` by default).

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
