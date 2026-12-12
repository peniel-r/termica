-- Quick settings side panel powered by Clay UI panels.
--
-- Usage in termica.lua:
--   require("modules.quick_settings").setup(config, { key = "Ctrl+Shift+,", visible = false })
--   -- or standalone:
--   require("modules.quick_settings").setup({ dock = "right", visible = true })
--
-- Provides quick controls for common runtime settings:
--   - backdrop mode (cycle)
--   - window opacity (+/-)
--   - font size (+/-)
--   - color theme (cycle)
--   - tab bar toggle
--   - config reload
--
-- Uses termica.* runtime setters so panel button clicks apply immediately.

local termica = require("termica")

local M = {}

local PANEL_ID = "quick_settings"

local BACKDROPS = {
    "glass_dark",
    "glass",
    "acrylic",
    "mica",
    "panel",
}

local state = {
    configured = false,
    visible = true,
    width = 280,
    dock = "right",
    glass = true,
    opacity = 0.92,
    font_size = 13.0,
    backdrop = "glass_dark",
    theme = "",
    tab_bar_visible = true,
    status = "",
}

local function clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end

local function round2(v)
    return math.floor(v * 100 + 0.5) / 100
end

local function set_status(msg)
    state.status = msg or ""
    termica.panel.mark_dirty(PANEL_ID)
end

local function current_backdrop_index()
    for i, name in ipairs(BACKDROPS) do
        if name == state.backdrop then
            return i
        end
    end
    return 1
end

local function sync_from_config(config)
    if type(config) ~= "table" then
        return
    end
    if type(config.window) == "table" then
        if type(config.window.opacity) == "number" then
            state.opacity = config.window.opacity
        end
        if type(config.window.backdrop) == "string" and config.window.backdrop ~= "" then
            state.backdrop = config.window.backdrop
        end
        if type(config.window.theme) == "string" then
            state.theme = config.window.theme
        end
        if type(config.window.tab_bar) == "boolean" then
            state.tab_bar_visible = config.window.tab_bar
        end
    end
    if type(config.font) == "table" and type(config.font.size) == "number" then
        state.font_size = config.font.size
    end
    if type(config.colors) == "table" and type(config.colors.scheme) == "string" and state.theme == "" then
        state.theme = config.colors.scheme
    end
end

local function safe_call(fn)
    local ok, a, b = pcall(fn)
    if not ok then
        termica.toast("error", "Quick settings: " .. tostring(a))
        return false
    end
    return true, a, b
end

local function refresh_theme()
    local ok, name = safe_call(function() return termica.get_theme() end)
    if ok and type(name) == "string" and name ~= "" then
        state.theme = name
    end
end

local function apply_opacity(delta)
    local next_opacity = clamp(round2(state.opacity + delta), 0.10, 1.00)
    local ok = safe_call(function() termica.set_opacity(next_opacity) end)
    if ok then
        state.opacity = next_opacity
        set_status(string.format("Opacity: %d%%", math.floor(state.opacity * 100 + 0.5)))
    end
end

