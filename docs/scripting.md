# Lua Configuration & Scripting (`termica.lua`)

Termica embeds a **PUC-Rio Lua 5.4** engine for main configuration, multi-module imports, custom key callbacks, tab-title formatting, and retained 2D background/overlay rendering.

- **Windows:** `%APPDATA%\termica\termica.lua` (falls back to `%XDG_CONFIG_HOME%\termica\termica.lua`, then `~/.config/termica/termica.lua`)
- **Linux / macOS:** `$XDG_CONFIG_HOME/termica/termica.lua` or `~/.config/termica/termica.lua`

See [`examples/termica.lua`](../examples/termica.lua) for a complete starting template and [`docs/configuration.md`](configuration.md) for every field and default.

## Nested configuration & modules

`termica.lua` returns a nested configuration table (`font`, `window`, `terminal`, `colors`, `keys`), optionally built from `termica.config_builder()`:

```lua
local termica = require("termica")
local config = termica.config_builder()

config.font.size = 13.0
config.window.backdrop = "glass_dark"
config.colors.scheme = "dark"

return config
```

### Importing modules (`require`)

`<config_dir>/?.lua` and `<config_dir>/?/init.lua` are automatically prepended to `package.path`. Every `.lua` file loaded through `require()` is automatically tracked for live reload, and you can watch files outside the config directory explicitly with `termica.add_to_config_reload_watch_list(path)`.

Live reloads are debounced (50 ms) and evaluated transactionally in a fresh Lua VM—syntax errors, runtime errors, type/range violations, or missing font faces keep the previous configuration and VM intact and display an error toast.

## Built-in `termica` module

| Symbol | Description |
|---|---|
| `termica.config_builder()` | Returns a fresh nested config table pre-populated with defaults |
| `termica.config_dir` | Resolved configuration directory path |
| `termica.platform` | `"windows"`, `"macos"`, or `"linux"` |
| `termica.version` | Termica build version string |
| `termica.color_presets` | `{ dark = ..., light = ... }` preset tables |
| `termica.action` | Canonical action constants (`Copy`, `Paste`, `NewTab`, `DisableDefaultAssignment`, etc.) |
| `termica.action_callback(fn)` | Wraps a key-action `function(window, pane)` |
| `termica.on(event, fn)` | Registers an event hook (pass `nil` to unregister) |
| `termica.add_to_config_reload_watch_list(path)` | Adds an extra file path to the live-reload watcher |
| `termica.toast(level, message)` | Shows an in-window toast (`"info"`, `"warning"`, `"error"`) |
| `termica.log_info(msg)` / `log_warn` / `log_error` | Writes to stdout/stderr |
| `termica.reload_config()` | Schedules a deferred configuration reload |
| `termica.list_themes()` | Every theme as `{ id, name, variant, background, foreground, colors = { 16 "#rrggbb" } }` |
| `termica.preview_theme(name)` | Shows a theme without saving it; returns `true` or `false, err` |
| `termica.get_appearance()` | The system appearance, `"light"` or `"dark"` |
| `termica.language()` | The UI language in use, such as `"en"` or `"es"` ([localization.md](localization.md)) |
| `termica.tr(text)` | The translation of an English chrome string in the current language, or `text` itself when there is none; never formats |

## Key bindings & callbacks

`config.keys` accepts both chord-map entries and array entries (`{ key = ..., mods = ..., action = ... }`):

```lua
config.keys = {
  ["Ctrl+V"] = termica.action.Paste,
  ["Ctrl+Shift+Q"] = termica.action.DisableDefaultAssignment,
  ["Ctrl+Shift+U"] = function(window, pane)
    window:toast("info", "CWD: " .. pane:get_cwd())
  end,
  {
    key = "F5",
    mods = "CTRL",
    action = termica.action_callback(function(window, _pane)
      window:reload_config()
    end),
  },
}
```

### `WindowProxy` & `PaneProxy`

