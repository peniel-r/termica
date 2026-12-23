#!/usr/bin/env python3
"""Generate the configuration and key reference from termica's C sources.

The runtime has no standalone schema: settings_known_key, statusbar_known_key,
module_id and the key tables define it. Defaults come from the corresponding
initializers. Fail on unfamiliar source shapes rather than publish a partial
reference. Python 3.8+; run from any directory.
"""

import argparse
import ast
import hashlib
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def source(name):
    # Sources live in module folders (src/config, src/ui, ...); find by name.
    matches = sorted((ROOT / 'src').rglob(name))
    if len(matches) != 1:
        raise ValueError('expected exactly one src/**/' + name + ', found ' + str(len(matches)))
    return matches[0].read_text(encoding='utf-8')


def function(text, name):
    match = re.search(r'\b' + re.escape(name) + r'\([^;]*?\)\s*\n\{(.*?)\n\}', text, re.S)
    if not match:
        raise ValueError('cannot find function ' + name)
    return match.group(1)


def require(pattern, text, label, flags=0):
    match = re.search(pattern, text, flags)
    if not match:
        raise ValueError('cannot find ' + label)
    return match


def quoted(text):
    return re.findall(r'"([^"\\]*(?:\\.[^"\\]*)*)"', text)


def c_string(text):
    return ast.literal_eval('"' + text + '"')


def code(value):
    return '`' + str(value).replace('`', '\\`').replace('|', '\\|').replace('\n', '\\n') + '`'


def write_table(lines, columns, rows):
    lines.extend(['| ' + ' | '.join(columns) + ' |',
                  '| ' + ' | '.join('---' for _ in columns) + ' |'])
    lines.extend('| ' + ' | '.join(row) + ' |' for row in rows)
    lines.append('')


