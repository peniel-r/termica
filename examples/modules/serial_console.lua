-- Serial console manager: open COM ports and tty devices in tabs, and control
-- the line, from a side panel (like PuTTY's or Tera Term's serial setup).
--
-- Usage in termica.lua:
--   require("modules.serial_console").setup(config, {
--     key = "Ctrl+Shift+L",           -- toggles the panel; false for no key
--     defaults = { baud = 115200 },   -- what a click on a port starts with
--     profiles = {
--       { name = "ESP32",  port = "COM3", baud = 115200 },
--       { name = "Switch", port = "COM4", baud = 9600, newline = "cr" },
--       { name = "STM32",  port = "/dev/ttyACM0", implicit_cr = true },
--     },
--   })
--   -- or without a key, from the palette only:
--   require("modules.serial_console").setup({ profiles = { ... } })
--
-- Settings (in `defaults` and in each profile; all but `port` are optional):
--   port         "COM3" on Windows, "/dev/ttyUSB0" on Linux
--   baud         any speed the device supports                (115200)
--   data_bits    5, 6, 7 or 8                                 (8)
--   parity       "none", "odd", "even", "mark", "space"       ("none")
--   stop_bits    1, 1.5 or 2                                  (1)
--   flow         "none", "xonxoff", "rtscts", "dsrdtr"        ("none")
--   newline      what Enter sends: "cr", "lf", "crlf"         ("cr")
--   implicit_cr  a received LF also returns to column 1       (false)
--   local_echo   show what you type                           (false)
--   dtr, rts     state of the control lines                   (true)
--
-- The settings rows edit the serial console in the active pane while it has
-- focus, and otherwise the settings for the next port you click. Each profile
-- is also in the command palette (Ctrl+Shift+P) as "Serial: <name>".
--
-- Disconnect frees the port for another program (a flashing tool) and keeps
-- the tab; Enter in the tab, or Connect here, opens it again.

local termica = require("termica")
local serial = termica.serial

local M = {}

local PANEL_ID = "serial_console"

local FIELDS = {
    "port", "baud", "data_bits", "parity", "stop_bits", "flow", "newline",
    "implicit_cr", "local_echo", "dtr", "rts",
}

-- The rows of the panel. `values` is the cycle behind the - and + buttons.
local ROWS = {
    { key = "baud", label = "Baud", values = {
        300, 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400,
        460800, 921600, 1000000, 1500000, 2000000, 3000000 } },
    { key = "data_bits", label = "Data bits", values = { 7, 8 } },
    { key = "parity", label = "Parity", values = { "none", "odd", "even", "mark", "space" } },
    { key = "stop_bits", label = "Stop bits", values = { 1, 2 } },
    { key = "flow", label = "Flow control", values = { "none", "xonxoff", "rtscts", "dsrdtr" } },
    { key = "newline", label = "Enter sends", values = { "cr", "lf", "crlf" } },
    { key = "implicit_cr", label = "LF returns to column 1", values = { false, true } },
    { key = "local_echo", label = "Local echo", values = { false, true } },
}

local state = {
    ports = {},
    profiles = {},
    settings = {},
    tabs = {},      -- port -> tab id of the console this module opened
    status = "",
    failed = false,
    listed = false,
}
M.state = state

local function set_status(message, failed)
    state.status = message or ""
    state.failed = failed == true
    termica.panel.mark_dirty(PANEL_ID)
end

local function fail(message)
    set_status(message, true)
    termica.toast("warning", "Serial: " .. message)
    return nil, message
end

local function copy_settings(from, into)
    into = into or {}
    for _, key in ipairs(FIELDS) do
        if from[key] ~= nil then into[key] = from[key] end
    end
    return into
end

-- 115200.0 and 1.0 read better without the fraction; 1.5 keeps it.
local function show(value)
    if type(value) == "boolean" then return value and "on" or "off" end
    if type(value) == "number" then return string.format("%g", value) end
    return value == nil and "?" or tostring(value)
end

local function describe(s)
    return string.format("%s  %d %s%s%s", s.port, s.baud, show(s.data_bits),
                         s.parity:sub(1, 1):upper(), show(s.stop_bits))
end

function M.refresh()
    state.ports = serial.list_ports()
    state.listed = true
    termica.panel.mark_dirty(PANEL_ID)
    return state.ports
end

-- Open a console in a new tab. `settings` fills in from the panel's settings.
-- Returns the tab id, or nil and a message.
function M.open(settings)
    local s = copy_settings(settings, copy_settings(state.settings))
    local known = s.port and state.tabs[s.port]
    local info = known and serial.info(known)
    if info and info.connected and info.port == s.port then
        return fail(s.port .. " is already open in another tab")
    end
    local tab, err = serial.open(s)
    if not tab then return fail(err) end
    state.tabs[s.port] = tab
    termica.panel.focus(nil)    -- typing goes to the console, not the panel
    -- The tab opens even when the port does not: it says why and can retry.
    info = serial.info(tab)
    if info and info.connected then
        set_status("Opened " .. s.port)
    else
        set_status("Could not open " .. s.port .. "; see its tab", true)
    end
    return tab
