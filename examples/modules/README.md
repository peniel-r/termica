# Example Lua modules

Small, self-contained modules for termica's embedded Lua 5.4 engine. They are
not shell prompts: they run inside the terminal and use the `termica.lua` hooks
(`render-overlay`, `format-tab-title`, key callbacks) plus the standard Lua
`io`/`os`/`utf8` libraries.

Copy this directory next to your `termica.lua`:

```text
%APPDATA%\termica\            (Windows; falls back to ~/.config/termica/)
$XDG_CONFIG_HOME/termica/     (Linux/macOS; defaults to ~/.config/termica/)
├── termica.lua
└── modules\
    ├── overlay.lua
    ├── hud_clock.lua
    ├── focus_glow.lua
    ├── screensaver.lua
    ├── cheatsheet.lua
    ├── key_tools.lua
    ├── pomodoro.lua
    ├── quick_actions.lua
    ├── tab_titles.lua
    ├── theme.lua
    ├── watermark.lua
    ├── agent_hub.lua
    ├── copilot_usage.lua
    ├── custom_bars.lua
    ├── folder_tree.lua
    ├── serial_console.lua
    └── weather_bar.lua
```

Then enable any combination from `termica.lua`:

```lua
local termica = require("termica")
local config = termica.config_builder()

-- A live clock in the top-right corner.
require("modules.hud_clock").setup({
  position = "top_right",
  show_date = true,
})

-- A pulsing accent border while another window has focus.
require("modules.focus_glow").setup({
  color = "#7aa2f7",
  alpha = 0.55,
})

-- A Matrix-style screensaver after five minutes without keyboard or mouse input.
require("modules.screensaver").setup({
  timeout_seconds = 300,
  interval_ms = 60,
  char_set = "01アイウエオカキクケコ",
})

-- F1 opens a shortcut panel.
require("modules.cheatsheet").setup(config, {
  key = "F1",
})

-- F2 reports pane/tab state; F4 inserts a timestamp at the prompt.
require("modules.key_tools").setup(config)

-- F6 starts/pauses a focus timer; F7 cancels it.
require("modules.pomodoro").setup(config, {
  key = "F6",
  reset_key = "F7",
  work_minutes = 25,
  break_minutes = 5,
})

-- Ctrl+Shift+Space opens a numbered action launcher.
require("modules.quick_actions").setup(config)

-- Apply a preset as a starting point and override a few fields.
require("modules.theme").apply(config, {
  preset = "dark",
  cursor = "#ff7a2a",
  opacity = 0.94,
})

-- Draw a translucent image over the grid. Copy termica-banner.svg next to
-- termica.lua for the default path.
require("modules.watermark").setup({
  path = "termica-banner.svg",
  alpha = 0.18,
})

-- A formatter with the cwd basename and git branch.
require("modules.tab_titles").setup({
  show_git = true,
  max_length = 64,
})

-- Left-docked Liquid Glass folder tree synchronized with the active pane CWD.
require("modules.folder_tree").setup(config, {
  key = "Ctrl+Shift+E",
  width = 260,
  visible = false,
})

-- Ctrl+Shift+L opens the serial console manager; profiles are also in the
-- command palette.
require("modules.serial_console").setup(config, {
  profiles = {
    { name = "ESP32", port = "COM3", baud = 115200 },
    { name = "Switch", port = "COM4", baud = 9600 },
  },
})

return config
```

| Module | What it demonstrates |
| --- | --- |
| `overlay.lua` | Composing several `render-overlay` callbacks behind termica's single hook, `require()` module splitting, and per-layer error isolation with `pcall`. |
| `hud_clock.lua` | Retained overlay drawing, `rounded_rect`, `text`, alpha colours, and animation via `ctx:request_redraw()` on a one-second tick. |
| `focus_glow.lua` | `ctx.focused`, animated alpha, `stroke_rect`, optional translucent dimming, and redraw requests that stop when the window is focused. |
| `screensaver.lua` | `cmatrix`-style rain after a time without input (`ctx.input_idle_ms`), with configurable timeout, density, characters and colours; grid geometry, timed redraws, and animation state that stays within the 4 ms hook budget in large windows. |
| `cheatsheet.lua` | Persistent Lua state across frames, a `config.keys` callback, `window:request_redraw()`, and a centred multi-colour panel. |
| `key_tools.lua` | Pane/Window proxies: `get_cwd`, `get_title`, `get_dimensions`, `is_command_running`, `toast`, and `send_text`. |
| `pomodoro.lua` | A stateful countdown, timed redraws, progress-bar drawing, key-bound start/pause/resume, and `termica.toast` notifications. |
| `quick_actions.lua` | A numbered launcher overlay that calls `window:new_tab()`, `window:reload_config()`, and `pane:send_text()`, with prompt guards. |
| `tab_titles.lua` | `format-tab-title` caching, path shortening, a running-command marker, and reading `.git/HEAD` with `io.open`. |
| `theme.lua` | Config-time composition of `termica.color_presets`, palette copying, and font/opacity overrides. |
| `watermark.lua` | `ctx:image()` with a cached relative SVG/PNG/BMP/JPEG, configurable placement, aspect ratio, and alpha. |
| `agent_hub.lua` | Agentic LLM harness HUD, `user-var-changed` background attention toasts, tab status badges, 7-harness launcher (`window:new_tab(opts)`), and send-selection-to-agent (`pane:get_selection`, `window:send_text_to_tab`). |
| `copilot_usage.lua` | GitHub Enterprise / Copilot remaining quota HUD pill with color-coded progress bar, low-budget warning toasts, and `Ctrl+Shift+U` detail view. |
| `custom_bars.lua` | Hybrid TOML + Lua bar composition (`termica.load_toml`, `termica.statusbar.merge`, `config.statusbar`) and event-driven `$custom.venv`, `$custom.node`, and `$custom.agent` status bar modules (`examples/bars/dev_context.toml`). |
| `weather_bar.lua` | Live `$custom.weather` Nerd Font weather icon + temperature in `statusbar` or `top_bar` fetched asynchronously from `wttr.in` via `curl` (`termica.spawn_async` + `examples/bars/weather.toml` + disk cache + `Ctrl+Shift+Y` forecast toast). |
| `folder_tree.lua` | Left/right Clay sidebar (`termica.panel.register`) synced to the active split pane's CWD (`pane-focus-changed`, `pane-cwd-changed`), backed by `termica.fs.list_dir_async`, per-root LRU cache, sash resize, scroll, and keyboard/mouse navigation. |
| `quick_settings.lua` | Right-docked Clay settings panel for common runtime controls (backdrop, opacity, font size, theme cycle, tab bar toggle, config reload) via `termica.panel` and `termica.*` runtime setting APIs. |
| `serial_console.lua` | Serial console manager like PuTTY or Tera Term: port list with device names, saved profiles, live baud/framing/flow-control changes, line endings, local echo, break, DTR/RTS and connect/disconnect, via `termica.serial`, `termica.panel` and `termica.palette`. |