def settings_reference(settings, lua_engine, header):
    tables = {
        'font': ['face', 'size', 'cell_height', 'cell_width', 'rendering', 'ligatures', 'fallback'],
        'window': ['opacity', 'corner_radius', 'backdrop', 'background_image', 'decoration', 'title_bar', 'tab_bar', 'tab_shape', 'padding',
                   'pane_cards', 'pane_gap', 'pane_padding', 'pane_radius', 'panel_radius', 'statusbar', 'top_bar', 'language', 'high_contrast', 'reduced_motion'],
        'terminal': ['copy_on_select', 'shell', 'osc52', 'notifications', 'program_status_notifications', 'bell', 'cursor_shape', 'command', 'cwd', 'env', 'scrollback_lines', 'ipc', 'ipc_path', 'copilot_host', 'copilot_poll_seconds', 'autosave', 'autosave_seconds', 'attach', 'record_input', 'command_blocks'],
        'cursor': ['enabled', 'shape', 'antialiasing', 'animation_length', 'short_animation_length',
                   'trail_size', 'animate_in_insert_mode', 'unfocused_outline_width', 'smooth_blink',
                   'vfx_mode', 'vfx_opacity', 'vfx_particle_lifetime', 'vfx_highlight_lifetime',
                   'vfx_particle_density', 'vfx_particle_speed', 'vfx_particle_phase', 'vfx_particle_curl'],
        'program_status': ['icons', 'width', 'marquee'],
        'editor': ['command'],
        'colors': ['scheme', 'palette', 'foreground', 'background', 'cursor', 'accent', 'selection_foreground', 'selection_fg', 'selection_background', 'selection_bg'],
    }
    extract_tbl = function(lua_engine, 'extract_config_table')
    dispatched = set(re.findall(r'"(font|window|terminal|cursor|program_status|editor|colors|keys)"', extract_tbl))
    if dispatched != set(tables) | {'keys'}:
        raise ValueError('settings table dispatch changed; update reference')
    for sec, expected in tables.items():
        body = function(lua_engine, 'extract_' + sec)
        found = set(re.findall(r'strcmp\(key,\s*"([^"]+)"\)\s*==\s*0', body))
        if sec == 'colors':
            found.add('scheme')
        if not set(expected).issubset(found):
            raise ValueError('missing keys in extract_' + sec + ': ' + str(set(expected) - found))
    palette = require(r'palette_names\[16\]\s*=\s*\{([^}]*)\}', lua_engine,
                      'palette keys', re.S).group(1)
    tables['colors'] += quoted(palette)
    init = function(settings, 'settings_default')
    constants = {k: v.replace("'", '') for k, v in re.findall(r'^constexpr\s+int\s+(SETTINGS_\w+)\s*=\s*([\d\']+)\s*;', header, re.M)}
    preset = require(r'colors_preset\(&settings->colors,\s*"([^"]+)"\)', init, 'default preset').group(1)

    notes = {
        'font.face': ('font', 'Empty uses the built-in font; otherwise an installed family or font file.'),
        'font.size': ('point_size', 'Number, greater than 0 and at most 200 points.'),
        'font.cell_height': ('cell_height', 'Number from 0.5 to 3.0; multiplier applied to the font line height.'),
        'font.cell_width': ('cell_width', 'Number from 0.5 to 3.0; multiplier applied to the font cell advance.'),
        'font.rendering': ('font_rendering', '`gamma` (also `crisp`; gamma-corrected 1.8 alpha with light hinting for crisp standard-DPI LCD text), `standard` (also `classic`, `oled`; unmodified FreeType grayscale alpha with light hinting), or `hidpi` (also `hi-dpi`, `smooth`, `retina`; unhinted outlines with unmodified alpha for HiDPI/OLED displays).'),
        'font.ligatures': ('ligatures', "Boolean; shape adjacent ASCII cells so the font's programming ligatures render."),
        'font.fallback': (None, 'Array of up to SETTINGS_MAX_FALLBACKS nonempty font families or paths; then OS and Symbols Nerd Font fallback.'),
        'window.opacity': ('panel_opacity', 'Number from 0 to 1.'),
        'window.corner_radius': ('corner_radius', 'Number from 0 to 48 points; macOS-style continuous squircle corner radius for custom frames (`rounded`/`compact`). `0` disables rounding.'),
        'window.backdrop': ('backdrop', '`panel`, `mica`, `mica_alt` (also `mica-alt`), `acrylic`, `glass` (also `liquid_glass`, `liquid-glass`), or `glass_dark` (smoked/obscure variant; also `glass-dark`, `glass_alt`, `glass-alt`, `glass_obscure`).'),
        'window.background_image': (None, 'Optional image drawn behind the terminal and chrome (clipped cleanly to rounded squircle corners). Accepts a path string (relative to `termica.lua`, `~/...`, or absolute; PNG, JPEG, BMP, GIF, ICO, or SVG), `false` / `""` to disable, or a table `{ path, opacity = 0.25, fit = "cover", align_x = 0.5, align_y = 0.5 }`. `fit` accepts `cover`, `contain`, `stretch` (or `fill`), `tile` (or `repeat`), and `center`; `align_x` accepts `0..1` or `"left"` / `"center"` / `"right"`, and `align_y` accepts `0..1` or `"top"` / `"center"` / `"bottom"`. Disabled automatically in high-contrast mode and live-reloaded when edited.'),
        'window.decoration': ('decoration', '`rounded`, `square`, `compact`, or `native`.'),
        'window.title_bar': ('title_bar', 'Boolean; ignored for the native frame.'),
        'window.tab_bar': ('tab_bar', 'Boolean; show the tab strip when more than one tab is open.'),
        'window.tab_shape': ('tab_shape', '`rect` (default; flat rectangular tabs) or `squircle` (continuous-curvature rounded pill tabs matching the window corners). Liquid Glass backdrops always draw capsule tabs.'),
        'window.padding': (None, 'Window insets in logical px (`0..64`): a number for all four sides, or a table `{ left, right, top, bottom }` (`down` is accepted as an alias for `bottom`). `left` and `right` are shared by the tab bar, top bar, status bar, and terminal grid so they align together. Unset sides stay automatic (default 8/12 pt horizontal padding, 0 pt top/bottom with bars).'),
        'window.pane_cards': ('pane_cards', 'Boolean; draw split panes as rounded outlines with a gutter. Unsplit tabs have no pane outline or card padding. Panes have no surface fill, so the window backdrop shows through. Set `false` for the flat edge-to-edge split look.'),
        'window.pane_gap': ('pane_gap', 'Number from 0 to 32 logical px, rounded to the nearest integer. Split-card gutter; the divider is draggable even at zero.'),
        'window.pane_padding': ('pane_padding', 'Number from 0 to 24 logical px, rounded to the nearest integer. Inset between the card border and terminal content.'),
        'window.pane_radius': ('pane_radius', 'Number from 0 to 24 logical px, rounded to the nearest integer. Card corner radius, clamped so content stays inside the corners.'),
        'window.panel_radius': ('panel_radius', 'Number from 0 to 24 logical px, rounded to the nearest integer. Corner radius for docked and floating Lua panels; `0` makes them square.'),
        'window.statusbar': ('statusbar', 'Boolean; show or hide the fixed bottom status bar.'),
        'window.top_bar': ('top_bar', 'Boolean; show or hide the fixed top bar.'),
        'window.high_contrast': ('high_contrast', '`"auto"` follows Windows high contrast (Settings > Accessibility > Contrast themes) and uses its colours; `true` forces a built-in white-on-black scheme with an opaque window; `false` keeps your theme. `Ctrl+Shift+P` > "Turn high contrast on or off" (`toggle_high_contrast`) saves the choice. See [accessibility.md](accessibility.md).'),
        'window.reduced_motion': ('reduced_motion', '`"auto"` follows Windows "Animation effects"; `true` stops the cursor animation and effects, cursor blinking, the status marquee and animated images, and shows Mica instead of the live Liquid Glass backdrop; `false` keeps them. `toggle_reduced_motion` saves the choice.'),
        'window.language': ('language', 'Language of menus, dialogs, toasts and the palette: `"auto"` follows the Windows display language; or a tag such as `"en"` or `"es"` (only the primary subtag is used, so `"es-MX"` selects Spanish). English and Spanish are built in; `<config>/locales/<language>.po` adds or overrides translations. Config errors and CLI output stay in English. See [localization.md](localization.md).'),
        'terminal.copy_on_select': ('copy_on_select', 'Boolean; copy selected text automatically.'),
        'terminal.shell': ('shell', '`auto` selects pwsh, then powershell, then cmd; or choose `pwsh`, `powershell`, or `cmd`.'),
        'terminal.osc52': ('osc52', '`ask`, `allow`, or `deny` for OSC 52 clipboard reads and writes.'),
        'terminal.notifications': ('notifications', '`ask`, `allow`, or `deny` for OSC 9/777 notifications.'),
        'terminal.program_status_notifications': ('program_status_notifications', 'Boolean, default `true`. While the window is not focused, a program status report (OSC 7501) entering `blocked` or `error` shows a desktop notification naming the tab, at most one per pane every 5 seconds.'),
        'terminal.bell': ('bell', '`visual`, `taskbar`, or `none`.'),
        'terminal.cursor_shape': ('cursor_shape', '`auto` follows the program\'s DECSCUSR shape; otherwise `block`, `bar` (also `beam`), `underline` (also `underscore`), or `block_hollow` (also `hollow`, `outline`).'),
        'terminal.command': (None, 'Array of up to SETTINGS_MAX_ARGS argument strings; nonempty element `[1]`. Overrides `shell`; no shell string splitting.'),
        'terminal.cwd': (None, 'Working directory string; empty inherits the parent directory.'),
        'terminal.env': (None, 'Table of up to SETTINGS_MAX_ENV string variables overlaid on the child environment.'),
        'terminal.scrollback_lines': ('scrollback_lines', 'Integer from 0 to SETTINGS_SCROLLBACK_MAX; retained in page-sized increments.'),
        'terminal.ipc': ('ipc', 'Boolean; start the opt-in local IPC control server (Windows named pipe / POSIX Unix domain socket) for `termica ctl` and `termica ctl mcp`.'),
        'terminal.ipc_path': (None, 'Optional custom IPC pipe/socket path; empty uses a per-instance default and writes the discovery file.'),
        'terminal.copilot_host': (None, 'GitHub Enterprise or GitHub.com hostname (e.g. `aptv.ghe.com`) to auto-run the background Copilot usage poller; empty disables auto-polling.'),
        'terminal.copilot_poll_seconds': ('copilot_poll_seconds', 'Integer from 15 to 86400; refresh interval in seconds for the managed Copilot usage poller.'),
        'terminal.command_blocks': ('command_blocks', 'Boolean, default `false`. Show command blocks on screen: the coloured status bar beside each command, the hover buttons (copy command, copy output, copy all, rerun, fold) and folding (`fold_successful`, `unfold_all`). Prompt jumps, `copy_last_command` / `copy_last_output` / `copy_last_failure`, `rerun_last_command`, `pane:blocks()` and the `command-finished` event work either way. Needs shell integration.'),
        'terminal.autosave': ('autosave', 'Boolean, default `false`. Save the window\'s layout (workspaces, tabs, splits, names and folders, no output) while termica runs and when it closes, and restore it on the next plain launch. Closing the last tab deletes the save. See [multiplexer.md](multiplexer.md#autosave-and-attach-on-launch).'),
        'terminal.autosave_seconds': ('autosave_seconds', 'Integer from 5 to 3600, default 60: how often the autosave checks for layout changes. Unchanged layouts are not rewritten.'),
        'terminal.record_input': ('record_input', 'Boolean, default `false`. Also record keystrokes (asciinema `"i"` events) in `toggle_recording` casts. Off by default because typed passwords would be saved; clipboard contents and environment variables are never recorded.'),
        'terminal.attach': (None, 'Mux session name (letters, digits, `-`, `_`); a plain launch attaches to it when its daemon is running, otherwise opens a normal window. Empty (default) turns this off.'),
        'cursor.enabled': ('cursor_fx', 'Boolean; enable smooth spring cursor animation, smooth blink, and visual effects. `false` snaps immediately with classic rendering.'),
        'cursor.shape': ('cursor_shape', 'Alias for `terminal.cursor_shape`: `auto` follows DECSCUSR; otherwise `block`, `bar` (`beam`), `underline` (`underscore`), or `block_hollow` (`hollow`, `outline`).'),
        'cursor.antialiasing': ('cursor_antialiasing', 'Boolean; feather diagonal edges of the stretched cursor polygon during motion.'),
        'cursor.animation_length': ('cursor_animation_length', 'Number from 0 to 5 seconds; critically-damped spring settle time for cursor jumps (`0` disables motion smear).'),
        'cursor.short_animation_length': ('cursor_short_animation_length', 'Number from 0 to 5 seconds; faster settle time for horizontal steps of at most 2 columns (typing).'),
        'cursor.trail_size': ('cursor_trail_size', 'Number from 0 to 1; how much leading corners outrun trailing corners (`0` moves rigidly, `1` stretches fully from origin to target).'),
        'cursor.animate_in_insert_mode': ('cursor_animate_in_insert_mode', 'Boolean; when `false`, bar/beam cursors (`DECSCUSR` insert mode) snap without smear.'),
        'cursor.unfocused_outline_width': ('cursor_unfocused_outline_width', 'Number from 0 to 0.5 cells; outline thickness for unfocused block cursors and `block_hollow`.'),
        'cursor.smooth_blink': ('cursor_smooth_blink', 'Boolean; smoothly fade cursor opacity in and out when terminal cursor blinking is active.'),
        'cursor.vfx_mode': ('cursor_vfx_mode', '`"none"` (also `""`, `"disabled"`, `"off"`), a mode string—`"railgun"`, `"torpedo"`, `"pixiedust"`, `"sonicboom"`, `"ripple"`, or `"wireframe"`—or an array of up to 8 mode strings (e.g. `{ "railgun", "sonicboom" }`).'),
        'cursor.vfx_opacity': ('cursor_vfx_opacity', 'Number from 0 to 1; peak opacity of cursor particles and point highlights.'),
        'cursor.vfx_particle_lifetime': ('cursor_vfx_particle_lifetime', 'Number from 0 to 10 seconds; lifetime of trail particles (`railgun`, `torpedo`, `pixiedust`).'),
        'cursor.vfx_highlight_lifetime': ('cursor_vfx_highlight_lifetime', 'Number from 0 to 10 seconds (also `vfx_particle_highlight_lifetime`); expansion duration of `sonicboom`, `ripple`, and `wireframe` highlights.'),
        'cursor.vfx_particle_density': ('cursor_vfx_particle_density', 'Number from 0 to 100; particles spawned per cell height of cursor travel.'),
        'cursor.vfx_particle_speed': ('cursor_vfx_particle_speed', 'Number from 0 to 2000 logical px/s; base initial speed of trail particles.'),
        'cursor.vfx_particle_phase': ('cursor_vfx_particle_phase', 'Number from 0 to 100; helical phase frequency along travel distance in `railgun` mode.'),
        'cursor.vfx_particle_curl': ('cursor_vfx_particle_curl', 'Number from 0 to 100; angular velocity curl multiplier curving particle trajectories.'),
        'program_status.icons': ('icons', 'Table of up to 32 `app = "icon"` entries, usually one Nerd Font glyph each, shown before the message in place of the app name. They override the built-in icons (cargo, npm, node, docker, git, go, python, java, zig, brew, terraform, kubectl, dotnet, make, claude-code, codex, copilot and others); `""` shows the name instead. App names are the OSC 7501 `app` value: letters, digits, `_ . + -`, at most 32.'),
        'program_status.width': ('program_status_width', 'Integer from 0 to 200: the most columns the message takes in `$program_status`; `0` means no limit.'),
        'program_status.marquee': ('program_status_marquee', 'Boolean; a longer message scrolls from right to left (holding 1.5 s at the start). `false` cuts it with an ellipsis instead.'),
        'editor.command': ('editor_command', 'List of strings: the program and arguments that open a file path you Ctrl+click in the terminal. `{path}`, `{line}` and `{column}` are replaced (line and column are `1` when the text has none); `{path}` is required. Not set: `code --goto` when VS Code is on PATH, otherwise the file\'s default app (never for programs and scripts, which are refused). Example: `{ "nvim-qt", "+{line}", "{path}" }`.'),
        'colors.scheme': ('preset', 'Theme name (from `themes/*.toml`) or built-in preset (`dark`, `default`, `light`); applied before individual overrides.'),
        'colors.palette': ('preset', 'Array of up to 16 `#RRGGBB` strings in ANSI order; entries override the scheme.'),
        'colors.foreground': ('preset', 'Default foreground; `#RRGGBB`.'),
        'colors.background': ('preset', 'Default background; `#RRGGBB`.'),
        'colors.cursor': ('preset', 'Cursor colour; `#RRGGBB`.'),
        'colors.accent': (None, 'Optional active tab accent colour; `#RRGGBB`. Defaults to the built-in frost colour.'),
        'colors.selection_foreground': ('preset', 'Selection foreground; `#RRGGBB`.'),
        'colors.selection_fg': ('preset', 'Alias for `selection_foreground`.'),
        'colors.selection_background': ('preset', 'Selection background; `#RRGGBB`.'),
        'colors.selection_bg': ('preset', 'Alias for `selection_background`.'),
    }
    for key in quoted(palette):
        notes['colors.' + key] = ('preset', 'ANSI palette colour; `#RRGGBB`.')
    actual = {name + '.' + key for name, keys in tables.items() for key in keys}
    if set(notes) != actual:
        raise ValueError('settings descriptions differ from runtime keys: ' + str(set(notes) ^ actual))

    enum_defaults = {
        'shell': '"auto"',
        'osc52': '"deny"',
        'notifications': '"deny"',
        'bell': '"visual"',
        'cursor_shape': '"auto"',
        'cursor_vfx_mode': '"none"',
        'backdrop': '"mica"',
        'decoration': '"native"',
        'tab_shape': '"rect"',
        'font_rendering': '"gamma"',
        'high_contrast': '"auto"',
        'reduced_motion': '"auto"',
    }

    def default(field):
        if field is None:
            return 'unset'
        if field == 'preset':
            return code(preset + ' preset')
        if field == 'font':
            return code('""')
        if field == 'icons':
            return code('{}') + ' (built-in icons)'
        if field == 'editor_command':
            return code('{}') + ' (VS Code or the default app)'
        assignment = require(r'\.' + field + r'\s*=\s*([^,\n]+)', init, 'default ' + field).group(1).strip()
        if assignment in constants:
            assignment = constants[assignment]
        if field in enum_defaults:
            return code(enum_defaults[field])
        return code(assignment.rstrip('f'))

    lines = []
    for table, names in tables.items():
        if table == 'colors':
            lines.extend([
                '### `config.theme` and `config.colors`', '',
                'Termica includes a TOML theme engine. Place `<name>.toml` theme files in:', '',
                r'- **Windows**: `%APPDATA%\termica\themes` (fallback: `~/.config/termica/themes`)',
                '- **Linux / macOS**: `$XDG_CONFIG_HOME/termica/themes` (fallback: `~/.config/termica/themes`)', '',
                'Select a theme in `termica.lua` with `config.theme = "tokyo-night"` or `config.colors.scheme = "tokyo-night"`. Individual `config.colors.*` keys override the loaded theme. Edits to the active theme `.toml` file trigger live reload. See [`examples/themes/`](../examples/themes/) for examples.', '',
                'To follow the Windows light/dark app mode, give a pair: `config.theme = { light = "catppuccin-latte", dark = "tokyo-night" }`. A side left out uses the built-in `light` or `dark` theme. The theme switches live when the mode changes. Individual `config.colors.*` keys apply on top of the theme chosen at start-up and on reload; a live switch loads the other theme as it is. While following, runtime theme changes last until the next mode change or restart and are not saved.', '',
                'Theme files support `name`, `author`, `variant`, a `[colors]` table or flat keys, `palette`, named ANSI colours, Alacritty/WezTerm-style colour subtables, and an optional active-tab `accent`.', '',
                'Lua APIs: `termica.themes.list()`, `termica.themes.load(name)`, `termica.themes.dirs()`, `window:set_theme(name)`, `window:get_theme()`, and `window:cycle_theme([delta])`, plus `termica.list_themes()` (each theme\'s id, name, variant and colours), `termica.preview_theme(name)` (apply without saving) and `termica.get_appearance()` (`"light"` or `"dark"`). The `theme_picker` action (default `Ctrl+Shift+Alt+P`) opens a picker with colour swatches: arrows preview, typing filters, Enter keeps and Escape restores. The `cycle_theme` action, the picker and Lua theme switches persist to `ui_overrides.toml`, except while following the system.', '',
                'Install themes from [Gogh](https://github.com/Gogh-Co/Gogh):', '',
                '```powershell',
                'termica themes gogh',
                'termica themes gogh --list --filter solar',
                'termica themes gogh "Ayu Mirage" "Monokai Pro"',
                'termica themes gogh --all',
                'termica themes list',
                '```', '',
            ])
        else:
            lines.extend(['### `config.' + table + '`', ''])
        rows = []
        for name in names:
            field, desc = notes[table + '.' + name]
            for constant, value in constants.items():
                desc = re.sub(r'\b' + constant + r'\b', value, desc)
            rows.append((code(name), default(field), desc))
        write_table(lines, ('Key', 'Default', 'Meaning / accepted value'), rows)
        if table == 'window':
            lines.extend([
                '**Zen mode:** Press `Ctrl+Shift+Z` to hide the title bar, tab strip, and both status bars. Termica centers itself at 85% of the current monitor’s usable width and height (Wayland compositors control positioning). Press it again to restore the previous placement and current configured chrome. Zen mode pauses managed Copilot polling and scheduled bar updates; in-flight Lua jobs can finish. The mode is not saved.', '',
                'To rebind the toggle, set `config.keys["Ctrl+Shift+Z"] = termica.action.DisableDefaultAssignment` and bind another chord to `termica.action.ToggleZenMode`. Lua draw hooks can read `ctx.zen_mode`.', '',
            ])
    return lines


