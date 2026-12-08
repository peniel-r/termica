-- Weather status/top bar module (`$custom.weather`) powered by `wttr.in` + `curl`.
--
-- Uses Termica's hybrid TOML + Lua bar architecture:
--   1. Loads declarative styling from `bars/weather.toml` via `termica.load_toml(...)`
--      and merges it non-destructively into `config.statusbar` or `config.top_bar`.
--   2. Fetches compact weather data from `https://wttr.in` asynchronously in the
--      background via `termica.spawn_async({ "curl", ... })` (zero UI blocking,
--      zero console flash on Windows, no shell interpolation).
--   3. Maps conditions to crisp Nerd Font Material Design weather icons rendered
--      by Termica's embedded Symbols Nerd Font Mono, with local disk caching for
--      instant startup and live reloads.

local termica = require("termica")

local M = {
    state = {
        in_flight = false,
        last_fetch = 0,
        snapshot = nil,
    },
}

-- Nerd Font Material Design weather glyphs (present in embedded Symbols Nerd Font Mono).
local ICONS = {
    sunny         = "\u{F0599}", -- 󰖙 nf-md-weather_sunny
    clear_night   = "\u{F0594}", -- 󰖔 nf-md-weather_night
    partly_cloudy = "\u{F0595}", -- 󰖕 nf-md-weather_partly_cloudy
    night_cloudy  = "\u{F0F31}", -- 󰼱 nf-md-weather_night_partly_cloudy
    cloudy        = "\u{F0590}", -- 󰖐 nf-md-weather_cloudy
    fog           = "\u{F0591}", -- 󰖑 nf-md-weather_fog
    rain          = "\u{F0597}", -- 󰖗 nf-md-weather_rainy
    heavy_rain    = "\u{F0596}", -- 󰖖 nf-md-weather_pouring
    thunder       = "\u{F0593}", -- 󰖓 nf-md-weather_lightning
    sleet         = "\u{F067F}", -- 󰙿 nf-md-weather_snowy_rainy
    snow          = "\u{F0598}", -- 󰖘 nf-md-weather_snowy
    windy         = "\u{F059D}", -- 󰖝 nf-md-weather_windy
}

local function trim(s)
    return ((s or ""):gsub("^%s+", ""):gsub("%s+$", ""))
end

local function is_windows()
    if type(termica.platform) == "string" then
        return termica.platform == "windows"
    end
    return package.config:sub(1, 1) == "\\"
end

local function default_cache_path()
    if is_windows() then
        local appdata = os.getenv("APPDATA")
        if appdata and appdata ~= "" then
            return appdata:gsub("\\", "/") .. "/termica/integrations/weather/wttr-cache.txt"
        end
    end
    local xdg = os.getenv("XDG_CONFIG_HOME")
    if xdg and xdg ~= "" then
        return xdg .. "/termica/integrations/weather/wttr-cache.txt"
    end
    local home = os.getenv("HOME") or os.getenv("USERPROFILE") or "."
    return home:gsub("\\", "/") .. "/.config/termica/integrations/weather/wttr-cache.txt"
end

local function ensure_parent_dir(file_path)
    local dir = file_path:gsub("\\", "/"):match("^(.*)/[^/]+$")
    if not dir or dir == "" then
        return
    end
    if type(termica.mkdir) == "function" then
        termica.mkdir(dir)
        return
    end
    if type(termica.spawn_async) ~= "function" then
        return
    end
    if is_windows() then
        local f = io.open(file_path, "rb")
        if f then
            f:close()
            return
        end
        local win_dir = (dir:gsub("/", "\\"))
        termica.spawn_async({ "cmd.exe", "/c", "mkdir", win_dir },
                            { timeout_ms = 2000 }, function() end)
    else
        termica.spawn_async({ "mkdir", "-p", dir },
                            { timeout_ms = 2000 }, function() end)
    end
end

