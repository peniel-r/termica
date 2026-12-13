-- Embedded bootstrap for the built-in `termica` Lua module.
-- Executed once per LuaEngine creation with the `termica` module table as `...`.

local termica = ...

function termica.config_builder()
  return {
    font = {
      face = "",
      size = 11.0,
      ligatures = true,
      fallback = {},
    },
    window = {
      opacity = 1.0,
      corner_radius = 18.0,
      backdrop = "mica",
      decoration = "native",
      title_bar = true,
      tab_bar = true,
      statusbar = true,
      top_bar = false,
    },
    terminal = {
      copy_on_select = false,
      shell = "auto",
      osc52 = "deny",
      notifications = "deny",
      bell = "visual",
      cursor_shape = "auto",
      scrollback_lines = 10000,
      ipc = false,
      ipc_path = "",
      copilot_host = "",
      copilot_poll_seconds = 60,
      command = {},
      cwd = "",
      env = {},
    },
    theme = "",
    colors = {
      scheme = "dark",
    },
    keys = {},
  }
end

termica.action = {
  DisableDefaultAssignment = "none",
  None = "none",
  Copy = "copy",
  Paste = "paste",
  ScrollUp = "scroll_up",
  ScrollDown = "scroll_down",
  ScrollPageUp = "scroll_page_up",
  ScrollPageDown = "scroll_page_down",
  ScrollTop = "scroll_top",
  ScrollBottom = "scroll_bottom",
  OpacityUp = "opacity_up",
  OpacityDown = "opacity_down",
  CycleBackdrop = "cycle_backdrop",
  CycleTheme = "cycle_theme",
  FontSizeUp = "font_size_up",
  FontSizeDown = "font_size_down",
  FontSizeReset = "font_size_reset",
  NewTab = "new_tab",
  CloseTab = "close_tab",
  ReopenTab = "reopen_tab",
  DuplicateTab = "duplicate_tab",
  NewTabHere = "new_tab_here",
  NextAttention = "next_attention",
  SaveScrollback = "save_scrollback",
  CopyScrollback = "copy_scrollback",
  NextTab = "next_tab",
  PrevTab = "prev_tab",
  ToggleTabBar = "toggle_tab_bar",
  ToggleZenMode = "toggle_zen_mode",
  Search = "search",
  Quit = "quit",
}

function termica.action_callback(fn)
  if type(fn) ~= "function" then
    error("termica.action_callback expects a function", 2)
  end
  return { __termica_callback = fn }
end

termica.statusbar = termica.statusbar or {}

-- Deep-merge `src` into `dst` (useful for combining `termica.load_toml(...)`
-- presets and module fragments before assigning `config.statusbar` / `config.top_bar`).
function termica.statusbar.merge(dst, src)
  if type(dst) ~= "table" then
    dst = {}
  end
  if type(src) ~= "table" then
    return dst
  end
  for k, v in pairs(src) do
    if type(v) == "table" and type(dst[k]) == "table" then
      termica.statusbar.merge(dst[k], v)
    elseif type(v) == "table" then
      dst[k] = termica.statusbar.merge({}, v)
    else
      dst[k] = v
    end
  end
  return dst
end

-- Wrap Lua's standard file searcher so every `require()`d module path is
-- automatically registered with the live-reload file watcher.
local orig_lua_searcher = package.searchers[2]
if orig_lua_searcher then
  package.searchers[2] = function(name)
    local loader, filepath = orig_lua_searcher(name)
    if type(loader) == "function" and type(filepath) == "string" and filepath ~= "" then
      termica._track_module(filepath)
    end
    return loader, filepath
  end
end