## Hook ownership

`termica.on(event, fn)` stores **one** callback per event. Loading the modules
works because they register their overlay layers through `modules.overlay`,
which owns the single `render-overlay` hook. If you also want a custom overlay,
add it to the same dispatcher:

```lua
local overlay = require("modules.overlay")

overlay.add(function(ctx)
  if not ctx.focused then
    ctx:stroke_rect(0, 0, ctx.width, ctx.height, "#4c566a80", 2)
  end
end)
```

`tab_titles.setup()` registers `format-tab-title` directly, so it replaces any
other tab-title formatter; comment the other one out.

`folder_tree.setup()` registers `pane-focus-changed` and `pane-cwd-changed`
directly so switching split panes or running `cd` refreshes the workspace root
automatically. Pass `key = false` in options to manage `folder_tree.toggle()`
yourself instead of binding `Ctrl+Shift+E`.

`quick_actions` reserves its `Ctrl+Shift+1`..`Ctrl+Shift+9` chords even while
the menu is closed; those chords are swallowed while the launcher is hidden.
Change `action_prefix` if they collide with your own bindings.

## Smoke test

`tools/lua-modules-smoke-test.lua` stubs the `termica` module and exercises all
of these modules headlessly with fake DrawContext, Window, and Pane objects. It
covers overlay composition/error isolation, clock and glow rendering, the
cheat-sheet toggle, key tools, pomodoro transitions, quick actions, theme
application, watermark image commands, folder-tree panel construction/sync,
and tab-title git parsing:

```bash
lua tools/lua-modules-smoke-test.lua
```

The test needs Lua 5.4 and does not require a built termica binary.

## Performance notes

- Render hooks run with a 4 ms execution budget. Keep them allocation-light and
  avoid `io.popen`, network access, or long loops in an animated layer.
- Draw lists hold at most 512 commands and 16 KiB of text. The retained list is
  cached until window/tab/focus state changes or a layer calls
  `ctx:request_redraw(delay_ms)`.
- `format-tab-title` is cached by termica until the tab title, cwd, active tab,
  or running state changes, so the `.git/HEAD` lookup runs only on rebuilds.
- Overlays draw over terminal content. These modules keep their footprints
  small (a corner badge, a border, a toggled panel), but they are opt-in for
  that reason.
- Declarative UI panels (`folder_tree.lua` and custom `termica.panel` builders)
  use zero Clay arena memory when hidden or unregistered, skip layout solves
  while terminal input/rendering is idle, and run background directory scans on
  the bounded `fs_worker` thread (`FS_MAX_ENTRIES = 512`).
- `pomodoro` counts with wall-clock `os.time()`. If the window is minimized or
  the machine sleeps, the phase catches up on the next overlay evaluation.
- `watermark`'s default `path` is relative to `termica.lua`; copy
  `examples/termica-banner.svg` there or pass an absolute path.
- `theme.apply()` overwrites the palette/foreground/background it manages, so
  call it before any manual per-color overrides you want to keep.

## Using the files from this repository

Running `examples/termica.lua` in place does not put `examples/` on
`package.path`, because termica resolves modules relative to the config
directory. Either copy the `modules/` folder next to your real `termica.lua`, or
add this repository's `examples` directory explicitly:

```lua
package.path = "C:/path/to/termica/examples/?.lua;" ..
               "C:/path/to/termica/examples/?/init.lua;" .. package.path
```

Live reload watches every file loaded through `require()`, so edits to a module
take effect after the usual debounce without restarting termica.

