# Status Bars & Shell Integration

Termica supports two independent, live-reloading bars outside the terminal grid:
- **Bottom status bar:** `%APPDATA%\termica\statusbar.toml` (enabled by default via `config.window.statusbar = true` in `termica.lua`; falls back to `~/.config/termica/statusbar.toml`)
- **Top bar:** `%APPDATA%\termica\top_bar.toml` (disabled by default; enable via `config.window.top_bar = true` in `termica.lua`; falls back to `~/.config/termica/top_bar.toml`)

On Linux and macOS, both live under `$XDG_CONFIG_HOME/termica/` or `~/.config/termica/`.

## Bar layout & modules (`statusbar.toml` / `top_bar.toml`)

Both files share the [Starship](https://starship.rs)-style schema: three layout containers (`format`, `center_format`, `right_format`) populated with `$module` tokens and `[module]` tables.

```toml
format        = "$directory"
center_format = "$git_branch $git_status"
right_format  = "$program_status $cmd_duration $cmd_status $time  $busy"

[directory]
format = "[$symbol $value]($style)"
style  = "fg:#9ccfd8 bold"
truncation_length = 1
```

Example `top_bar.toml` using local system metrics:

```toml
format        = "$user@$hostname"
center_format = "$ram $cpu"
right_format  = "$disk $time"
height        = 0  # 0 = automatic from bar font metrics; explicit logical px capped at 96
```

- **Available modules:** `directory`, `git_branch`, `git_status`, `cmd_status`, `cmd_duration`, `time`, `busy`, `user`, `hostname`, `ram`, `cpu`, `disk`, `copilot`, `program_status`, `cava`, named `$image.<name>` modules (`[image.<name>]`), and Lua-backed `$custom.<name>` modules (`[custom.<name>]`).
- **Styling:** `[text]($style)` groups accept `fg:#RRGGBB bg:#RRGGBB bold italic underline dim`. A space immediately following an empty module is collapsed automatically.
- **Fonts & height:** Each bar has its own `[font]` (`face`, `size >= 9`) and `height` (`0..96` logical px).
- **Resource metrics (`$ram`, `$cpu`, `$disk`):** Sampled locally once per second on a worker thread only when present in a visible bar (never reflects remote SSH hosts). Supports `$percentage`, `$used`, `$total`, and `$free` with decimal (`1000`) units. `[ram]` and `[disk]` accept `display = "both" | "percent" | "quantity"`.
- **Audio visualizer (`$cava`):** Spawns `cava` only when `$cava` appears in a visible bar.
- **Copilot quota (`$copilot`):** Reads the local JSON snapshot written by `integrations/copilot/ghe-usage-poll.ps1` (or `.sh`) every 5 seconds only when `$copilot` appears in a visible bar. Supports `$value`, `$free`, `$used`, `$total`, `$percentage`, `display = "both" | "percent" | "quantity"`, and automatic `style_warning` / `style_critical` thresholds. See [docs/agent-integrations.md](agent-integrations.md#github-enterprise-copilot-budget--remaining-usage-hud).
- **Program status (`$program_status`):** The active pane's most urgent OSC 7501 report: the app's icon (`$symbol`) and its message (`$value`), or `app: message` for an app without an icon. Empty when there is none. Icons, the message width and scrolling are set in `termica.lua`, for example `config.program_status.icons["my-agent"] = "󰚩"`, `config.program_status.width = 32` and `config.program_status.marquee = true`. `style_warning` applies while it is `blocked` and `style_critical` when it is `error`.
- **Inline images (`$image.<name>`):** Supports SVG via PlutoSVG (`currentColor` bound to the active foreground) and raster pixmaps. See [`examples/statusbar-images.toml`](../examples/statusbar-images.toml) and [`examples/termica-banner.svg`](../examples/termica-banner.svg).

See [`docs/configuration.md`](configuration.md#statusbartoml-and-top_bartoml) for every option and default.

## Hybrid Lua TOML loader & custom `$custom.<name>` modules

By default, Termica loads `statusbar.toml` and `top_bar.toml` directly in C with zero Lua execution on frame renders. When you want reusable TOML presets, conditional bar switching, or custom dynamic segments, `termica.lua` acts as a **TOML module loader and custom provider host** without overwriting your `.toml` files on disk:

```lua
local termica = require("termica")
local config = termica.config_builder()

-- 1. Load one or more TOML presets/fragments (auto-watched for live reload)
--    and layer them over statusbar.toml (set `inherit = false` to replace it):
local dev_bar = termica.load_toml("bars/dev_context.toml")
config.statusbar = termica.statusbar.merge(dev_bar, {
  directory = { truncation_length = 2 },
})

-- 2. Register a custom `$custom.k8s` module styled by `[custom.k8s]` in TOML:
termica.statusbar.register("k8s", {
  symbol = "󱃾 ",
  style = "fg:#7dcfff bold",
  style_warning = "fg:#e0af68 bold",
  interval_ms = 5000,   -- >= 250 ms, or 0 for event/push-only
  on_change = true,     -- also refresh on tab, CWD, command, or SetUserVar changes
  update = function(_window, pane)
    local ctx = pane and pane:get_user_var("KUBE_CTX") or ""
    if ctx == "" then return nil end -- nil / "" / false collapses cleanly
    return {
      value = ctx,
      severity = ctx:find("prod", 1, true) and "warn" or "ok",
    }
  end,
})

return config
```

Custom providers run only on timer/event ticks (guarded by the 4 ms Lua hook watchdog) and only when `$custom.<name>` is referenced in a visible bar; frame rendering reads cached C strings at native speed. Return a string/number, `nil`/`false` to hide, or a table (`{ value, symbol, style, severity = "ok"|"warn"|"crit", used, remaining, total, percentage, quantity, bytes }`)—which automatically participates in `[custom.<name>] display = "both" | "percent" | "quantity"`. For network/CLI providers (such as `curl` against `wttr.in`), use `termica.spawn_async(argv, opts, cb)` + `termica.statusbar.set(...)` so the UI never blocks; see [`examples/bars/weather.toml`](../examples/bars/weather.toml), [`examples/modules/weather_bar.lua`](../examples/modules/weather_bar.lua), [`examples/bars/dev_context.toml`](../examples/bars/dev_context.toml), and [`examples/modules/custom_bars.lua`](../examples/modules/custom_bars.lua).

## Shell integration

`$directory`, `$git_branch`, `$git_status`, `$cmd_duration`, and `$cmd_status` rely on your shell emitting OSC 7 (working directory) and OSC 133 (prompt/command markers). Termica exports `TERMICA_SHELL_INTEGRATION=1` in child sessions.

Source the matching snippet from [`shell/`](../shell/) **after** your prompt initialization (it wraps Starship, oh-my-posh, or your default prompt):

- **PowerShell** (`$PROFILE`):
  ```powershell
  Invoke-Expression (&starship init powershell)
  . "$env:LOCALAPPDATA\Programs\termica\shell\termica-pwsh.ps1"
  ```
  That is where `install.ps1` puts it; the release zip and a source checkout have the same script in their `shell\` folder.
- **Bash** (`~/.bashrc`): `source /path/to/termica/shell/termica-bash.sh`
- **Zsh** (`~/.zshrc`): `source /path/to/termica/shell/termica-zsh.sh`

If an integration emits OSC 133 `B` and `D` without `C`, Termica approximates command duration from the last unmodified `Enter` at the marked prompt.