Callbacks receive short-lived `(window, pane)` proxies that become invalid as soon as the callback returns (calling methods on a stashed proxy later raises a safe Lua error):

- **`window` methods:** `toast(level, msg)`, `set_opacity(0..1)`, `set_backdrop(name)`, `set_font_size(pt)`, `new_tab([opts])` (accepts optional `{ command, cwd, env, user_vars, activate }`; returns `tab_id` or `false`), `close_tab([tab_index])`, `activate_tab(tab_index)` / `switch_tab(tab_index)`, `focus_tab_by_id(tab_id)`, `get_tabs()`, `pending_attention()` (the panes `next_attention` would visit, in order: `{ pane, reason, seen, waited_ms }`; `seen` marks a pane whose program is still blocked after its attention was cleared), `send_text_to_tab(tab_id, text)`, `next_tab()`, `prev_tab()`, `toggle_tab_bar()`, `reload_config()`, `request_redraw()`, `get_dimensions()` (`{ pixel_width, pixel_height, columns, rows, display_scale, active_tab, tab_count }`).
- **`pane` methods:** `send_text(str)`, `get_title()`, `get_cwd()`, `is_command_running()`, `attention()` (`"blocked"`, `"failed"`, `"notification"`, `"bell"`, `"done"` or `nil`), `program_status()` (the pane's OSC 7501 records, see `program-status-changed`), `blocks()` (the pane's command blocks, oldest first: `{ id, state, command, exit_code, duration_ms, folded, output_rows }`; `state` is `running` or `done`, `exit_code` and `duration_ms` are `nil` when unknown), `get_dimensions()` (`{ columns, rows }`), `get_tab_id()`, `get_user_vars()`, `get_user_var(name)`, `set_user_var(name, value)`, `get_selection()`, `get_visible_text()`, `get_screen_text([max_lines])`, `export_text{ format = "text" | "html", scope = "all" | "visible" | "selection" }` (defaults `"text"` and `"all"`; HTML is a standalone page with the theme colours; `nil` when the scope is empty).
### Command palette entries (`termica.palette.register`)

`Ctrl+Shift+P` opens the command palette. Add your own commands to it:

```lua
termica.palette.register{
  label = "Deploy staging",            -- what the palette lists and matches
  detail = "make deploy",              -- optional, shown on the right
  action = function(window, pane)      -- runs with the active window and pane
    pane:send_text("make deploy ENV=staging\r")
  end,
}
-- or: termica.palette.register("Deploy staging", function(window, pane) ... end)
```

Registering a label again replaces the earlier entry. Lua commands are
listed with the actions under the `>` prefix and run under the same time
budget as key-binding callbacks.

## Events (`termica.on`)

| Event | Signature | Caching / behavior |
|---|---|---|
| `render-background` | `function(ctx)` | Drawn after panel/backdrop, before title bar and terminal content |
| `render-overlay` | `function(ctx)` | Drawn after status bars, before search overlay and toasts |
| `format-tab-title` | `function(tab)` | Receives `{ tab_index, tab_id, is_active, title, cwd, command_running, attention, user_vars }`; return a string (cached until tab/title/cwd/user-var/attention state changes) |
| `user-var-changed` | `function(window, pane, name, value)` | Fired when OSC 1337 `SetUserVar` or `termica ctl set-var` updates or clears a tab user variable |
| `program-status-changed` | `function(window, pane, records)` | Fired at most once per pane per output batch when a program's OSC 7501 status records change. `records` is an array sorted by `id` of `{ id, app, title, message, state, kind, progress, updated_ms }`: `state` is `idle`, `working`, `done`, `blocked` or `error`; `kind` (`permission`, `question`, `auth`) and `progress` (0–100) are `nil` when absent; `app` is inherited from the nearest ancestor id. Text is already stripped of control, bidi and zero-width characters. The tables are copies. |
| `command-finished` | `function(window, pane, block)` | Fired once when a shell reports that a command ended (OSC 133 `D`, or a new prompt after a command that never sent `D`). `block` is a table as returned by `pane:blocks()`. Needs shell integration. |
| `config-reloaded` | `function(window)` | Fired after a successful live reload |
| `window-config-changed` | `function(window)` | Window configuration notification hook |

