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
right_format  = "$cmd_duration $cmd_status $time  $busy"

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

- **Available modules:** `directory`, `git_branch`, `git_status`, `cmd_status`, `cmd_duration`, `time`, `busy`, `user`, `hostname`, `ram`, `cpu`, `disk`, `copilot`, `cava`, and named `$image.<name>` modules (`[image.<name>]`).
- **Styling:** `[text]($style)` groups accept `fg:#RRGGBB bg:#RRGGBB bold italic underline dim`. A space immediately following an empty module is collapsed automatically.
- **Fonts & height:** Each bar has its own `[font]` (`face`, `size >= 9`) and `height` (`0..96` logical px).
- **Resource metrics (`$ram`, `$cpu`, `$disk`):** Sampled locally once per second on a worker thread only when present in a visible bar (never reflects remote SSH hosts). Supports `$percentage`, `$used`, `$total`, and `$free` with decimal (`1000`) units. `[ram]` and `[disk]` accept `display = "both" | "percent" | "quantity"`.
- **Audio visualizer (`$cava`):** Spawns `cava` only when `$cava` appears in a visible bar.
- **Copilot quota (`$copilot`):** Reads the local JSON snapshot written by `integrations/copilot/ghe-usage-poll.ps1` (or `.sh`) every 5 seconds only when `$copilot` appears in a visible bar. Supports `$value`, `$free`, `$used`, `$total`, `$percentage`, `display = "both" | "percent" | "quantity"`, and automatic `style_warning` / `style_critical` thresholds. See [docs/agent-integrations.md](agent-integrations.md#github-enterprise-copilot-budget--remaining-usage-hud).
- **Inline images (`$image.<name>`):** Supports SVG via PlutoSVG (`currentColor` bound to the active foreground) and raster pixmaps. See [`examples/statusbar-images.toml`](../examples/statusbar-images.toml) and [`examples/termica-banner.svg`](../examples/termica-banner.svg).

See [`docs/configuration.md`](configuration.md#statusbartoml-and-top_bartoml) for every option and default.

## Shell integration

`$directory`, `$git_branch`, `$git_status`, `$cmd_duration`, and `$cmd_status` rely on your shell emitting OSC 7 (working directory) and OSC 133 (prompt/command markers). Termica exports `TERMICA_SHELL_INTEGRATION=1` in child sessions.

Source the matching snippet from [`shell/`](../shell/) **after** your prompt initialization (it wraps Starship, oh-my-posh, or your default prompt):

- **PowerShell** (`$PROFILE`):
  ```powershell
  Invoke-Expression (&starship init powershell)
  . C:\path\to\termica\shell\termica-pwsh.ps1
  ```
- **Bash** (`~/.bashrc`): `source /path/to/termica/shell/termica-bash.sh`
- **Zsh** (`~/.zshrc`): `source /path/to/termica/shell/termica-zsh.sh`

If an integration emits OSC 133 `B` and `D` without `C`, Termica approximates command duration from the last unmodified `Enter` at the marked prompt.