local function encode_location(loc)
    if not loc or loc == "" then
        return ""
    end
    -- Encode spaces as `+` and percent-encode any non-URL-safe characters.
    return (loc:gsub(" ", "+"):gsub("[^%w%+%-%._,~]", function(c)
        return string.format("%%%02X", string.byte(c))
    end))
end

function M.pick_icon_and_severity(code_sym, condition, temp_str, hour)
    local cond = (condition or ""):lower()
    local sym = trim(code_sym or "")
    local hr = tonumber(hour) or tonumber(os.date("%H")) or 12
    local night = (hr < 6 or hr >= 20)
    local icon = ICONS.cloudy
    local sev = "ok"

    if cond:find("thunder", 1, true) or cond:find("storm", 1, true) or sym:find("!", 1, true) then
        icon = ICONS.thunder
        sev = "crit"
    elseif cond:find("blizzard", 1, true) or sym == "**" then
        icon = ICONS.snow
        sev = "crit"
    elseif cond:find("sleet", 1, true) or cond:find("ice", 1, true) or
           cond:find("hail", 1, true) or cond:find("freezing", 1, true) or sym == "x" then
        icon = ICONS.sleet
        sev = "warn"
    elseif cond:find("snow", 1, true) or cond:find("flurries", 1, true) or sym == "*" then
        icon = ICONS.snow
        sev = "warn"
    elseif cond:find("heavy rain", 1, true) or cond:find("torrential", 1, true) or
           cond:find("pouring", 1, true) or sym == "///" or sym == "//" then
        icon = ICONS.heavy_rain
        sev = "warn"
    elseif cond:find("rain", 1, true) or cond:find("drizzle", 1, true) or
           cond:find("shower", 1, true) or sym == "/" or sym == "." then
        icon = ICONS.rain
        sev = "warn"
    elseif cond:find("fog", 1, true) or cond:find("mist", 1, true) or
           cond:find("haze", 1, true) or cond:find("smoke", 1, true) or sym == "=" then
        icon = ICONS.fog
        sev = "warn"
    elseif cond:find("wind", 1, true) or cond:find("gale", 1, true) then
        icon = ICONS.windy
    elseif cond:find("partly", 1, true) or sym == "m" then
        icon = night and ICONS.night_cloudy or ICONS.partly_cloudy
    elseif cond:find("overcast", 1, true) or cond:find("cloud", 1, true) or
           sym == "mm" or sym == "mmm" then
        icon = ICONS.cloudy
    elseif cond:find("sunny", 1, true) or cond:find("clear", 1, true) or sym == "o" then
        icon = night and ICONS.clear_night or ICONS.sunny
    end

    -- Check temperature extremes (°C or °F) if weather condition itself wasn't critical.
    local deg, unit = (temp_str or ""):match("([%+%-]?%d+)%s*°?([CFcf]?)")
    local tnum = tonumber(deg)
    if tnum then
        local is_f = (unit == "F" or unit == "f")
        local c = is_f and ((tnum - 32) * 5 / 9) or tnum
        if c >= 38 or c <= -10 then
            sev = "crit"
        elseif sev == "ok" and (c >= 33 or c <= 0) then
            sev = "warn"
        end
    end

    return icon, sev
end

