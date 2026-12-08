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
config.window.decoration = "native"
config.window.title_bar = true
config.window.tab_bar = true
config.window.statusbar = true
config.window.top_bar = false

config.terminal.shell = "auto"
config.terminal.copy_on_select = false
config.terminal.osc52 = "deny"
config.terminal.notifications = "deny"
config.terminal.bell = "visual"
config.terminal.cursor_shape = "auto"
config.terminal.scrollback_lines = 10000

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

-- Optional 2D overlay drawing (retained and cached until state changes):
termica.on("render-overlay", function(ctx)
  if not ctx.focused then
    ctx:stroke_rect(0, 0, ctx.width, ctx.height, "#4c566a80", 2)
  end
end)

return config
