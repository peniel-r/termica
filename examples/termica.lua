-- Example termica.lua configuration (WezTerm-style nested config + Lua hooks).
-- Place at %APPDATA%\termica\termica.lua (Windows)
-- or $XDG_CONFIG_HOME/termica/termica.lua (~/.config/termica/termica.lua).

local termica = require("termica")
local config = termica.config_builder()

-- You can split modules next to termica.lua and import them with require().
-- Any required .lua file is automatically watched for live reload:
--   local theme = require("themes.my_theme")

config.font.face = ""
config.font.size = 11.0
config.font.ligatures = true
-- config.font.fallback = { "Consolas", "Segoe UI Emoji" }

config.window.opacity = 0.95
config.window.backdrop = "mica"
-- config.window.background_image = {
--   path = "wallpaper.png", -- relative to termica.lua, ~/..., or absolute (PNG/JPEG/BMP/GIF/ICO/SVG)
--   opacity = 0.25,         -- 0..1
--   fit = "cover",          -- "cover" | "contain" | "stretch" | "tile" | "center"
--   align_x = 0.5,          -- 0..1 or "left" | "center" | "right"
--   align_y = 0.5,          -- 0..1 or "top" | "center" | "bottom"
-- }
config.window.decoration = "native"
config.window.title_bar = true
config.window.tab_bar = true
config.window.pane_cards = true      -- rounded cards only in split tabs
config.window.pane_gap = 10
config.window.pane_padding = 6
config.window.pane_radius = 10       -- split pane corners
config.window.panel_radius = 10      -- Lua docked/floating panel corners; 0 = square
config.window.statusbar = true
config.window.top_bar = false

config.terminal.shell = "auto"
config.terminal.copy_on_select = false
config.terminal.osc52 = "deny"
config.terminal.notifications = "deny"
config.terminal.bell = "visual"
config.terminal.cursor_shape = "auto"
config.terminal.scrollback_lines = 10000

-- Neovide-style elastic cursor smear, smooth blink, and particle/highlight VFX:
config.cursor.enabled = true
config.cursor.animation_length = 0.15
config.cursor.short_animation_length = 0.04
config.cursor.trail_size = 1.0
config.cursor.smooth_blink = false
-- config.cursor.vfx_mode = "railgun" -- "railgun", "torpedo", "pixiedust", "sonicboom", "ripple", "wireframe", or { "railgun", "sonicboom" }

config.colors.scheme = "dark"
-- config.colors.cursor = "#88c0d0"

-- Both chord-map and array-style key bindings are supported:
config.keys = {
  ["Ctrl+V"] = termica.action.Paste,
  ["Ctrl+Shift+U"] = function(window, pane)
    window:toast("info", "Active cwd: " .. pane:get_cwd())
  end,
  {
    key = "F5",
    mods = "CTRL",
    action = termica.action_callback(function(window, _pane)
      window:reload_config()
    end),
  },
}

-- Optional custom tab title formatting:
termica.on("format-tab-title", function(tab)
  local label = tab.title ~= "" and tab.title or tab.cwd
  if label == "" then
    label = "Tab " .. tab.tab_index
  end
  return string.format(" %d: %s ", tab.tab_index, label)
end)

-- Optional 2D overlay drawing (retained and cached until state changes).
-- `termica.on` keeps one callback per event; modules/overlay.lua fans that
-- single hook out to several layers so it composes with the modules below:
--
-- local overlay = require("modules.overlay")
-- overlay.add(function(ctx)
--   if not ctx.focused then
--     ctx:stroke_rect(0, 0, ctx.width, ctx.height, "#4c566a80", 2)
--   end
-- end)

-- Optional module showcase. Copy examples/modules next to this file first;
-- see examples/modules/README.md. `tab_titles` replaces the format-tab-title
-- hook above, so comment that one out before enabling it.
--
-- require("modules.hud_clock").setup({ position = "top_right", show_date = true })
-- require("modules.focus_glow").setup({ color = "#7aa2f7" })
require("modules.screensaver").setup({ timeout_seconds = 300, interval_ms = 60 })
-- require("modules.cheatsheet").setup(config, { key = "F1" })
-- require("modules.key_tools").setup(config)
-- require("modules.pomodoro").setup(config, { key = "F6", reset_key = "F7" })
-- require("modules.quick_actions").setup(config)
-- require("modules.theme").apply(config, { preset = "dark" })
-- require("modules.watermark").setup({ path = "termica-banner.svg" })
-- require("modules.tab_titles").setup({ show_git = true })
-- require("modules.custom_bars").setup(config, { preset = "bars/dev_context.toml" })
-- require("modules.weather_bar").setup(config, { bar = "top_bar", location = "", units = "m" })
-- require("modules.folder_tree").setup(config, { key = "Ctrl+Shift+E", width = 260, visible = false })
-- require("modules.serial_console").setup(config, {
--   key = "Ctrl+Shift+L",
--   profiles = { { name = "My board", port = "COM3", baud = 115200 } },
-- })

return config