## 2D `DrawContext` primitives

`render-background` and `render-overlay` record commands into a bounded C display list (`LUA_RENDER_MAX_CMDS = 512`, `LUA_RENDER_TEXT_ARENA = 16 KiB`). Lists are cached in C and only re-evaluated when window size, scale, active/total tabs, focus, opacity, backdrop, or config state changes, or when `ctx:request_redraw(delay_ms)` wakes an animation timer.

**Read-only properties:** `ctx.width`, `ctx.height`, `ctx.scale`, `ctx.grid_left`, `ctx.grid_top`, `ctx.grid_width`, `ctx.grid_height`, `ctx.cell_width`, `ctx.cell_height`, `ctx.time_ms`, `ctx.focused`, `ctx.active_tab`, `ctx.tab_count`, `ctx.backdrop`, `ctx.opacity`, `ctx.idle_ms`, `ctx.input_idle_ms`, `ctx.grid_idle_ms`.

The idle times are milliseconds: `input_idle_ms` since the last keyboard or
mouse input, `grid_idle_ms` since the active pane's last output, and `idle_ms`
since the later of the two. `modules/screensaver.lua` uses `input_idle_ms` for
its timeout.

**Methods:**
- `ctx:fill_rect(x, y, w, h, color)`
- `ctx:stroke_rect(x, y, w, h, color [, thickness])`
- `ctx:rounded_rect(x, y, w, h, radius, fill_color [, border_color])`
- `ctx:line(x1, y1, x2, y2, color)`
- `ctx:text(str, x, y, color [, { bold = bool, italic = bool, bar_font = bool }])`
- `ctx:image(path, x, y, w, h [, alpha])` (cached PNG/JPEG/BMP/SVG texture; relative paths resolve next to `termica.lua`)
- `ctx:request_redraw(delay_ms)` (clamped to `16..60000` ms)

Colors accept `"#RRGGBB"`, `"#RRGGBBAA"`, or `{ r, g, b [, a] }` (`0..255`).


## Hybrid TOML bar loader & custom status bar modules

`termica.lua` can load external `.toml` files via the C `tomlc17` parser, compose `statusbar.toml` / `top_bar.toml` overlays in memory, and back `$custom.<name>` bar tokens with throttled Lua providers:

- `termica.load_toml(path)` — Parses a `.toml` file (relative to `termica.config_dir`, or `~/...`; max 256 KiB) into a Lua table and registers it with the live-reload file watcher.
- `termica.parse_toml(toml_string)` — Parses an in-memory TOML string into a Lua table.
- `termica.statusbar.merge(dst, src)` — Deep-merges two bar/module tables, returning `dst`.
- `config.statusbar` / `config.top_bar` — Optional bar tables matching the `statusbar.toml` schema. By default (`inherit = true`), fields layer over the on-disk `statusbar.toml` / `top_bar.toml` without modifying those files; `inherit = false` starts from built-in defaults instead.
- `termica.statusbar.register(name, fn_or_opts)` — Registers one of up to 16 `$custom.<name>` modules. `opts` accepts `format`, `symbol`, `style`, `style_warning`, `style_critical`, `display` (`"both" | "percent" | "quantity"`), `interval_ms` (`0` for event/push-only, else clamped to `>= 250` ms; default `5000`), `on_change` (boolean, default `true`), `value` (initial value), and `update = function(window, pane) ... end`.
- `termica.statusbar.set(name, value)` / `termica.statusbar.refresh([name])` — Pushes a new value directly (e.g. from a key callback or `user-var-changed` hook) or marks one/all custom modules dirty for immediate re-evaluation.
- `termica.spawn_async(argv [, opts], callback)` — Spawns a background subprocess directly from an `argv` array (no shell interpolation, hidden console on Windows) with non-blocking `stdout` capture (up to 64 KiB) and configurable `opts.timeout_ms` (`500..60000`, default `15000`), invoking `callback(exit_code, stdout, timed_out)` on completion without blocking the UI thread.