local function cycle_backdrop(delta)
    local idx = current_backdrop_index()
    local next_idx = ((idx - 1 + delta) % #BACKDROPS) + 1
    local name = BACKDROPS[next_idx]
    local ok = safe_call(function() termica.set_backdrop(name) end)
    if ok then
        state.backdrop = name
        set_status("Backdrop: " .. name)
    end
end

local function adjust_font_size(delta)
    local next_size = clamp(round2(state.font_size + delta), 6.0, 48.0)
    local ok = safe_call(function() termica.set_font_size(next_size) end)
    if ok then
        state.font_size = next_size
        set_status(string.format("Font size: %.1f pt", state.font_size))
    end
end

local function cycle_theme(delta)
    local ok, name = safe_call(function() return termica.cycle_theme(delta) end)
    if ok and type(name) == "string" and name ~= "" then
        state.theme = name
        set_status("Theme: " .. name)
    else
        refresh_theme()
        if state.theme ~= "" then
            set_status("Theme: " .. state.theme)
        end
    end
end

local function toggle_tab_bar()
    local ok = safe_call(function() termica.toggle_tab_bar() end)
    if ok then
        state.tab_bar_visible = not state.tab_bar_visible
        set_status("Tab bar: " .. (state.tab_bar_visible and "visible" or "hidden"))
    end
end

local function reload_config_action()
    local ok, err = pcall(termica.reload_config)
    if not ok then
        termica.toast("error", "Reload failed: " .. tostring(err))
        return
    end
    set_status("Config reload requested")
end

local function button(ui, id, label, opts)
    opts = opts or {}
    local bg = opts.bg or { 255, 255, 255, 24 }
    local fg = opts.fg or "#d7deef"
    ui:button(id, {
        width = opts.width or "fit",
        height = "fit",
        padding = opts.padding or { left = 8, right = 8, top = 4, bottom = 4 },
        corner_radius = opts.corner_radius or 5,
        bg = bg,
    }, function()
        ui:text(label, { color = fg, bold = opts.bold or false })
    end)
end

local function section_label(ui, label)
    ui:text(label, { color = "#9aa6c3", bold = true })
end

local function value_row(ui, label, value, minus_id, plus_id)
    ui:column({ width = "grow", height = "fit", gap = 4 }, function()
        section_label(ui, label)
        ui:row({ width = "grow", height = "fit", gap = 6, align_y = "center" }, function()
            button(ui, minus_id, "-", { width = 28, bg = { 255, 255, 255, 28 } })
            ui:box({
                width = "grow",
                height = "fit",
                padding = { left = 8, right = 8, top = 4, bottom = 4 },
                corner_radius = 5,
                bg = { 255, 255, 255, 12 },
            }, function()
                ui:text(value, { color = "#e6ebf8" })
            end)
            button(ui, plus_id, "+", { width = 28, bg = { 255, 255, 255, 28 } })
        end)
    end)
end

local function on_build(ui, _panel_state)
    if state.theme == "" and type(termica.get_theme) == "function" then
        refresh_theme()
    end

    ui:column({ width = "grow", height = "grow", padding = 10, gap = 10 }, function()
        ui:row({ width = "grow", height = "fit", gap = 8, align_y = "center" }, function()
            ui:text("Quick Settings", { color = "#e8eeff", bold = true })
        end)
        ui:text("Common runtime controls", { color = "#8f98b2" })
        ui:divider({ color = { 255, 255, 255, 28 } })

        ui:scroll("qs_scroll", { width = "grow", height = "grow", gap = 10 }, function()
            value_row(ui, "Backdrop", state.backdrop, "backdrop_prev", "backdrop_next")

            local opacity_pct = string.format("%d%%", math.floor(state.opacity * 100 + 0.5))
            value_row(ui, "Opacity", opacity_pct, "opacity_down", "opacity_up")

            local font_label = string.format("%.1f pt", state.font_size)
            value_row(ui, "Font size", font_label, "font_down", "font_up")

            local theme_label = (state.theme ~= "" and state.theme) or "(unknown)"
            value_row(ui, "Theme", theme_label, "theme_prev", "theme_next")

            ui:column({ width = "grow", height = "fit", gap = 6 }, function()
                section_label(ui, "Actions")
                button(ui, "toggle_tab_bar", state.tab_bar_visible and "Hide Tab Bar" or "Show Tab Bar", {
                    width = "grow",
                    bg = { 90, 140, 230, 70 },
                    fg = "#edf3ff",
                })
                button(ui, "reload_config", "Reload Config", {
                    width = "grow",
                    bg = { 255, 255, 255, 28 },
                    fg = "#edf3ff",
                })
            end)

            if state.status ~= "" then
                ui:divider({ color = { 255, 255, 255, 20 } })
                ui:text(state.status, { color = "#8ccf9a" })
            end

            ui:text("Changes apply immediately.", { color = "#7f89a3" })
        end)
    end)
end

local function on_event(ev)
    if ev.type ~= "click" then
        return false
    end
    local id = ev.id
    if id == "opacity_down" then
        apply_opacity(-0.05)
        return true
    elseif id == "opacity_up" then
        apply_opacity(0.05)
        return true
    elseif id == "backdrop_prev" then
        cycle_backdrop(-1)
        return true
    elseif id == "backdrop_next" then
        cycle_backdrop(1)
        return true
    elseif id == "font_down" then
        adjust_font_size(-1.0)
        return true
    elseif id == "font_up" then
        adjust_font_size(1.0)
        return true
    elseif id == "theme_prev" then
        cycle_theme(-1)
        return true
    elseif id == "theme_next" then
        cycle_theme(1)
        return true
    elseif id == "toggle_tab_bar" then
        toggle_tab_bar()
        return true
    elseif id == "reload_config" then
        reload_config_action()
        return true
    end
    return false
end

function M.toggle()
    return termica.panel.toggle(PANEL_ID)
end

function M.show()
    return termica.panel.show(PANEL_ID)
end

function M.hide()
    return termica.panel.hide(PANEL_ID)
end

local function is_config_table(tbl)
    return type(tbl) == "table" and
           (tbl.keys ~= nil or tbl.font ~= nil or tbl.window ~= nil or tbl.colors ~= nil)
end

function M.setup(config_or_opts, opts)
    local config = nil
    if opts ~= nil or is_config_table(config_or_opts) then
        config = config_or_opts
        opts = opts or {}
    else
        opts = config_or_opts or {}
    end

    state.visible = (opts.visible == nil) and true or opts.visible
    state.width = opts.width or 280
    state.dock = opts.dock or "right"
    state.glass = (opts.glass == nil) and true or opts.glass
    sync_from_config(config)

    if type(opts.opacity) == "number" then state.opacity = opts.opacity end
    if type(opts.font_size) == "number" then state.font_size = opts.font_size end
    if type(opts.backdrop) == "string" then state.backdrop = opts.backdrop end
    if type(opts.theme) == "string" then state.theme = opts.theme end

    if config then
        config.keys = config.keys or {}
        if opts.key ~= false then
            local toggle_key = opts.key or "Ctrl+Shift+,"
            config.keys[toggle_key] = termica.action_callback(function(_window, _pane)
                M.toggle()
            end)
        end
    end

    termica.panel.register({
        id = PANEL_ID,
        title = opts.title or "Settings",
        dock = state.dock,
        width = state.width,
        min_width = opts.min_width or 220,
        max_width = opts.max_width or 420,
        visible = state.visible,
        focusable = true,
        resizable = true,
        glass = state.glass,
        on_build = on_build,
        on_event = on_event,
    })

    if not state.configured then
        state.configured = true
        termica.on("config-reloaded", function(_window)
            refresh_theme()
            termica.panel.mark_dirty(PANEL_ID)
        end)
    end

    return M
end

return M