end

local function next_value(row, current, step)
    local values = row.values
    for i, v in ipairs(values) do
        if v == current then return values[(i - 1 + step) % #values + 1] end
    end
    if type(current) ~= "number" then return values[1] end
    -- An unusual speed: continue from its place in the list.
    if step > 0 then
        for _, v in ipairs(values) do
            if v > current then return v end
        end
        return values[1]
    end
    for i = #values, 1, -1 do
        if values[i] < current then return values[i] end
    end
    return values[#values]
end

local function change(row, step)
    local info = serial.info()
    local current = info or state.settings
    local value = next_value(row, current[row.key], step)
    if info then
        local ok, err = serial.configure({ [row.key] = value })
        if not ok then return fail(err) end
    else
        state.settings[row.key] = value
    end
    set_status(row.label .. ": " .. show(value))
end

-- Actions on the console in the active pane.
local function act(fn, done)
    local ok, err = fn()
    if not ok then return fail(err) end
    set_status(done)
    return true
end

function M.send_break(ms)
    return act(function() return serial.send_break(ms) end, "Break sent")
end

function M.toggle_connection()
    local info = serial.info()
    if not info then return fail("the active pane is not a serial console") end
    if info.connected then
        return act(serial.disconnect, "Disconnected " .. info.port)
    end
    local ok = act(serial.connect, "Connected " .. info.port)
    if ok then termica.panel.focus(nil) end
    return ok
end

function M.toggle_line(line)
    local info = serial.info()
    if not info then return fail("the active pane is not a serial console") end
    return act(function() return serial.set_line(line, not info[line]) end,
               line:upper() .. (info[line] and " off" or " on"))
end

local function button(ui, id, label, opts)
    opts = opts or {}
    ui:button(id, {
        width = opts.width or "fit",
        height = "fit",
        padding = { left = 8, right = 8, top = 4, bottom = 4 },
        corner_radius = 5,
        bg = opts.bg or { 255, 255, 255, 24 },
    }, function()
        ui:text(label, { color = opts.fg or "#d7deef" })
        if opts.detail and opts.detail ~= "" then
            ui:text("  " .. opts.detail, { color = "#8f98b2" })
        end
    end)
end

local function heading(ui, label)
    ui:text(label, { color = "#9aa6c3", bold = true })
end

local function build_active(ui, info)
    heading(ui, "Active console")
    ui:text(describe(info), { color = "#e6ebf8" })
    ui:text(info.connected and "connected" or "disconnected",
            { color = info.connected and "#8ccf9a" or "#e0af68" })
    ui:row({ width = "grow", height = "fit", gap = 6 }, function()
        button(ui, "connection", info.connected and "Disconnect" or "Connect",
               { bg = { 90, 140, 230, 70 }, fg = "#edf3ff" })
        if info.connected then button(ui, "break", "Break") end
    end)
    if info.connected then
        ui:row({ width = "grow", height = "fit", gap = 6 }, function()
            button(ui, "line:dtr", "DTR " .. show(info.dtr))
            button(ui, "line:rts", "RTS " .. show(info.rts))
        end)
        if info.cts ~= nil then
            ui:text(string.format("CTS %s  DSR %s  CD %s  RI %s", show(info.cts),
                                  show(info.dsr), show(info.cd), show(info.ri)),
                    { color = "#8f98b2" })
        end
    end
    ui:divider({ color = { 255, 255, 255, 20 } })
end

local function build_lists(ui)
    if #state.profiles > 0 then
        heading(ui, "Profiles")
        for i, p in ipairs(state.profiles) do
            button(ui, "profile:" .. i, p.name, { width = "grow", detail = p.settings.port })
        end
    end
    ui:row({ width = "grow", height = "fit", gap = 8, align_y = "center" }, function()
        heading(ui, "Ports")
        button(ui, "refresh", "Refresh")
    end)
    if #state.ports == 0 then
        ui:text("No serial ports found", { color = "#8f98b2" })
    end
    for i, p in ipairs(state.ports) do
        -- Windows repeats the port in the description: "USB Serial (COM3)".
        local detail = p.description:gsub("%s*%(" .. p.name:gsub("%p", "%%%0") .. "%)$", "")
        button(ui, "port:" .. i, p.name, { width = "grow", detail = detail })
    end
    ui:divider({ color = { 255, 255, 255, 20 } })
end

local function build_settings(ui, info)
    heading(ui, info and "Settings of the active console" or "Settings for the next port")
    local current = info or state.settings
    for i, row in ipairs(ROWS) do
        ui:row({ width = "grow", height = "fit", gap = 6, align_y = "center" }, function()
            ui:box({ width = "grow", height = "fit" }, function()
                ui:text(row.label, { color = "#b8c1d9" })
            end)
            if #row.values > 2 then button(ui, "prev:" .. i, "-") end
            button(ui, "next:" .. i, show(current[row.key]),
                   { bg = { 255, 255, 255, 12 }, fg = "#e6ebf8" })
            if #row.values > 2 then button(ui, "more:" .. i, "+") end
        end)
    end
end

local function on_build(ui, _panel_state)
    if not state.listed then
        state.ports = serial.list_ports()
        state.listed = true
    end
    local info = serial.info()
    ui:column({ width = "grow", height = "grow", padding = 10, gap = 8 }, function()
        ui:text("Serial console", { color = "#e8eeff", bold = true })
        ui:divider({ color = { 255, 255, 255, 28 } })
        ui:scroll("serial_scroll", { width = "grow", height = "grow", gap = 6 }, function()
            if info then build_active(ui, info) end
            build_lists(ui)
            build_settings(ui, info)
            if state.status ~= "" then
                ui:text(state.status, { color = state.failed and "#f7768e" or "#8ccf9a",
                                        wrap = true })
            end
        end)
    end)
end

local function on_event(ev)
    if ev.type ~= "click" then return false end
    local kind, arg = ev.id:match("^(%a+):?(%w*)$")
    local index = tonumber(arg)
    if kind == "refresh" then
        M.refresh()
    elseif kind == "connection" then
        M.toggle_connection()
    elseif kind == "break" then
        M.send_break()
    elseif kind == "line" then
        M.toggle_line(arg)
    elseif kind == "port" and state.ports[index] then
        M.open({ port = state.ports[index].name })
    elseif kind == "profile" and state.profiles[index] then
        M.open(state.profiles[index].settings)
    elseif kind == "prev" and ROWS[index] then
        change(ROWS[index], -1)
    elseif (kind == "next" or kind == "more") and ROWS[index] then
        change(ROWS[index], 1)
    else
        return false
    end
    return true
end

function M.toggle()
    -- Devices come and go: look again each time the panel opens.
    state.listed = false
    return termica.panel.toggle(PANEL_ID)
end

function M.show()
    state.listed = false
    return termica.panel.show(PANEL_ID)
end

function M.hide()
    return termica.panel.hide(PANEL_ID)
end

local DEFAULTS = {
    baud = 115200, data_bits = 8, parity = "none", stop_bits = 1, flow = "none",
    newline = "cr", implicit_cr = false, local_echo = false, dtr = true, rts = true,
}

-- Any port name does for checking settings that come without one.
local SAMPLE_PORT = termica.platform == "windows" and "COM1" or "/dev/ttyS0"

-- Report a mistake in termica.lua once, when it loads, and leave that entry out.
local function valid(settings, what)
    local ok, err = serial.check(settings)
    if ok then return true end
    termica.toast("warning", ("Serial: %s: %s"):format(what, err))
    termica.log_warn(("serial_console: %s: %s"):format(what, err))
    return false
end

local function add_profile(profile, index)
    local name = type(profile) == "table" and profile.name or nil
    if type(name) ~= "string" or name == "" then
        return valid({}, "profile " .. index .. " needs a name")
    end
    -- Check everything but the name as written, so a misspelled key shows.
    local written = {}
    for key, value in pairs(profile) do
        if key ~= "name" then written[key] = value end
    end
    if not valid(written, "profile '" .. name .. "'") then return end
    -- A profile does not depend on what the panel is set to at the moment.
    local settings = copy_settings(written, copy_settings(state.settings))
    state.profiles[#state.profiles + 1] = { name = name, settings = settings }
    termica.palette.register({
        label = "Serial: " .. name,
        detail = settings.port,
        action = function() M.open(settings) end,
    })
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
    state.profiles = {}
    state.settings = copy_settings(DEFAULTS)
    if opts.defaults then
        local written = { port = SAMPLE_PORT }
        for key, value in pairs(opts.defaults) do written[key] = value end
        if valid(written, "defaults") then copy_settings(opts.defaults, state.settings) end
    end
    state.settings.port = nil
    for i, profile in ipairs(opts.profiles or {}) do add_profile(profile, i) end

    if type(config) == "table" and opts.key ~= false then
        config.keys = config.keys or {}
        config.keys[opts.key or "Ctrl+Shift+L"] = termica.action_callback(function()
            M.toggle()
        end)
    end

    termica.palette.register({ label = "Serial: Show or hide the panel", action = function() M.toggle() end })
    termica.palette.register({ label = "Serial: Connect or disconnect", action = function() M.toggle_connection() end })
    termica.palette.register({ label = "Serial: Send break", action = function() M.send_break() end })

    termica.panel.register({
        id = PANEL_ID,
        title = opts.title or "Serial console",
        dock = opts.dock or "right",
        width = opts.width or 320,
        min_width = 240,
        max_width = 520,
        visible = opts.visible == true,
        focusable = true,
        resizable = true,
        glass = opts.glass ~= false,
        on_build = on_build,
        on_event = on_event,
    })
    return M
end

return M