See [docs/status-bar.md](status-bar.md#hybrid-lua-toml-loader--custom-customname-modules), [`examples/bars/dev_context.toml`](../examples/bars/dev_context.toml), [`examples/bars/weather.toml`](../examples/bars/weather.toml), [`examples/modules/custom_bars.lua`](../examples/modules/custom_bars.lua), and [`examples/modules/weather_bar.lua`](../examples/modules/weather_bar.lua).
## Example modules

[`examples/modules/`](../examples/modules/) contains small optional modules that
showcase the embedded Lua engine. Copy the folder next to `termica.lua` and
`require()` the ones you want:

| Module | Exercises |
|---|---|
| `overlay.lua` | Composing multiple `render-overlay` callbacks behind termica's single hook, with per-layer `pcall` isolation |
| `hud_clock.lua` | Overlay text/rounded rectangles, alpha colours, and `ctx:request_redraw()` for a live clock |
| `focus_glow.lua` | `ctx.focused`, animated alpha borders, and optional dimming |
| `cheatsheet.lua` | Persistent Lua state, a `config.keys` callback, `window:request_redraw()`, and a centred panel |
| `key_tools.lua` | Pane/Window proxies: `get_cwd`, `get_title`, `get_dimensions`, `is_command_running`, `toast`, and `send_text` |
| `pomodoro.lua` | A stateful countdown, timed redraws, progress-bar drawing, and `termica.toast` notifications |
| `quick_actions.lua` | A numbered launcher overlay using `window:new_tab()`, `window:reload_config()`, and `pane:send_text()` |
| `tab_titles.lua` | `format-tab-title` caching, path shortening, and reading `.git/HEAD` with `io.open` |
| `theme.lua` | Config-time composition of `termica.color_presets` plus font/opacity overrides |
| `watermark.lua` | `ctx:image()` with a cached relative SVG/PNG/BMP/JPEG and configurable alpha |
| `agent_hub.lua` | Agentic LLM harness HUD, tab status badges, 7-harness launcher, and send-selection-to-agent (`docs/agent-integrations.md`) |
| `copilot_usage.lua` | GitHub Enterprise / Copilot remaining quota HUD pill, progress bar, and low-budget toasts (`docs/agent-integrations.md`) |
| `custom_bars.lua` | `termica.load_toml()`, `termica.statusbar.merge()`, `config.statusbar`, and `$custom.<name>` Lua bar modules |
| `weather_bar.lua` | Live `$custom.weather` Nerd Font icon + temperature in `statusbar` or `top_bar` via `wttr.in` + `curl` (`termica.spawn_async` + `bars/weather.toml`) |
| `folder_tree.lua` | CWD-synchronized workspace folder tree sidebar using `termica.panel`, `termica.fs.list_dir_async`, `pane-focus-changed`, and `pane-cwd-changed` |
| `serial_console.lua` | Serial console manager panel and palette entries over `termica.serial` (below) |

`termica.on` stores one callback per event. Overlay modules share the hook
through `overlay.lua`, so they can be combined with custom layers:

```lua
require("modules.hud_clock").setup({ show_date = true })
require("modules.focus_glow").setup({ color = "#7aa2f7" })

local overlay = require("modules.overlay")
overlay.add(function(ctx)
  -- custom DrawContext commands
end)
```

See the [module README](../examples/modules/README.md) for options and notes on
hook ownership, the 4 ms hook budget, and the retained draw-list limits. The
headless smoke test is [`tools/lua-modules-smoke-test.lua`](../tools/lua-modules-smoke-test.lua):

```bash
lua tools/lua-modules-smoke-test.lua
```

## Interactive UI overrides (`ui_overrides.toml`)

Because `termica.lua` can contain arbitrary Lua expressions, Termica never rewrites `termica.lua`. Instead, interactive hotkeys (`opacity`, `backdrop`, `statusbar`, `top_bar`, `tab_bar`) persist atomically to a companion `ui_overrides.toml` file in the same config directory. When you edit and reload `termica.lua` and change one of those base values, Termica automatically clears the corresponding override in `ui_overrides.toml` so your Lua edit takes effect.

## Responsiveness & safety guards

Full Lua `io` and `os` standard libraries are available, while UI responsiveness is protected by:
- **Execution-time watchdogs:** `LUA_MASKCOUNT` checks `SDL_GetTicksNS()` every 10,000 VM instructions, aborting config loads after **100 ms** and per-frame hooks / key callbacks after **4 ms**. Catching the error with `pcall` does not lift the limit. Failing or timing-out render/tab hooks are disabled until the next reload and surface a warning toast.
- **32 MiB memory cap:** A custom `lua_Alloc` enforces a 32 MiB ceiling per VM.
- **Generational GC:** Uses Lua 5.4 generational GC with small incremental idle steps (`lua_engine_gc_step`) on timer ticks.

## Serial consoles (`termica.serial`)

A serial console is a tab whose terminal talks to a COM port or tty device
instead of a shell. The ready-made panel is
[`serial_console.lua`](../examples/modules/serial_console.lua); these are the
functions under it:

```lua
local tab, err = termica.serial.open({ port = "COM3", baud = 115200 })
```

| Function | Result |
|---|---|
| `list_ports()` | `{ { name = "COM3", description = "USB Serial (COM3)" }, ... }` |
| `check(settings)` | `true`, or `nil, message` when a setting is wrong |
| `open(settings [, { activate = false }])` | The new tab's id, or `nil, message` for wrong settings |
| `info([tab_id])` | `nil` when that is not a serial console; otherwise its settings, `tab_id`, `connected`, and `cts`, `dsr`, `cd`, `ri` where the port has them |
| `configure(settings [, tab_id])` | Changes only the settings given, on the open port. A new `port` reconnects |
| `send_break([ms [, tab_id]])` | Holds a break for 1 to 5000 ms (default 250) |
| `set_line("dtr" \| "rts", on [, tab_id])` | Drives a control line, unless flow control owns it |
| `connect([tab_id])`, `disconnect([tab_id])` | Open or free the port; the tab stays |

Without a `tab_id` they act on the active pane. All but `list_ports` and `info`
return `nil, message` when they fail. `open` returns a tab id even when the
device cannot be opened: the tab shows why, and Enter in it tries again
(`info(tab).connected` tells which happened).

| Setting | Values | Default |
|---|---|---|
| `port` | `"COM3"`, `"/dev/ttyUSB0"` | required |
| `baud` | A speed the device supports; on Linux, one of the standard speeds | `115200` |
| `data_bits` | `5` to `8` | `8` |
| `parity` | `"none"`, `"odd"`, `"even"`, `"mark"`, `"space"` | `"none"` |
| `stop_bits` | `1`, `1.5` (5 data bits), `2` | `1` |
| `flow` | `"none"`, `"xonxoff"`, `"rtscts"`, `"dsrdtr"` | `"none"` |
| `newline` | What Enter sends: `"cr"`, `"lf"`, `"crlf"` | `"cr"` |
| `implicit_cr` | A received LF also returns to column 1 | `false` |
| `local_echo` | Show what is typed | `false` |
| `dtr`, `rts` | Control lines when the port opens | `true` |

Things to know:

- Many development boards reset when DTR or RTS changes, which opening a port
  does. `dtr = false, rts = false` keeps them low afterwards, but the lines may
  still pulse while the port opens: the driver, not termica, raises them.
- When a device is unplugged the tab stays, with its scrollback; press Enter to
  reconnect. `disconnect` frees the port for another program, such as a
  flashing tool.
- Opening a port runs on the main thread. USB adapters open at once; a
  Bluetooth port whose device is out of reach can freeze the window for some
  seconds.
- Recording and scrollback export work as in any pane. File transfer
  protocols (XMODEM, ZMODEM) are not supported.
- A window attached to a multiplexer session cannot open serial consoles, and
  a restored session reopens a serial tab as a shell.
- On Linux, access to `/dev/tty*` usually needs membership of the `dialout`
  group.
- `termica.serial` is not available to plugins. Text sent to an open serial
  pane (IPC `send_text`, plugins with `terminal_write`) does reach the device.

## Declarative UI Panels & Async Filesystem (`termica.panel`, `termica.fs`, `termica.workspace`)

Termica embeds [Clay](https://github.com/nicbarker/clay) v0.14 so Lua modules can build docked sidebars, top/bottom drawers, and floating overlays alongside terminal splits. Docked and floating panels have rounded backgrounds and outlines, independent of whether terminal split panes use cards.
Set `config.window.panel_radius` in `termica.lua` to change their corner radius (default `10` logical pixels; `0` for square corners).

### `termica.panel.register(spec)`

Registers or updates a UI panel. Fields:

- `id` *(string, required)* — unique panel identifier
- `title` *(string)* — fallback header title when `on_build` is omitted
- `dock` *(`"left"` | `"right"` | `"top"` | `"bottom"` | `"floating"`, default `"left"`)*
- `width`, `height`, `min_width`, `max_width`, `min_height`, `max_height` *(numbers, pixels)*
- `x`, `y`, `z_index` *(for `"floating"` panels)*
- `visible`, `focusable`, `resizable`, `glass`, `scrollable` *(booleans)*
- `on_build(ui, state)` — builds widgets using `UiBuilder` methods (`ui:row`, `ui:column`, `ui:box`, `ui:scroll`, `ui:button`, `ui:text`, `ui:spacer`, `ui:divider`, `ui:begin_box`/`ui:end_box`, `ui:get_scroll`/`ui:set_scroll`) inside the 4 ms hook budget
- `on_event(ev)` — receives `{ type = "click" | "scroll" | "key" | "focus" | "blur", id, button, clicks, key, mods, wheel_y }`

Helpers: `termica.panel.show(id)`, `hide(id)`, `toggle(id)`, `is_visible(id)`, `set_size(id, w, h)`, `focus(id)`, `focused()`, `mark_dirty([id])`, `get_rect(id)`, `metrics()`, `unregister(id)`.

Size changes requested from `on_build` take effect after the current layout pass; they do not start a second build inside the callback.

### `termica.fs.list_dir_async(path, opts, callback)`

Scans a directory asynchronously on a bounded background worker (up to 512 entries) and invokes `callback(entries, err, meta)` on the main loop (`opts`: `{ include_hidden, dirs_first, max_entries, generation }`). Returns `req_id` (passable to `termica.fs.cancel(req_id)`). If the queue is full or the worker is unavailable, returns `nil, err` without scheduling a callback. Clear any loading indicator and let the caller retry.

### Workspace Sync Events & Layout

- `termica.on("pane-focus-changed", function(window, pane) ... end)` — fires when the active pane changes across splits or tabs (read its path with `pane:get_cwd()`).
- `termica.on("pane-cwd-changed", function(window, pane, cwd) ... end)` — fires when the active pane reports an OSC 7 working-directory update.
- `termica.workspace.apply_layout({ panels = { ... }, splits = { ... } })` — batch-updates panel visibility/docks/sizes and split actions cleanly.

See [folder_tree.lua](../examples/modules/folder_tree.lua) for a full CWD-synchronized folder tree sidebar implementation (`require("modules.folder_tree").setup(config, { key = "Ctrl+Shift+E", width = 260, visible = false })`).