def statusbar_reference(status, header):
    constants = dict(re.findall(r'^#define\s+(STATUSBAR_\w+)\s+(\d+)\b', header, re.M))
    height_max = constants['STATUSBAR_HEIGHT_MAX']
    width_max = constants['STATUSBAR_IMAGE_WIDTH_MAX']
    max_custom = constants['STATUSBAR_MAX_CUSTOM']
    max_images = constants['STATUSBAR_MAX_IMAGES']
    ids = function(status, 'module_id')
    modules = re.findall(r'key_is\(name,\s*"([^"]+)"\)\s*\)\s*return\s+STATUSBAR_(\w+)', ids)
    if not modules:
        raise ValueError('no statusbar modules found')
    known = function(status, 'statusbar_known_key')
    common_part = known.split('if (id == STATUSBAR_', 1)[0]
    common = re.findall(r'key_is\(key,\s*"([^"]+)"\)', common_part)
    pieces = re.split(r'if \(id == STATUSBAR_(\w+)\)', known)
    module_keys = dict(zip(pieces[1::2], pieces[2::2]))
    if set(module_keys) != {identifier for _, identifier in modules} - {'GIT_BRANCH', 'USER', 'HOSTNAME', 'CPU'}:
        raise ValueError('statusbar module keys changed; inspect generator')
    defaults = function(status, 'set_module_defaults')
    generic = defaults.split('m = &sb->modules[STATUSBAR_', 1)[0]
    chunks = re.split(r'm = &sb->modules\[STATUSBAR_(\w+)\];', defaults)
    module_defaults = dict(zip(chunks[1::2], chunks[2::2]))
    if set(module_defaults) != {identifier for _, identifier in modules}:
        raise ValueError('statusbar defaults changed; inspect generator')
    top = function(status, 'statusbar_default')

    def field_default(text, obj, field):
        pattern = r'snprintf\(' + obj + r'->' + field + r',\s*sizeof\s+' + obj + r'->' + field + r',\s*"%s",\s*"([^"\\]*(?:\\.[^"\\]*)*)"\)'
        matches = re.findall(pattern, text, re.S)
        if matches:
            return code('"' + c_string(matches[-1]) + '"')
        match = re.search(obj + r'->' + field + r'\s*=\s*([^;]+);', text)
        if match:
            return code(match.group(1).strip().rstrip('f'))
        if re.search(obj + r'->' + field + r'\[0\]\s*=\s*\'\\0\';', text):
            return code('""')
        return None

    lines = ['### Top-level settings', '']
    root_keys = re.findall(r'key_is\(key,\s*"(\w+)"\)', function(status, 'parse_toml').split('else if (apply_table', 1)[0])
    if set(root_keys) != {'format', 'center_format', 'right_format', 'height'}:
        raise ValueError('statusbar top-level keys changed: ' + str(root_keys))
    rows = []
    for key in root_keys:
        if key == 'height':
            default_val = field_default(top, 'sb', 'height')
            if default_val is None:
                require(r'memset\(sb,\s*0,\s*sizeof\s*\*sb\)', top, 'zeroed statusbar')
                default_val = code('0')
            rows.append((code(key), default_val,
                         'Integer, logical pixels (`0` = auto from font metrics; values above ' + height_max + ' are clamped to ' + height_max + ').'))
        else:
            default_val = field_default(top, 'sb', key)
            if default_val is None:
                raise ValueError('missing statusbar container default')
            rows.append((code(key), default_val, 'String; layout for this container.'))
    write_table(lines, ('Key', 'Default', 'Meaning'), rows)
    face = field_default(top, 'sb', 'font')
    size = field_default(top, 'sb', 'point_size')
    if not face or not size:
        raise ValueError('missing statusbar font default')
    lines.extend(['### `[font]`', ''])
    write_table(lines, ('Key', 'Default', 'Meaning'), [
        (code('face'), face, 'Font family or file; empty uses the built-in font.'),
        (code('path'), face, 'Legacy alias for `face`.'),
        (code('size'), size, 'Number, 9 to 200 points inclusive.'),
    ])
    known_font = set(re.findall(r'key_is\(key,\s*"([^"]+)"\)', function(status, 'apply_font')))
    if known_font != {'face', 'path', 'size'}:
        raise ValueError('statusbar font keys changed')
    descriptions = {
        'format': 'Module template.', 'symbol': 'Symbol in the module template.',
        'style': 'Style applied by `$style`.',
        'truncation_length': 'Trailing directory components, 0 for the full path; 0–64.',
        'home_symbol': 'Replacement for the home directory.',
        'ahead': 'Git ahead marker.', 'behind': 'Git behind marker.',
        'diverged': 'Git diverged marker.', 'dirty': 'Git dirty marker.',
        'clean': 'Git clean marker.', 'conflicted': 'Git conflict marker.',
        'style_success': 'Successful command style.', 'style_failure': 'Failed command style.',
        'symbol_success': 'Successful command symbol.', 'symbol_failure': 'Failed command symbol.',
        'min_time': 'Minimum duration in milliseconds, 0–3600000.',
        'time_format': 'Local-time `strftime` format.',
        'idle': 'Resting glyph override; empty uses the built-in glyph.',
        'bars': 'Number of equalizer bars, 2–64.',
        'framerate': 'Cava update framerate in FPS, 5–120.',
        'hide_when_silent': 'Boolean; collapse `$cava` when all bars are silent.',
        'bar_chars': 'UTF-8 glyph ramp from lowest to highest level (at least 2 glyphs).',
        'bar_style': 'Bar rendering style: `glyphs` (default, text ramp via `bar_chars`), `bars` (bottom-aligned native vertical bars), or `centered` (vertically centered symmetric bars).',
        'bar_width': 'Native bar width in logical pixels (`bars`/`centered` styles), 1–16.',
        'bar_gap': 'Gap between native bars in logical pixels (`bars`/`centered` styles), 0–16.',
        'bar_height': 'Maximum native bar height in logical pixels (`0` = auto from status bar height; 0–' + height_max + ').',
        'cava_path': 'Optional path to the `cava` binary; empty searches `PATH`.',
        'path': 'UTF-8 folder; empty follows the active shell working directory, falling back to the application startup directory. Relative paths resolve from the application startup directory.',
        'display': 'What `$value` shows: `both` (default), `percent` (percentage only), or `quantity` (used/total or remaining/total only).',
        'style_warning': 'Style applied when remaining quota is at or below `warn_percent` (or on auth error).',
        'style_critical': 'Style applied when remaining quota is at or below `critical_percent`.',
        'warn_percent': 'Warning threshold percentage (0–100).',
        'critical_percent': 'Critical threshold percentage (0–100).',
    }
    for name, identifier in modules:
        names = [key for key in common if key != 'symbol' or identifier != 'BUSY']
        names += re.findall(r'key_is\(key,\s*"([^"]+)"\)', module_keys.get(identifier, ''))
        if len(set(names)) != len(names) or any(key not in descriptions for key in names):
            raise ValueError('unknown statusbar module key for ' + name)
        lines.extend(['### `[' + name + ']`', ''])
        if name in ('user', 'hostname'):
            lines.extend(['Local effective account name.' if name == 'user' else 'Local host name.',
                          'Cached at startup; no shell integration required. Remote SSH identity is not inferred. Unavailable values hide the module.', ''])
        if name in ('ram', 'cpu', 'disk'):
            notes = {
                'ram': 'Physical RAM: used is total minus available. Linux uses MemAvailable; macOS treats free plus inactive pages as available (inactive cached pages are reclaimable, not necessarily unused). Windows uses available physical memory.',
                'cpu': 'System-wide busy CPU time over the interval between successful samples, summed across all logical cores and normalized to 0–100%. The first sample primes the counters; no value appears until a valid interval is available.',
                'disk': 'Capacity of the filesystem containing the selected folder, not directory size or I/O throughput. Used is physical total minus filesystem free blocks; `$free` is space available to the caller, so reserved blocks can make it differ from total minus used.',
            }
            lines.extend([notes[name], ''])
        if name == 'copilot':
            lines.extend(['Remaining GitHub Enterprise / Copilot quota read from the local JSON snapshot written by `integrations/copilot/ghe-usage-poll.ps1` (or `.sh`) every 5 seconds when `$copilot` is present in a visible bar. Supports `$value`, `$free`, `$used`, `$total`, and `$percentage`, falling back to the active tab\'s `COPILOT_BUDGET` user variable. `path` defaults to `%APPDATA%\\termica\\integrations\\copilot\\copilot-usage.json` (or `~/.config/termica/integrations/copilot/copilot-usage.json`).', ''])
        if name == 'program_status':
            lines.extend(['The active pane\'s most urgent program status record (OSC 7501): blocked, then error, working, done and idle, newest first. `$symbol` is the app\'s icon followed by a space (see `config.program_status.icons`) and `$value` the message, falling back to the title and then the state word; an app without an icon shows as `app: message`. The message is fitted to `config.program_status.width` columns and scrolls when longer. Empty when the pane has no records.', ''])
        per_module = {
            ('program_status', 'style_warning'): 'Style applied while the record is `blocked`.',
            ('program_status', 'style_critical'): 'Style applied when the record is `error`.',
        }
        rows = []
        for key in names:
            field = 'min_time_ms' if key == 'min_time' else key
            value = (code('"both"') if key == 'display' else
                     code('"glyphs"') if key == 'bar_style' else
                     field_default(module_defaults[identifier], 'm', field) or
                     field_default(generic, 'm', field))
            if value is None:
                raise ValueError('missing default for ' + name + '.' + key)
            rows.append((code(key), value, per_module.get((name, key), descriptions[key])))
        write_table(lines, ('Key', 'Default', 'Meaning'), rows)
    known_image = set(re.findall(r'key_is\(key,\s*"([^"]+)"\)', function(status, 'apply_image_entry')))
    if known_image != {'path', 'height', 'width', 'scale_mode'}:
        raise ValueError('statusbar image keys changed: ' + str(known_image))
    lines.extend([
        '### `[image.<name>]`', '',
        'Up to ' + max_images + ' named inline image modules can be defined as `[image.<name>]` tables and placed anywhere in `format`, `center_format`, or `right_format` using `$image.<name>`. SVG files are rasterized crisply at HiDPI via PlutoSVG (with `currentColor` bound to the active theme foreground); raster pixmaps (PNG, JPEG, BMP, GIF, ICO on Windows; BMP elsewhere) are also supported. Relative paths resolve next to `statusbar.toml` first, then from the working directory; `~/` expands to the home directory. See [`examples/statusbar-images.toml`](../examples/statusbar-images.toml) and [`examples/termica-banner.svg`](../examples/termica-banner.svg).', '',
    ])
    write_table(lines, ('Key', 'Default', 'Meaning'), [
        (code('path'), code('""'), 'Path to an SVG or raster image file.'),
        (code('height'), code('0'), 'Integer, logical pixels (`0` = fit the status bar; values above ' + height_max + ' are clamped to ' + height_max + ').'),
        (code('width'), code('0'), 'Integer, logical pixels (`0` = preserve aspect ratio; values above ' + width_max + ' are clamped to ' + width_max + ').'),
        (code('scale_mode'), code('"linear"'), '`linear` (smooth filtering, recommended for SVGs/banners) or `nearest` (crisp pixel art / small icons).'),
    ])
    known_custom = set(re.findall(r'key_is\(key,\s*"([^"]+)"\)', function(status, 'apply_custom_entry')))
    if known_custom != {'format', 'symbol', 'style', 'style_warning', 'style_critical', 'display'}:
        raise ValueError('statusbar custom keys changed: ' + str(known_custom))
    lines.extend([
        '### `[custom.<name>]`', '',
        'Up to ' + max_custom + ' named Lua-backed status bar modules can be styled in TOML (`[custom.<name>]`, referenced via `$custom.<name>`) and populated from `termica.lua` with `termica.statusbar.register(name, fn_or_opts)` or `termica.statusbar.set(name, value)`. Modules returning `nil`, `false`, or `""` collapse cleanly with their trailing space. When the Lua provider returns usage fields (`used`/`remaining` + `total`, or `percentage` + `quantity`), templates also substitute `$percentage`, `$used`, `$total`, and `$free` and honor `display`.', '',
    ])
    write_table(lines, ('Key', 'Default', 'Meaning'), [
        (code('format'), code('"[$symbol$value]($style)"'), 'Module template (`$symbol`, `$value`, `$percentage`, `$used`, `$total`, `$free`, `$style`).'),
        (code('symbol'), code('""'), 'Default symbol in `$symbol` unless overridden dynamically by the Lua return table.'),
        (code('style'), code('""'), 'Normal style applied by `$style`.'),
        (code('style_warning'), code('"fg:#e0af68"'), 'Style applied when the Lua return table sets `severity = "warn"`.'),
        (code('style_critical'), code('"fg:#f7768e bold"'), 'Style applied when the Lua return table sets `severity = "crit"`.'),
        (code('display'), code('"both"'), 'What `$value` shows when usage metrics are returned: `both` (default), `percent`, or `quantity`.'),
    ])
    return lines


