-- termica - GitHub Enterprise / Copilot Budget & Remaining Usage HUD.
--
-- Reads the non-sensitive JSON snapshot written by
-- `integrations/copilot/ghe-usage-poll.ps1` (or `.sh`) and renders a compact
-- quota pill + progress bar in Termica's overlay without ever blocking the
-- 4 ms Lua render watchdog.
--
-- Usage in termica.lua:
--   require("modules.copilot_usage").setup(config, {
--     host = "aptv.ghe.com",
--     position = "bottom_right", -- "top_right" | "bottom_right"
--     visible = true,            -- set false to start hidden
--     toggle_key = "Ctrl+Shift+G",
--     warn_percent = 25,
--     critical_percent = 10,
--     detail_key = "Ctrl+Shift+U",
--   })

local termica = require("termica")
local overlay = require("modules.overlay")

local M = {}

local function default_cache_path()
    local sep = (termica.platform == "windows") and "\\" or "/"
    if termica.config_dir and termica.config_dir ~= "" then
        return termica.config_dir .. sep .. "integrations" .. sep .. "copilot" .. sep .. "copilot-usage.json"
    end
    if termica.platform == "windows" then
        local appdata = os.getenv("APPDATA")
        if appdata and appdata ~= "" then
            return appdata .. "\\termica\\integrations\\copilot\\copilot-usage.json"
        end
    end
    local xdg = os.getenv("XDG_CONFIG_HOME")
    if xdg and xdg ~= "" then
        return xdg .. sep .. "termica" .. sep .. "integrations" .. sep .. "copilot" .. sep .. "copilot-usage.json"
    end
    local home = os.getenv("USERPROFILE") or os.getenv("HOME") or ""
    return home .. sep .. ".config" .. sep .. "termica" .. sep .. "integrations" .. sep .. "copilot" .. sep .. "copilot-usage.json"
end

-- Minimal JSON field extractors for the flat snapshot written by ghe-usage-poll.
local function json_str(raw, key)
    return raw:match('"' .. key .. '"%s*:%s*"([^"]*)"')
end

local function json_num(raw, key)
    local s = raw:match('"' .. key .. '"%s*:%s*(%-?%d+%.?%d*)')
    return s and tonumber(s) or nil
end

local function json_bool(raw, key)
    local s = raw:match('"' .. key .. '"%s*:%s*(true|false)')
    if not s then
        if raw:match('"' .. key .. '"%s*:%s*true') then return true end
        if raw:match('"' .. key .. '"%s*:%s*false') then return false end
        return nil
    end
    return s == "true"
end

local function parse_snapshot(raw)
    if not raw or raw == "" then
        return nil
    end
    return {
        host              = json_str(raw, "host") or "",
        plan              = json_str(raw, "plan") or "",
        remaining         = json_num(raw, "remaining") or -1,
        entitlement       = json_num(raw, "entitlement") or 0,
        percent_remaining = json_num(raw, "percent_remaining") or -1,
        unlimited         = json_bool(raw, "unlimited") == true,
        overage           = json_num(raw, "overage") or 0,
        reset_date        = json_str(raw, "reset_date") or "",
        updated_at        = json_num(raw, "updated_at") or 0,
        error             = json_str(raw, "error") or "",
    }
end

local function read_snapshot(path)
    local f = io.open(path, "rb")
    if not f then
        return nil
    end
    local raw = f:read(4096)
    f:close()
    return parse_snapshot(raw)
end

local function short_reset_date(iso)
    if not iso or iso == "" then
        return ""
    end
    local y, m, d = iso:match("^(%d%d%d%d)%-(%d%d)%-(%d%d)")
    if not y then
        return iso
    end
    local months = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    }
    return string.format("%s %d", months[tonumber(m)] or m, tonumber(d))
end

