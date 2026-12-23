<div align="center">

<img src="assets/icons/termica-256.png" alt="termica" width="128" height="128" />

# termica

**A native terminal emulator for Windows, Linux and macOS, built on [libghostty-vt](https://lib.ghostty.org/vt/), SDL3 and Lua 5.4.**

![Platform](https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-0078D4)
![Language](https://img.shields.io/badge/language-C23-555)
![Config](https://img.shields.io/badge/config-Lua%205.4-000080)
![Status](https://img.shields.io/badge/status-pre--alpha-orange)
![License](https://img.shields.io/badge/license-MIT-green)

</div>

> [!WARNING]
> **termica** is **pre-alpha**. See [PLAN.md](PLAN.md) for the roadmap and
> [known limitations](docs/troubleshooting.md#known-limitations) for platform caveats.

## Highlights

- **Ghostty VT core:** Parsing, screen state, scrollback, reflow, selection semantics, and key/mouse encoding come directly from [libghostty-vt](https://lib.ghostty.org/vt/).
- **Native transports & tabs:** ConPTY on Windows (with bundled OpenConsole for Kitty graphics) and native POSIX PTYs on Linux and macOS, with multi-tab management. Drop files onto a pane to insert their paths quoted for its shell (PowerShell, cmd, bash/zsh/fish, Git Bash, WSL), or `Ctrl`+drop to open a tab there.
- **Sharp rendering & backdrops:** 24-bit color, HarfBuzz-shaped ligatures, five underline styles, Kitty graphics, embedded Lilex & Symbols Nerd Fonts, plus Mica, Acrylic and Liquid Glass on Windows, an optional [background image](docs/configuration.md), squircle tabs, and adjustable window padding.
- **Programmable `termica.lua`:** Embedded Lua 5.4 configuration with `require()` module splitting, keybinding callbacks, `format-tab-title`, retained 2D background/overlay drawing, Clay-backed declarative UI panels (`termica.panel`, `termica.fs.list_dir_async`, `termica.workspace.apply_layout`), and live reload.
- **Serial consoles:** Open COM ports and tty devices in a tab, as in PuTTY or Tera Term, with saved device profiles, live line settings, break and DTR/RTS, from the [`serial_console.lua`](examples/modules/serial_console.lua) panel or your own scripts ([`termica.serial`](docs/scripting.md#serial-consoles-termicaserial)).
- **Hybrid TOML + Lua status bars:** Starship-style [`statusbar.toml` and `top_bar.toml`](docs/status-bar.md) with git, shell duration/status, local CPU/RAM/disk metrics, live `$copilot` quota, Cava visualizer, SVG/pixmap images, `termica.load_toml()` preset composition, and custom Lua-backed `$custom.<name>` segments.
- **Agentic LLM harness integrations:** Streaming OSC 1337 `SetUserVar`, opt-in local IPC, `termica ctl` CLI, built-in stdio MCP server (`termica ctl mcp`), `agent_hub.lua` / `copilot_usage.lua` HUDs, and ready-to-use configs for [OpenCode, OMP, Pi, Claude Code, Codex CLI, Antigravity-CLI, and GitHub Copilot](docs/agent-integrations.md).

## Quick start (Windows)

```powershell
# 1. Install official Zig 0.17.1 from https://ziglang.org/download/
#    Extract it and add its directory to PATH (Git is optional).
zig version  # must print 0.17.1

# 2. Native build (ReleaseFast; output: zig-out/bin)
pwsh -File ./build.ps1

# 3. Build and run (add -NoBuild to launch the existing build)
pwsh -File ./run.ps1
pwsh -File ./run.ps1 -SelfTest
```

See [docs/building.md](docs/building.md) for **Linux**, **macOS**, **WSLg**, **release zips** (`install.ps1`), **CLI flags**, and **ASan/UBSan** builds. If something looks wrong, run `termica.exe doctor`: it checks your configuration, shell and shell integration, PTY, fonts, backdrop and policies, and its output is safe to paste into an issue ([troubleshooting](docs/troubleshooting.md#start-with-termica-doctor)).

## Configuration

Main configuration lives in `%APPDATA%\termica\termica.lua` on Windows (falling back to `~/.config/termica/termica.lua` on both Windows and Unix, or `$XDG_CONFIG_HOME/termica/termica.lua`) and reloads live alongside any imported `.lua` modules:

```lua
local termica = require("termica")
local config = termica.config_builder()

config.font.size = 11.0
config.window.backdrop = "mica"       -- panel | mica | mica_alt | acrylic | glass | glass_dark
config.window.decoration = "native"   -- rounded | square | compact | native
config.window.statusbar = true
config.colors.scheme = "dark"

config.keys = {
  ["Ctrl+V"] = termica.action.Paste,
}

return config
```

- See [`examples/termica.lua`](examples/termica.lua) for a full template with custom callbacks and 2D render hooks.
- [`examples/modules/`](examples/modules/) has small drop-in modules for clocks, overlays, tab titles, pane key helpers, a focus timer, a quick-action launcher, theme presets, SVG watermarks, a Matrix screensaver (`screensaver.lua`), a CWD-synced workspace folder tree sidebar (`folder_tree.lua`), a serial console manager for COM ports and tty devices (`serial_console.lua`), an agentic LLM hub (`agent_hub.lua`), and a Copilot budget HUD (`copilot_usage.lua`).
- Interactive hotkeys (opacity, backdrop, bar/tab visibility) persist separately in `ui_overrides.toml` without overwriting `termica.lua`.
- See [docs/scripting.md](docs/scripting.md) for the Lua API, `DrawContext` primitives, and watchdog limits, and [docs/status-bar.md](docs/status-bar.md) for `statusbar.toml` / `top_bar.toml` and shell integration.

## Default shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+Shift+C` / `Ctrl+Shift+V` | Copy / Paste (`Ctrl+V` passes through to the shell by default) |
| `Ctrl+Shift+T` / `Ctrl+Shift+W` | New tab / Close tab (asks first if something is still running) |
| `Ctrl+Shift+Alt+T` | Reopen the last closed tab (same splits and directories, new shells) |
| `Ctrl+Shift+D` | Duplicate the tab: same program and folder, next to it |
| `Ctrl+Shift+A` | Jump to the tab that needs attention (a program waiting for you, failed or finished command, bell, notification) |
| `Ctrl+Shift+S` | Save the pane's scrollback as text or HTML |
| `Ctrl+Shift+Alt+C` | Copy the pane's scrollback (with colours in rich editors) |
| `Ctrl+Shift+Alt+P` | Theme picker: arrows preview, type to filter, Enter keeps, Esc restores |
| `Ctrl+Shift+→` / `Ctrl+Shift+↓` | Split the pane right / down |
| `Alt+Shift+Arrow` | Move focus to the pane in that direction |
| `Ctrl+Alt+Shift+Arrow` | Resize the pane |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | Next / Previous tab |
| `Ctrl+Shift+F` | Scrollback search (`Enter`/`F3`, `Alt+C` case, `Alt+R` regex, `Esc`) |
| `Ctrl+=` / `Ctrl+-` / `Ctrl+0` | Font zoom in / out / reset |
| `Shift+PgUp` / `Shift+PgDn` | Scroll page up / down |
| `Ctrl+Shift+PgUp` / `Ctrl+Shift+PgDn` | Scroll one line up / down |
| `Ctrl+Shift+=` / `Ctrl+Shift+-` | Panel opacity up / down |
| `Ctrl+Shift+B` / `Ctrl+Shift+H` | Cycle backdrop / Toggle tab bar |
| `Ctrl+Shift+Q` | Quit |

See [docs/configuration.md](docs/configuration.md#default-key-bindings) for all bindings, actions, and mouse gestures.

## Documentation

| Document | Contents |
|---|---|
| [docs/building.md](docs/building.md) | Build prerequisites, platform guides, releases, CLI, tests, and [code duplication review](docs/building.md#code-duplication-review) |
| [docs/scripting.md](docs/scripting.md) | `termica.lua` API, `require()` modules, callbacks, 2D `DrawContext`, serial consoles, Clay UI panels & async filesystem, watchdogs |
| [docs/multiplexer.md](docs/multiplexer.md) | Split panes, workspaces, named saves, and live daemon sessions |
| [docs/tabs-and-panes.md](docs/tabs-and-panes.md) | Rename, colour, icon, pin, reorder and move tabs; move, rotate and equalize panes; layout presets |
| [docs/projects.md](docs/projects.md) | Project workspaces: `.termica.toml` tabs, splits, env, startup commands, theme, and trust |
| [docs/configuration.md](docs/configuration.md) | Generated reference for `termica.lua`, `statusbar.toml`, `top_bar.toml`, and keys |
| [docs/status-bar.md](docs/status-bar.md) | Top & bottom status bars, modules, images, and shell integration snippets |
| [docs/agent-integrations.md](docs/agent-integrations.md) | Agentic LLM harness integrations (OpenCode, OMP, Pi, Claude, Codex, Antigravity-CLI, Copilot), `termica ctl`, and built-in MCP server |
| [docs/troubleshooting.md](docs/troubleshooting.md) | Troubleshooting, known limitations, crash logs, and privacy |
| [docs/accessibility.md](docs/accessibility.md) | Screen readers (UI Automation), high contrast, reduced motion, keyboard access |
| [docs/localization.md](docs/localization.md) | Interface language, the Spanish catalog and your own `.po` translations |
| [docs/updating.md](docs/updating.md) | `termica update`: signed releases, staged install and rollback |
| [docs/plugins.md](docs/plugins.md) | Installing plugins, capabilities and grants, writing a plugin |
| [docs/security.md](docs/security.md) | The security and privacy dashboard and secure input |
| [docs/improvements-plan.md](docs/improvements-plan.md) | Versioned improvement plan, priorities, release gates, and risks |
| [AGENTS.md](AGENTS.md) | Contributor and agent rules: coding, avoiding duplication, branches, CI, and the release flow |
| [DESIGN.md](DESIGN.md) | Architecture, threading invariants, rendering pipeline, and ADRs |
| [PLAN.md](PLAN.md) | Roadmap from v0.0 to v1.0 |
| [docs/perf.md](docs/perf.md) | Throughput and scrolling frame-time measurements |
| [docs/archive/](docs/archive/) | Historical milestone development diary |

## Acknowledgements

Built with [libghostty-vt](https://lib.ghostty.org/vt/), [SDL3](https://libsdl.org) & [SDL3_ttf](https://github.com/libsdl-org/SDL_ttf), [Lua 5.4](https://www.lua.org/), [Clay](https://github.com/nicbarker/clay) v0.14, [tomlc17](https://github.com/cktan/tomlc17), [PCRE2](https://www.pcre2.org/), [Lilex](https://github.com/mishamyrt/Lilex), and [Symbols Nerd Font Mono](https://www.nerdfonts.com). See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for full license texts.

## License

[MIT](LICENSE) © 2026 Peniel Ruiz