def key_reference(keys):
    names_body = require(r'KEY_NAMES\[\]\s*=\s*\{(.*?)\n\};', keys, 'key names', re.S).group(1)
    names = re.findall(r'\{\s*"([^"]+)",\s*SDL_SCANCODE_(\w+)\s*\}', names_body)
    actions_body = require(r'ACTION_NAMES\[\]\s*=\s*\{(.*?)\n\};', keys, 'actions', re.S).group(1)
    labelled = re.findall(r'\{\s*"([^"]+)",\s*KEY_ACTION_(\w+),\s*"([^"]*)"\s*\}', actions_body)
    actions = [(name, identifier) for name, identifier, _ in labelled]
    labels = {name: label for name, _, label in labelled}
    if len(labelled) != len(re.findall(r'KEY_ACTION_\w+', actions_body)):
        raise ValueError('unrecognised action table entry')
    if not names or not actions:
        raise ValueError('empty key names or actions')
    reverse = {}
    for name, scancode in names:
        reverse.setdefault(scancode, name)
    action_by_id = {identifier: name for name, identifier in actions}
    defaults = function(keys, 'keys_default')
    bindings = re.findall(r'keys_set\(map,\s*SDL_SCANCODE_(\w+),\s*(\w+),\s*KEY_ACTION_(\w+)\s*\);', defaults)
    if not bindings or len(bindings) != len(re.findall(r'\bkeys_set\s*\(', defaults)):
        raise ValueError('unrecognised default binding syntax')
    mods = {'cs': 'Ctrl+Shift+', 'csa': 'Ctrl+Shift+Alt+', 'as': 'Alt+Shift+', 'ca': 'Ctrl+Alt+', 'KEY_MOD_CTRL': 'Ctrl+', 'KEY_MOD_SHIFT': 'Shift+'}
    rows = []
    for scancode, mod, action in bindings:
        if scancode not in reverse or action not in action_by_id or mod not in mods:
            raise ValueError('unrecognised default binding ' + str((scancode, mod, action)))
        rows.append((code(mods[mod] + reverse[scancode]), code(action_by_id[action])))
    lines = ['## Default key bindings', '']
    write_table(lines, ('Chord', 'Action'), rows)
    lines.extend(['## Actions', '', 'Every action is also listed in the command palette (`Ctrl+Shift+P`) with its description and current chord.', ''])
    write_table(lines, ('Action', 'Description'),
                [(code(name), labels[name]) for name, _ in actions if name != 'none'] + [(code('none'), 'Removes a default binding.')])
    lines.extend(['## Accepted key names', '', ', '.join(code(name) for name, _ in names) + '.', ''])
    return lines