function M.parse_wttr_line(raw, hour)
    if type(raw) ~= "string" then
        return nil
    end
    local line = trim((raw:match("([^\r\n]+)") or ""))
    if line == "" or line:lower():find("unknown location", 1, true) or
       line:lower():find("<html", 1, true) then
        return nil
    end
    local parts = {}
    for field in (line .. "|"):gmatch("(.-)|") do
        parts[#parts + 1] = trim(field)
    end
    if #parts < 3 or parts[3] == "" then
        return nil
    end

    local code_sym  = parts[1] or ""
    local condition = parts[2] or ""
    local temp      = (parts[3] or ""):gsub("^%+", "")
    local feels     = (parts[4] or ""):gsub("^%+", "")
    local humidity  = parts[5] or ""
    local wind      = parts[6] or ""
    local icon, sev = M.pick_icon_and_severity(code_sym, condition, parts[3], hour)

    return {
        raw       = line,
        code_sym  = code_sym,
        condition = condition,
        temp      = temp,
        feels     = feels,
        humidity  = humidity,
        wind      = wind,
        icon      = icon,
        severity  = sev,
    }
end

local function format_bar_entry(snap, display_mode)
    if not snap then
        return nil
    end
    if display_mode == "icon" then
        return {
            symbol   = snap.icon,
            value    = "",
            severity = snap.severity,
        }
    elseif display_mode == "full" then
        local detail = snap.temp
        if snap.condition ~= "" then
            detail = detail .. " " .. snap.condition
        end
        return {
            symbol   = snap.icon .. " ",
            value    = detail,
            severity = snap.severity,
        }
    end
    return {
        symbol   = snap.icon .. " ",
        value    = snap.temp,
        severity = snap.severity,
    }
end

local function load_cache(path)
    local f = io.open(path, "r")
    if not f then
        return nil, 0
    end
    local ts_line = f:read("*l")
    local payload = f:read("*l")
    f:close()
    local ts = tonumber(ts_line or "") or 0
    local snap = M.parse_wttr_line(payload)
    return snap, ts
end

local function save_cache(path, ts, raw_line)
    local f = io.open(path, "wb")
    if not f then
        ensure_parent_dir(path)
        f = io.open(path, "wb")
        if not f then
            return
        end
    end
    f:write(tostring(ts) .. "\n" .. raw_line .. "\n")
    f:close()
end

local function bar_already_has_weather(tbl)
    if type(tbl) ~= "table" then
        return false
    end
    for _, k in ipairs({ "format", "center_format", "right_format" }) do
        if type(tbl[k]) == "string" and tbl[k]:find("$custom.weather", 1, true) then
            return true
        end
    end
    return false
end

local function inject_bar_token(config, bar_name, preset_path, position)
    local preset = nil
    if preset_path ~= false and type(termica.load_toml) == "function" then
        local ok, loaded = pcall(termica.load_toml, preset_path)
        if ok and type(loaded) == "table" then
            preset = loaded
        end
    end

    config[bar_name] = termica.statusbar.merge(config[bar_name] or {}, preset or {})
    if position == "manual" or bar_already_has_weather(config[bar_name]) then
        return
    end

    local disk_bar = nil
    if type(termica.load_toml) == "function" then
        local ok, loaded = pcall(termica.load_toml, bar_name .. ".toml")
        if ok and type(loaded) == "table" then
            disk_bar = loaded
            if bar_already_has_weather(disk_bar) then
                return
            end
        end
    end

    local slot_key = "right_format"
    if position == "left" then
        slot_key = "format"
    elseif position == "center" then
        slot_key = "center_format"
    end

    local base_fmt = config[bar_name][slot_key]
    if type(base_fmt) ~= "string" then
        if disk_bar and type(disk_bar[slot_key]) == "string" then
            base_fmt = disk_bar[slot_key]
        elseif bar_name == "top_bar" then
            base_fmt = slot_key == "format" and "$user@$hostname"
                    or slot_key == "center_format" and "$ram $cpu"
                    or "$disk $time"
        else
            base_fmt = slot_key == "format" and "$directory"
                    or slot_key == "center_format" and "$git_branch $git_status"
                    or "$cmd_duration $cmd_status $time  $busy"
        end
    end

    if base_fmt == "" then
        config[bar_name][slot_key] = "$custom.weather"
    elseif position == "left" then
        config[bar_name][slot_key] = base_fmt .. " $custom.weather"
    else
        config[bar_name][slot_key] = "$custom.weather " .. base_fmt
    end
end

function M.setup(config, opts)
    opts = opts or {}
    local bar_opt      = opts.bar or "statusbar" -- "statusbar" | "top_bar" | "both"
    local position     = opts.position or "right" -- "right" | "center" | "left" | "manual"
    local preset_path  = opts.preset == nil and "bars/weather.toml" or opts.preset
    local location     = opts.location or ""
    local units        = opts.units or "m"       -- "m" (°C, km/h) | "u" (°F, mph) | "M" (°C, m/s)
    local display_mode = opts.display_mode or "temp" -- "temp" | "icon" | "full"
    local refresh_sec  = math.max(60, tonumber(opts.refresh_seconds) or 900)
    local cache_path   = opts.cache_path or default_cache_path()
    local curl_bin     = opts.curl_bin or (is_windows() and "curl.exe" or "curl")
    local detail_key   = opts.detail_key == nil and "Ctrl+Shift+Y" or opts.detail_key
    local now_fn       = opts.now or os.time

    if bar_opt == "both" then
        inject_bar_token(config, "statusbar", preset_path, position)
        inject_bar_token(config, "top_bar", preset_path, position)
    elseif bar_opt == "top_bar" then
        inject_bar_token(config, "top_bar", preset_path, position)
    else
        inject_bar_token(config, "statusbar", preset_path, position)
    end

    local unit_flag = (units == "u" or units == "F" or units == "imperial") and "u"
                   or (units == "M" and "M" or "m")
    local loc_part = encode_location(location)
    local url = string.format("https://wttr.in/%s?format=%%x|%%C|%%t|%%f|%%h|%%w&%s",
                              loc_part, unit_flag)

    local cached_snap, cached_ts = load_cache(cache_path)
    if cached_snap then
        M.state.snapshot = cached_snap
        M.state.last_fetch = cached_ts
    else
        ensure_parent_dir(cache_path)
    end

    local function trigger_fetch(force)
        if M.state.in_flight or type(termica.spawn_async) ~= "function" then
            return
        end
        local now = now_fn()
        if not force and M.state.last_fetch > 0 and (now - M.state.last_fetch) < refresh_sec then
            return
        end
        M.state.in_flight = true
        local ok = termica.spawn_async(
            { curl_bin, "-fsSL", "--max-time", "8", "-H", "User-Agent: curl/termica", url },
            { timeout_ms = 10000 },
            function(code, stdout, timed_out)
                M.state.in_flight = false
                local finish_ts = now_fn()
                if not timed_out and code == 0 then
                    local snap = M.parse_wttr_line(stdout)
                    if snap then
                        M.state.snapshot = snap
                        M.state.last_fetch = finish_ts
                        save_cache(cache_path, finish_ts, snap.raw)
                        termica.statusbar.set("weather", format_bar_entry(snap, display_mode))
                        return
                    end
                end
                -- Back off 60s on transient network failure without erasing valid cached weather.
                M.state.last_fetch = finish_ts - refresh_sec + 60
            end
        )
        if not ok then
            M.state.in_flight = false
            M.state.last_fetch = now - refresh_sec + 60
        end
    end

    M.refresh = function()
        trigger_fetch(true)
    end

    termica.statusbar.register("weather", {
        symbol         = ICONS.cloudy .. " ",
        style          = "fg:#89dceb bold",
        style_warning  = "fg:#f9e2af bold",
        style_critical = "fg:#f38ba8 bold",
        interval_ms    = 30000,
        on_change      = false,
        value          = format_bar_entry(M.state.snapshot, display_mode),
        update         = function()
            trigger_fetch(false)
            return format_bar_entry(M.state.snapshot, display_mode)
        end,
    })

    if detail_key and type(detail_key) == "string" and detail_key ~= "" then
        config.keys = config.keys or {}
        config.keys[detail_key] = termica.action_callback(function(window, _pane)
            trigger_fetch(true)
            local s = M.state.snapshot
            if not s then
                window:toast("info", "Weather: fetching from wttr.in...")
                return
            end
            local loc_lbl = location ~= "" and (location .. ": ") or ""
            local msg = string.format("%s%s %s (feels %s) • Humidity %s • Wind %s",
                                      loc_lbl, s.condition, s.temp, s.feels,
                                      s.humidity ~= "" and s.humidity or "n/a",
                                      s.wind ~= "" and s.wind or "n/a")
            window:toast("info", msg)
        end)
    end

    return M
end

return M