function M.setup(config, opts)
    opts = opts or {}
    local cache_path = opts.cache_path or default_cache_path()
    local host_label = opts.host or "aptv.ghe.com"
    local position = opts.position or "bottom_right"
    local poll_ms = opts.poll_ms or 3000
    local warn_pct = opts.warn_percent or 25
    local crit_pct = opts.critical_percent or 10
    local display = opts.display or "both" -- "both" | "percent" | "quantity"
    local toggle_key = (opts.toggle_key == nil) and "Ctrl+Shift+G" or opts.toggle_key
    local detail_key = (opts.detail_key == nil) and "Ctrl+Shift+U" or opts.detail_key
    local toast_low = opts.toast_on_low_budget ~= false

    local state = { visible = opts.visible ~= false }
    M.state = state
    local last_read_ms = -poll_ms
    local cached = nil
    local warned_level = "ok" -- "ok" | "warn" | "crit"
    local function refresh(now_ms, force)
        if force or (now_ms - last_read_ms >= poll_ms) then
            last_read_ms = now_ms
            cached = read_snapshot(cache_path)
            if toast_low and cached and not cached.unlimited and
               cached.error == "" and cached.percent_remaining >= 0 then
                if cached.percent_remaining <= crit_pct and warned_level ~= "crit" then
                    warned_level = "crit"
                    termica.toast("error", string.format(
                        "Copilot budget critical: %d/%d (%.1f%%) left on %s",
                        cached.remaining, cached.entitlement, cached.percent_remaining,
                        cached.host ~= "" and cached.host or host_label))
                elseif cached.percent_remaining <= warn_pct and warned_level == "ok" then
                    warned_level = "warn"
                    termica.toast("warning", string.format(
                        "Copilot budget low: %d/%d (%.1f%%) left on %s",
                        cached.remaining, cached.entitlement, cached.percent_remaining,
                        cached.host ~= "" and cached.host or host_label))
                elseif cached.percent_remaining > warn_pct then
                    warned_level = "ok"
                end
            end
        end
        return cached
    end

    overlay.add(function(ctx)
        if ctx.zen_mode or not state.visible then
            return
        end
        local snap = refresh(ctx.time_ms or 0, false)
        ctx:request_redraw(poll_ms)
        if not snap then
            return
        end

        local label
        local accent = "#9ece6a"
        local bar_frac = nil

        if snap.error ~= "" then
            label = "Copilot: auth needed"
            accent = "#e0af68"
        elseif snap.unlimited then
            label = "Copilot: ∞"
            accent = "#7aa2f7"
        elseif snap.entitlement > 0 and snap.remaining >= 0 then
            local pct = snap.percent_remaining >= 0 and snap.percent_remaining
                or (100.0 * snap.remaining / snap.entitlement)
            bar_frac = math.max(0.0, math.min(1.0, pct / 100.0))
            if pct <= crit_pct then
                accent = "#f7768e"
            elseif pct <= warn_pct then
                accent = "#e0af68"
            end
            local reset = short_reset_date(snap.reset_date)
            if display == "percent" or display == "percentage" then
                label = string.format("Copilot %.0f%%", pct)
            elseif display == "quantity" or display == "quantities" then
                label = string.format("Copilot %d/%d", snap.remaining, snap.entitlement)
            else
                label = string.format("Copilot %d/%d (%.0f%%)", snap.remaining, snap.entitlement, pct)
            end
            if reset ~= "" then
                label = label .. " · " .. reset
            end
        else
            return
        end

        local pad_x = 10
        local pad_y = 5
        local bar_h = bar_frac and 3 or 0
        local w = math.min(ctx.width - 24, #label * ctx.cell_width * 0.68 + pad_x * 2 + 12)
        local h = ctx.cell_height + pad_y * 2 + (bar_h > 0 and (bar_h + 4) or 0)
        local x = ctx.width - w - 12
        local y
        if position == "top_right" then
            y = ctx.grid_top + 8
        else
            y = ctx.grid_top + ctx.grid_height - h - 8
        end

        ctx:rounded_rect(x, y, w, h, 8, "#161822D8", accent .. "CC")
        ctx:text(label, x + pad_x, y + pad_y, "#c0caf5", { bar_font = true })

        if bar_frac then
            local bx = x + pad_x
            local by = y + h - pad_y - bar_h
            local bw = math.max(8, w - pad_x * 2)
            ctx:fill_rect(bx, by, bw, bar_h, "#2a2e3f")
            local fill_w = math.floor(bw * bar_frac)
            if fill_w > 0 then
                ctx:fill_rect(bx, by, fill_w, bar_h, accent)
            end
        end
    end)

    if config and toggle_key then
        config.keys = config.keys or {}
        config.keys[toggle_key] = termica.action_callback(function(window, _pane)
            state.visible = not state.visible
            if state.visible then
                refresh(0, true)
            end
            window:request_redraw()
        end)
    end

    if config and detail_key then
        config.keys = config.keys or {}
        config.keys[detail_key] = termica.action_callback(function(window, _pane)
            local snap = refresh(0, true)
            if not snap then
                window:toast("warning", "No Copilot usage snapshot found at " .. cache_path)
                return
            end
            local h = snap.host ~= "" and snap.host or host_label
            if snap.error ~= "" then
                window:toast("warning", h .. ": " .. snap.error)
            elseif snap.unlimited then
                window:toast("info", h .. " (" .. snap.plan .. "): Unlimited Copilot quota")
            else
                local reset = short_reset_date(snap.reset_date)
                local msg = string.format("%s (%s): %d/%d remaining (%.1f%%)",
                    h, snap.plan, snap.remaining, snap.entitlement, snap.percent_remaining)
                if snap.overage > 0 then
                    msg = msg .. string.format(", overage %d", snap.overage)
                end
                if reset ~= "" then
                    msg = msg .. ", resets " .. reset
                end
                window:toast("info", msg)
            end
            window:request_redraw()
        end)
    end

    return M
end

M.parse_snapshot = parse_snapshot
return M