def generate():
    settings, header, lua_engine, status, status_header, keys, keys_header = (
        source(name) for name in ('settings.c', 'settings.h', 'lua_engine.c', 'statusbar.c', 'statusbar.h', 'keys.c', 'keys.h')
    )
    inputs = ('settings.c', 'settings.h', 'lua_engine.c', 'lua_engine.h',
              'lua_render.c', 'lua_render.h', 'ui_settings.c',
              'statusbar.c', 'statusbar.h', 'keys.c', 'keys.h', 'colors.c', 'input.c')
    digest = hashlib.sha256()
    for name in inputs:
        digest.update((name + '\0' + source(name) + '\0').encode('utf-8'))
    max_status = require(r'#define\s+STATUSBAR_MAX_BYTES\s+(\d+)', status, 'statusbar size limit').group(1)
    max_keys = require(r'#define\s+KEY_BINDINGS_MAX\s+(\d+)', keys_header, 'key binding limit').group(1)
    lines = [
        '# Configuration and key binding reference', '',
        '<!-- Generated by tools/generate-reference.py; do not edit this file. -->', '',
        '<!-- Source SHA-256: ' + digest.hexdigest() + ' -->', '',
        'Key names and defaults are generated from the Lua settings, status bar and key-binding implementation. When those sources change, review the explanatory notes in `tools/generate-reference.py`, then regenerate with `python tools/generate-reference.py`; use `--check` to detect stale output.', '',
        'On Windows, files live in `%APPDATA%\\termica\\`: `termica.lua`, `statusbar.toml`, and `top_bar.toml`. On Linux and macOS they use `$XDG_CONFIG_HOME/termica/` or `~/.config/termica/`. All three (plus any `.lua` modules imported via `require()` or `termica.add_to_config_reload_watch_list`) reload live. Invalid live edits retain the previous configuration; unknown keys are ignored. Interactive window hotkeys (opacity, backdrop, bar/tab visibility) persist separately in `ui_overrides.toml` and are reconciled automatically when `termica.lua` changes those keys. Maximum bar file size: ' + max_status + ' bytes.', '',
        '## `termica.lua`', '',
        '`termica.lua` embeds a Lua 5.4 runtime with full `io`/`os` standard libraries, a 32 MiB memory cap, and execution-time watchdogs (100 ms on load, 4 ms per hook invocation). Return a nested config table—optionally starting from `local termica = require("termica"); local config = termica.config_builder()`. See [`examples/termica.lua`](../examples/termica.lua).', '',
    ]
    lines += settings_reference(settings, lua_engine, header)
    lines.extend(['### `config.keys`', '',
                  'Accepts both chord-map entries (`["Ctrl+V"] = "paste"` or `= function(window, pane) ... end`) and array entries (`{ key = "V", mods = "CTRL|SHIFT", action = termica.action.Paste }`), up to ' + max_keys + ' total bindings. `none` (`termica.action.DisableDefaultAssignment`) removes a default binding. For example:', '',
                  '```lua', 'config.keys = {', '  ["Ctrl+V"] = termica.action.Paste,', '  ["Ctrl+Shift+Q"] = termica.action.DisableDefaultAssignment,', '  { key = "U", mods = "CTRL|SHIFT", action = termica.action_callback(function(win, pane) win:toast("info", pane:get_cwd()) end) },', '}', '```', '',
                  'Chords consist of modifiers followed by one key, joined with `+` (or `|` in array `mods`). Modifiers are `Ctrl` (`Control`), `Shift`, `Alt`, and `Super` (`Gui`, `Win`, `Meta`). Names ignore case, spaces, hyphens, and underscores. Bindings use physical SDL scancodes, not characters: `plus` and `equals` name the same physical key. `Ctrl+V` is unbound by default and reaches the shell. See the generated lists below.', '',
                  'Keyboard tab changes show a two-second toast with the 1-based tab number and its title/directory label, including when tabs are hidden. `toggle_tab_bar` (default `Ctrl+Shift+H`) toggles `window.tab_bar`, immediately refits the terminal, and saves the override to `ui_overrides.toml`.', '',
                  '### Lua events and 2D rendering (`termica.on`)', '',
                  '- `render-background` / `render-overlay`: `function(ctx)` receives a retained `DrawContext` with read-only metrics (`width`, `height`, `scale`, `grid_left`, `grid_top`, `grid_width`, `grid_height`, `cell_width`, `cell_height`, `time_ms`, `focused`, `active_tab`, `tab_count`, `backdrop`, `opacity`) and 2D drawing methods (`fill_rect`, `stroke_rect`, `rounded_rect`, `line`, `text`, `image`, `request_redraw`). Draw lists are cached in C until state changes or `request_redraw(ms)` expires.',
                  '- `format-tab-title`: `function(tab)` receives `{ tab_index, tab_id, is_active, title, cwd, command_running, attention, user_vars }` and returns a string (cached until tab/title/cwd/user-var/attention state changes).',
                  '- `config-reloaded` / `window-config-changed`: `function(window)` receives a `WindowProxy`.', '',
                  '### Hybrid TOML bar loader & custom bar modules (`termica.load_toml`, `termica.statusbar`)', '',
                  '- `termica.load_toml(path)`: Parses a TOML file via the embedded C `tomlc17` parser (up to 256 KiB; relative paths resolve against `termica.config_dir` first, `~/` expands to home) and registers it with the live-reload file watcher.',
                  '- `termica.parse_toml(str)`: Parses an in-memory TOML string into a Lua table.',
                  '- `termica.statusbar.merge(dst, src)`: Deep-merges TOML preset/fragment tables.',
                  '- `config.statusbar` / `config.top_bar`: Optional tables using the exact `statusbar.toml` schema that layer over the on-disk TOML files without modifying them. Set `inherit = false` inside either table to ignore the disk TOML file and start from built-in defaults.',
                  '- `termica.statusbar.register(name, fn_or_opts)`: Registers a `$custom.<name>` provider (`interval_ms` >= 250 ms or `0` for event/push-only, `on_change = true` to refresh on tab/cwd/command/user-var changes, `update = function(window, pane) ... end`).',
                  '- `termica.statusbar.set(name, value)` / `termica.statusbar.refresh([name])`: Pushes an immediate custom module value or schedules an immediate `update` refresh.', '',
                  '## `statusbar.toml` and `top_bar.toml`', '',
                  '`statusbar.toml` configures the fixed bottom bar; `top_bar.toml` independently configures the fixed top bar below the title/tab strip. Enable each under `window` in `termica.lua` with `statusbar` (default `true`) and `top_bar` (default `false`). Both files share the schema and defaults below, with independent fonts, heights, images, and module options. Height `0` uses that bar\'s font metrics; explicit heights are logical pixels capped at 96, scaled for HiDPI. Hidden bars reserve no space.', '',
                  'The three top-level format strings contain `$module` tokens, `$image.<name>` tokens, `$custom.<name>` tokens, and literals. Each module has a template: `$symbol` and `$value` are substituted, and `[text]($style)` applies its style. A space immediately following an empty module is dropped. Style tokens are `fg:#RRGGBB`, `bg:#RRGGBB`, `bold`, `italic`, `underline`, and `dim`.', '',
                  'Directory, git and command data depend on shell integration: source the matching script in [`shell/`](../shell/) after prompt initialization. The busy animation is fixed; only its resting icon is configurable.', '',
                  'RAM, CPU and disk metrics are local to the machine running termica, never the remote host of an SSH session. Native Windows, Linux and macOS sampling runs on a worker thread once per second, only for modules present in enabled status-bar containers; unavailable metrics hide their modules. RAM and disk default to `used/total (percentage)` and CPU to `percentage`. Bytes use decimal (1000) `B`, `KB`, `MB`, `GB`, `TB`, `PB`, and `EB`; percentages always have one decimal place and a `%` suffix. Resource templates also substitute `$percentage`, `$used`, `$total`, and `$free`, both inside and outside `[text]($style)` groups; capacity fields are empty for CPU.', ''])
    lines += statusbar_reference(status, status_header)
    lines += key_reference(keys)
    lines.extend(['## Search and mouse', '',
                  'In the search overlay, Enter/F3 moves to the next match; Shift+Enter/Shift+F3 moves to the previous match; Alt+C toggles case sensitivity, Alt+R toggles regex, and Escape closes search. These overlay shortcuts are not `[keys]` actions.', '',
                  'Drag, double-click, or triple-click to select cells, a word, or a line; Alt+drag selects a block. Shift+drag or wheel takes the mouse back from applications tracking it. Ctrl+click opens an allowed OSC 8 or detected HTTP, HTTPS, or mailto link.', ''])
    return '\n'.join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true', help='fail if the committed reference is stale')
    args = parser.parse_args()
    output = ROOT / 'docs' / 'configuration.md'
    generated = generate()
    if args.check:
        if not output.exists() or output.read_text(encoding='utf-8') != generated:
            raise SystemExit('docs/configuration.md is stale; run python tools/generate-reference.py')
    else:
        with output.open('w', encoding='utf-8', newline='\n') as stream:
            stream.write(generated)


if __name__ == '__main__':
    main()
