-- Embedded bootstrap for the built-in `termica` Lua module.
-- Executed once per LuaEngine creation with the `termica` module table as `...`.

local termica = ...

function termica.config_builder()
  return {
    font = {
      face = "",
      size = 11.0,
      cell_height = 1.0,
      cell_width = 1.0,
      rendering = "gamma",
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
      tab_shape = "rect",
      -- padding = { left = 12, right = 12, top = 0, bottom = 0 },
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
      autosave = false,
      autosave_seconds = 60,
      attach = "",
      record_input = false,
      command_blocks = false,
      command = {},
      cwd = "",
      env = {},
    },
    cursor = {
      enabled = true,
      shape = "auto",
      antialiasing = true,
      animation_length = 0.15,
      short_animation_length = 0.04,
      trail_size = 1.0,
      animate_in_insert_mode = true,
      unfocused_outline_width = 0.125,
      smooth_blink = false,
      vfx_mode = "none",
      vfx_opacity = 0.78,
      vfx_particle_lifetime = 0.5,
      vfx_highlight_lifetime = 0.2,
      vfx_particle_density = 0.7,
      vfx_particle_speed = 10.0,
      vfx_particle_phase = 1.5,
      vfx_particle_curl = 1.0,
    },
    -- $program_status in the bars: icons replace app names, long messages
    -- scroll within width columns (0 = no limit).
    program_status = {
      icons = {},
      width = 32,
      marquee = true,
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
  ThemePicker = "theme_picker",
  NextTab = "next_tab",
  PrevTab = "prev_tab",
  ToggleTabBar = "toggle_tab_bar",
  ToggleZenMode = "toggle_zen_mode",
  Search = "search",
  CommandPalette = "command_palette",
  CopyMode = "copy_mode",
  Hints = "hints",
  PrevPrompt = "prev_prompt",
  NextPrompt = "next_prompt",
  CopyLastCommand = "copy_last_command",
  CopyLastOutput = "copy_last_output",
  CopyLastFailure = "copy_last_failure",
  RerunLastCommand = "rerun_last_command",
  FoldSuccessful = "fold_successful",
  UnfoldAll = "unfold_all",
  Quit = "quit",
}

function termica.action_callback(fn)
  if type(fn) ~= "function" then
    error("termica.action_callback expects a function", 2)
  end
  return { __termica_callback = fn }
end

-- IP-103: commands for the command palette (Ctrl+Shift+P).
--   termica.palette.register{ label = "Deploy", detail = "make", action = function(window, pane) ... end }
--   termica.palette.register("Deploy", function(window, pane) ... end)
termica.palette = termica.palette or {}
termica.palette._items = termica.palette._items or {}
function termica.palette.register(spec, fn)
  if type(spec) == "string" then
    spec = { label = spec, action = fn }
  end
  if type(spec) ~= "table" or type(spec.label) ~= "string" or spec.label == ""
      or type(spec.action) ~= "function" then
    error("termica.palette.register expects { label = string, action = function }", 2)
  end
  local items = termica.palette._items
  for i, item in ipairs(items) do
    if item.label == spec.label then
      items[i] = { label = spec.label, detail = spec.detail, action = spec.action }
      return
    end
  end
  items[#items + 1] = { label = spec.label, detail = spec.detail, action = spec.action }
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

-- IP-007: the built-in theme picker (`theme_picker`, Ctrl+Shift+Alt+P).
-- A floating panel: arrows/PageUp/PageDown/Home/End preview live, typing
-- filters, Enter keeps (saved like cycle_theme), Escape or leaving the panel
-- restores the theme that was active when it opened.
do
  local ID = "termica.theme_picker"
  local P = {
    open = false, themes = {}, shown = {}, sel = 1, top = 1, rows = 10,
    filter = "", original = nil, current = nil, scale = 1,
  }

  local function px(v)
    return math.floor(v * P.scale + 0.5)
  end

  local function clamp_view()
    local n = #P.shown
    if P.sel > n then P.sel = n end
    if P.sel < 1 then P.sel = 1 end
    if P.sel < P.top then P.top = P.sel end
    if P.sel >= P.top + P.rows then P.top = P.sel - P.rows + 1 end
    local last_top = math.max(1, n - P.rows + 1)
    if P.top > last_top then P.top = last_top end
    if P.top < 1 then P.top = 1 end
  end

  local function refilter()
    local f = P.filter:lower()
    local keep = P.shown[P.sel]
    P.shown = {}
    for _, t in ipairs(P.themes) do
      if f == "" or t.name:lower():find(f, 1, true) or t.id:lower():find(f, 1, true) then
        P.shown[#P.shown + 1] = t
        if t == keep then P.sel = #P.shown end
      end
    end
    clamp_view()
  end

  local function preview()
    local t = P.shown[P.sel]
    if t then termica.preview_theme(t.id) end
    termica.panel.mark_dirty(ID)
  end

  local function move(delta)
    if #P.shown == 0 then return end
    P.sel = P.sel + delta
    clamp_view()
    preview()
  end

  local function close(keep)
    if not P.open then return end
    P.open = false
    local t = P.shown[P.sel]
    if keep and t then
      local ok, err = termica.set_theme(t.id)
      if ok then
        termica.toast("info", "Theme: " .. t.name)
      elseif err then
        termica.toast("error", err)
      end
    elseif P.original then
      termica.preview_theme(P.original)
    end
    termica.panel.hide(ID)
  end

  local function build(ui)
    ui:column({ width = "grow", height = "grow", padding = px(10), gap = px(4) }, function()
      ui:row({ width = "grow", height = "fit", gap = px(8), align_y = "center" }, function()
        ui:text("Theme", { color = "#dfe7ff", bold = true })
        ui:spacer(0)
        ui:text(P.filter == "" and "type to filter" or ("filter: " .. P.filter),
                { color = "#8f98b2" })
      end)
      ui:divider({ color = { 255, 255, 255, 28 } })
      if #P.shown == 0 then
        ui:text("No theme matches", { color = "#8f98b2" })
      end
      for i = P.top, math.min(#P.shown, P.top + P.rows - 1) do
        local t = P.shown[i]
        local selected = i == P.sel
        ui:button("row" .. i, {
          width = "grow", height = { fixed = px(26) }, gap = px(8), align_y = "center",
          padding = { left = px(6), right = px(6), top = px(3), bottom = px(3) },
          corner_radius = px(4),
          bg = selected and { 95, 155, 255, 78 } or { 0, 0, 0, 0 },
        }, function()
          ui:row({
            width = { fixed = px(132) }, height = "grow", gap = px(2),
            padding = px(3), bg = t.background, corner_radius = px(3),
          }, function()
            ui:box({ width = "grow", height = "grow", bg = t.foreground })
            for c = 1, 8 do
              ui:box({ width = "grow", height = "grow", bg = t.colors[c] })
            end
          end)
          ui:text((t.id == P.current and "* " or "  ") .. t.name,
                  { color = selected and "#ffffff" or "#c8d0e4" })
          ui:spacer(0)
          ui:text(t.variant, { color = "#8f98b2" })
        end)
      end
    end)
  end

  local function on_event(ev)
    if not P.open then return false end
    if ev.type == "blur" then
      close(false)
    elseif ev.type == "click" then
      local i = tonumber((ev.id or ""):match("^row(%d+)$") or "")
      if i and P.shown[i] then
        P.sel = i
        clamp_view()
        preview()
        if (ev.clicks or 1) >= 2 then close(true) end
      end
    elseif ev.type == "scroll" then
      local step = (ev.wheel_y or 0) > 0 and -3 or 3
      P.top = math.max(1, math.min(P.top + step, math.max(1, #P.shown - P.rows + 1)))
      termica.panel.mark_dirty(ID)
    elseif ev.type == "key" then
      local k = ev.key or ""
      local ctrl_or_alt = ((ev.mods or 0) & 0x03C0) ~= 0
      if k == "Escape" then
        close(false)
      elseif k == "Return" or k == "Keypad Enter" then
        close(true)
      elseif k == "Up" then move(-1)
      elseif k == "Down" then move(1)
      elseif k == "PageUp" then move(-P.rows)
      elseif k == "PageDown" then move(P.rows)
      elseif k == "Home" then move(-#P.shown)
      elseif k == "End" then move(#P.shown)
      elseif k == "Backspace" then
        P.filter = P.filter:sub(1, -2)
        refilter()
        preview()
      elseif not ctrl_or_alt and (#k == 1 and k:match("[%w%-]") or k == "Space") then
        P.filter = P.filter .. (k == "Space" and " " or k:lower())
        refilter()
        preview()
      end
    end
    return true
  end

  -- Called by the theme_picker action with the window's pixel size. A
  -- second press closes it like Escape.
  function termica._open_theme_picker(width, height, scale)
    if P.open then
      close(false)
      return
    end
    P.scale = (scale and scale > 0) and scale or 1
    P.themes = termica.list_themes()
    P.original = termica.get_theme()
    P.current = nil
    P.filter = ""
    P.sel = 1
    P.shown = {}
    for i, t in ipairs(P.themes) do
      P.shown[i] = t
      if P.original and t.id:lower() == P.original:lower() then
        P.sel = i
        P.current = t.id
      end
    end
    local pw = math.max(200, math.min(px(600), width - 40))
    local ph = math.max(140, math.min(px(480), height - 40))
    P.rows = math.max(3, (ph - px(70)) // px(30))
    P.top = math.max(1, P.sel - P.rows // 2)
    clamp_view()
    termica.panel.register({
      id = ID, title = "Theme", dock = "floating",
      x = (width - pw) // 2, y = (height - ph) // 2,
      width = pw, height = ph, min_width = 200, max_width = pw,
      min_height = 140, max_height = ph, z_index = 50,
      visible = true, focusable = true, resizable = false, scrollable = false,
      on_build = build, on_event = on_event,
    })
    P.open = true
    termica.panel.show(ID)
    termica.panel.focus(ID)
  end
end