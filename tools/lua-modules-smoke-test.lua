-- Headless smoke test for examples/modules.
--
-- Run from the repository root (or any directory):
--   lua tools/lua-modules-smoke-test.lua
--
-- The script stubs the `termica` module, captures the registered hooks, and
-- drives the modules with fake DrawContext/Window/Pane objects. It requires
-- Lua 5.4 and no built termica binary.

local script = debug.getinfo(1, "S").source:sub(2):gsub("\\", "/")
local root = script:match("^(.*)/tools/[^/]+$") or "."
package.path = root .. "/examples/?.lua;" ..
               root .. "/examples/?/init.lua;" .. package.path

local checks = 0
local function check(condition, message)
    checks = checks + 1
    if not condition then
        error("FAIL: " .. message, 2)
    end
end

local hooks = {}
local logs = {}
local toasts = {}

package.preload["termica"] = function()
    return {
        on = function(event, fn) hooks[event] = fn end,
        log_info = function(msg) logs[#logs + 1] = "info: " .. msg end,
        log_warn = function(msg) logs[#logs + 1] = "warn: " .. msg end,
        log_error = function(msg) logs[#logs + 1] = "error: " .. msg end,
        toast = function(level, msg) toasts[#toasts + 1] = level .. ": " .. msg end,
        action_callback = function(fn) return { __termica_callback = fn } end,
        spawn_Queue = {},
        spawn_async = function(argv, opts, cb)
            if type(opts) == "function" then
                cb = opts
                opts = {}
            end
            assert(type(argv) == "table" and #argv >= 1, "spawn_async: argv must be non-empty")
            for i = 1, #argv do
                assert(type(argv[i]) == "string" and (i > 1 or argv[i] ~= ""),
                       string.format("spawn_async: invalid argv[%d] (%s)", i, type(argv[i])))
            end
            local q = package.loaded["termica"].spawn_Queue
            q[#q + 1] = { argv = argv, opts = opts or {}, cb = cb }
            return true
        end,
        load_toml = function(path)
            local resolved = path
            local f = io.open(resolved, "r")
            if not f then
                resolved = root .. "/examples/" .. path
                f = io.open(resolved, "r")
            end
            assert(f, "load_toml stub could not open " .. tostring(path))
            local text = f:read("*a")
            f:close()
            local out = {}
            local cur = out
            for raw in text:gmatch("[^\r\n]+") do
                local line = raw:gsub("^%s+", ""):gsub("%s+$", "")
                if line ~= "" and line:sub(1, 1) ~= "#" then
                    local sec1, sec2 = line:match("^%[([%w_%-]+)%.([%w_%-]+)%]$")
                    local sec = line:match("^%[([%w_%-]+)%]$")
                    if sec1 and sec2 then
                        out[sec1] = out[sec1] or {}
                        out[sec1][sec2] = out[sec1][sec2] or {}
                        cur = out[sec1][sec2]
                    elseif sec then
                        out[sec] = out[sec] or {}
                        cur = out[sec]
                    else
                        local k, v = line:match("^([%w_%-]+)%s*=%s*\"(.-)\"$")
                        if k then
                            cur[k] = v
                        end
                    end
                end
            end
            return out
        end,
        statusbar = {
            registered = {},
            values = {},
            merge = function(dst, src)
                dst = type(dst) == "table" and dst or {}
                if type(src) ~= "table" then return dst end
                for k, v in pairs(src) do
                    if type(v) == "table" and type(dst[k]) == "table" then
                        package.loaded["termica"].statusbar.merge(dst[k], v)
                    elseif type(v) == "table" then
                        dst[k] = package.loaded["termica"].statusbar.merge({}, v)
                    else
                        dst[k] = v
                    end
                end
                return dst
            end,
            register = function(name, opts)
                package.loaded["termica"].statusbar.registered[name] = opts
            end,
            set = function(name, val)
                package.loaded["termica"].statusbar.values[name] = val
            end,
            refresh = function() end,
        },
        panel = {
            specs = {},
            dirty = 0,
            focused_id = nil,
            register = function(spec)
                package.loaded["termica"].panel.specs[spec.id] = spec
                return true
            end,
            unregister = function(id)
                package.loaded["termica"].panel.specs[id] = nil
                return true
            end,
            show = function(id)
                local s = package.loaded["termica"].panel.specs[id]
                if s then s.visible = true end
                return s ~= nil
            end,
            hide = function(id)
                local s = package.loaded["termica"].panel.specs[id]
                if s then s.visible = false end
                return s ~= nil
            end,
            toggle = function(id)
                local s = package.loaded["termica"].panel.specs[id]
                if not s then return false end
                s.visible = not s.visible
                return s.visible
            end,
            is_visible = function(id)
                local s = package.loaded["termica"].panel.specs[id]
                return s ~= nil and s.visible == true
            end,
            focus = function(id)
                package.loaded["termica"].panel.focused_id = id
                return true
            end,
            mark_dirty = function(_id)
                package.loaded["termica"].panel.dirty = package.loaded["termica"].panel.dirty + 1
            end,
        },
        fs = {
            queue = {},
            next_id = 0,
            list_dir_async = function(path, opts, cb)
                if type(opts) == "function" then
                    cb = opts
                    opts = {}
                end
                local f = package.loaded["termica"].fs
                f.next_id = f.next_id + 1
                f.queue[#f.queue + 1] = {
                    req_id = f.next_id,
                    path = path,
                    opts = opts or {},
                    cb = cb,
                }
                return f.next_id
            end,
            cancel = function(_req_id) end,
        },
        config_dir = root,
        platform = "linux",
        color_presets = {
            dark = {
                scheme = "dark",
                foreground = "#eeeeee",
                background = "#111111",
                cursor = "#aaaaaa",
                selection_foreground = "#ffffff",
                selection_background = "#333333",
                palette = {
                    "#000000", "#aa0000", "#00aa00", "#aa5500",
                    "#0000aa", "#aa00aa", "#00aaaa", "#aaaaaa",
                    "#555555", "#ff5555", "#55ff55", "#ffff55",
                    "#5555ff", "#ff55ff", "#55ffff", "#ffffff",
                },
            },
            light = {
                scheme = "light",
                foreground = "#222222",
                background = "#fdfdfd",
                cursor = "#444444",
                palette = {
                    "#000000", "#cc0000", "#00cc00", "#cc6600",
                    "#0000cc", "#cc00cc", "#00cccc", "#cccccc",
                    "#666666", "#ff6666", "#66ff66", "#ffff66",
                    "#6666ff", "#ff66ff", "#66ffff", "#ffffff",
                },
            },
        },
    }
end

local function new_ctx(focused)
    local ctx = {
        width = 1200,
        height = 800,
        scale = 1,
        grid_left = 10,
        grid_top = 50,
        grid_width = 1180,
        grid_height = 700,
        cell_width = 10,
        cell_height = 20,
        time_ms = 10000,
        idle_ms = 0,
        input_idle_ms = 0,
        grid_idle_ms = 0,
        focused = focused,
        active_tab = 1,
        tab_count = 2,
        backdrop = "mica",
        opacity = 1,
        commands = {},
        redraw = nil,
    }

    function ctx:record(kind, ...)
        self.commands[#self.commands + 1] = { kind = kind, args = { ... } }
    end

    function ctx:fill_rect(...) self:record("fill_rect", ...) end
    function ctx:stroke_rect(...) self:record("stroke_rect", ...) end
    function ctx:rounded_rect(...) self:record("rounded_rect", ...) end
    function ctx:line(...) self:record("line", ...) end
    function ctx:text(...) self:record("text", ...) end
    function ctx:image(...) self:record("image", ...) end
    function ctx:request_redraw(ms) self.redraw = ms end
    return ctx
end

local function has_command(ctx, kind, predicate)
    for _, command in ipairs(ctx.commands) do
        if command.kind == kind and predicate(command.args) then
            return true
        end
    end
    return false
end

local function has_text(ctx, text)
    return has_command(ctx, "text", function(args)
        return tostring(args[1]) == text
    end)
end

local function new_window()
    local window = {
        redraws = 0,
        new_tabs = 0,
        reloads = 0,
        window_toasts = {},
    }
    function window:request_redraw() self.redraws = self.redraws + 1 end
    function window:new_tab() self.new_tabs = self.new_tabs + 1 end
    function window:reload_config() self.reloads = self.reloads + 1 end
    function window:toast(level, msg)
        self.window_toasts[#self.window_toasts + 1] = level .. ": " .. msg
    end
    function window:get_dimensions()
        return { active_tab = 1, tab_count = 2, columns = 100, rows = 30 }
    end
    return window
end

local function new_pane()
    local pane = {
        sent = {},
        cwd = "/tmp/work",
        title = "bash",
        running = false,
    }
    function pane:get_cwd() return self.cwd end
    function pane:get_title() return self.title end
    function pane:get_dimensions() return { columns = 100, rows = 30 } end
    function pane:is_command_running() return self.running end
    function pane:send_text(text) self.sent[#self.sent + 1] = text end
    return pane
end

local function mkdir(path)
    if package.config:sub(1, 1) == "\\" then
        return os.execute('mkdir "' .. path .. '" 2>nul')
    end
    return os.execute('mkdir -p "' .. path .. '" 2>/dev/null')
end

local function remove_tree(path)
    if package.config:sub(1, 1) == "\\" then
        return os.execute('rmdir /s /q "' .. path .. '" 2>nul')
    end
    return os.execute('rm -rf "' .. path .. '" 2>/dev/null')
end

local function write_file(path, contents)
    local file = assert(io.open(path, "wb"))
    file:write(contents)
    file:close()
end

-- Load every module, then enable the overlay/config ones in one shared VM.
local overlay = require("modules.overlay")
local hud_clock = require("modules.hud_clock")
local focus_glow = require("modules.focus_glow")
local cheatsheet = require("modules.cheatsheet")
local key_tools = require("modules.key_tools")
local pomodoro = require("modules.pomodoro")
local quick_actions = require("modules.quick_actions")
local tab_titles = require("modules.tab_titles")
local theme = require("modules.theme")
local watermark = require("modules.watermark")
local screensaver = require("modules.screensaver")

check(type(hooks["render-overlay"]) == "function", "overlay hook registered")

local pomo_now = 0
local config = { keys = {}, colors = {}, window = {}, font = {} }
theme.apply(config, {
    preset = "light",
    cursor = "#123456",
    opacity = 0.91,
    font_size = 12.5,
})
check(config.colors.scheme == "light", "theme applies the light scheme")
check(config.colors.cursor == "#123456", "theme applies explicit overrides")
check(config.colors.foreground == "#222222", "theme copies preset foreground")
check(#config.colors.palette == 16, "theme copies the 16-color palette")
check(config.window.opacity == 0.91 and config.font.size == 12.5,
      "theme applies window and font overrides")
theme.apply(config, "missing")
check(config.colors.scheme == "dark", "unknown preset falls back to dark")

hud_clock.setup({ show_date = true })
focus_glow.setup({ color = "#7aa2f7", dim = 0.03 })
cheatsheet.setup(config, { key = "F1" })
key_tools.setup(config)
local pomo = pomodoro.setup(config, {
    key = "F6",
    reset_key = "F7",
    work_minutes = 1,
    break_minutes = 1,
    now = function() return pomo_now end,
    notify = function(level, msg) toasts[#toasts + 1] = level .. ": " .. msg end,
})
local actions = quick_actions.setup(config)
watermark.setup({
    path = "banner.svg",
    position = "bottom_right",
    width = 120,
    aspect = 4,
    alpha = 0.2,
})
screensaver.setup({ timeout_seconds = 1, interval_ms = 50, char_set = "@", seed = 1 })
tab_titles.setup({ show_git = true })

check(type(config.keys.F1) == "function", "cheat-sheet binding installed")
check(type(config.keys.F2) == "function", "key-tools binding installed")
check(type(config.keys.F4) == "function", "key-tools timestamp binding installed")
check(type(config.keys.F6) == "function", "pomodoro binding installed")
check(type(config.keys.F7) == "function", "pomodoro reset binding installed")
check(type(config.keys["Ctrl+Shift+Space"]) == "function",
      "quick-actions toggle installed")
check(type(config.keys["Ctrl+Shift+1"]) == "function",
      "quick-actions action chord installed")

local window = new_window()
local pane = new_pane()

-- Unfocused render: overlay layers, clock, glow, watermark.
local unfocused = new_ctx(false)
hooks["render-overlay"](unfocused)
check(#unfocused.commands > 0, "unfocused overlay produced commands")
check(unfocused.redraw and unfocused.redraw >= 16, "overlay requested a redraw")
check(has_command(unfocused, "stroke_rect", function() return true end),
      "focus glow drew its border")
check(has_command(unfocused, "image", function(args)
    return tostring(args[1]) == "banner.svg" and args[6] == 0.2
end), "watermark issued the cached-image command")
check(has_command(unfocused, "text", function(args)
    return tostring(args[1]):match("^%d%d:%d%d$") ~= nil
end), "clock drew a HH:MM label")

-- Matrix screensaver: no effect before timeout, then grid takeover + animation.
local waiting = new_ctx(false)
waiting.input_idle_ms = 500
hooks["render-overlay"](waiting)
check(not has_command(waiting, "text", function(args)
    return tostring(args[1]) == "@"
end), "screensaver stays inactive before timeout")

local function is_rain(args) return tostring(args[1]):find("@", 1, true) ~= nil end
local screensaver_ctx, rained
for _ = 1, 200 do
    screensaver_ctx = new_ctx(false)
    screensaver_ctx.input_idle_ms = 2000    -- idle_ms stays 0: a program is printing
    hooks["render-overlay"](screensaver_ctx)
    rained = rained or has_command(screensaver_ctx, "text", is_rain)
end
check(has_command(screensaver_ctx, "fill_rect", function(args)
    return args[1] == 10 and args[2] == 50 and
           args[3] == 1180 and args[4] == 700
end), "screensaver takes over the terminal grid while programs print")
check(rained, "screensaver draws falling characters")
check(screensaver_ctx.redraw and screensaver_ctx.redraw >= 16,
      "screensaver requests animated redraws")
local touched = new_ctx(false)
hooks["render-overlay"](touched)
check(not has_command(touched, "text", is_rain), "input stops the screensaver")

-- Focused render: no glow border.
local focused = new_ctx(true)
hooks["render-overlay"](focused)
check(not has_command(focused, "stroke_rect", function() return true end),
      "focus glow stays hidden while focused")

-- Cheat sheet toggle and rendering.
config.keys.F1(window, pane)
check(window.redraws > 0, "cheat-sheet toggle requested a redraw")
local sheet = new_ctx(true)
hooks["render-overlay"](sheet)
check(has_text(sheet, "termica shortcuts"), "cheat sheet rendered")
config.keys.F1(window, pane)

-- Pane/Window proxy helpers.
local sent_before = #pane.sent
config.keys.F2(window, pane)
check(#window.window_toasts > 0, "key tools reported pane state")
check(window.window_toasts[#window.window_toasts]:find("100x30", 1, true) ~= nil,
      "key tools included the pane dimensions")
config.keys.F4(window, pane)
check(#pane.sent == sent_before + 1, "key tools inserted a timestamp")
pane.running = true
config.keys.F4(window, pane)
check(#pane.sent == sent_before + 1, "key tools refused to type mid-command")
check(window.window_toasts[#window.window_toasts]:find("only available", 1, true)
      ~= nil, "key tools warned about the running command")
pane.running = false

-- Pomodoro: start, work completion, break completion, reset.
pomo_now = 1000
config.keys.F6(window, pane)
check(pomo.state.phase == "work", "pomodoro started a work phase")
hooks["render-overlay"](new_ctx(false))
pomo_now = 1061
hooks["render-overlay"](new_ctx(false))
check(pomo.state.phase == "break", "pomodoro switched to the break phase")
check(toasts[#toasts]:find("Focus complete", 1, true) ~= nil,
      "pomodoro announced the focus transition")
pomo_now = 1122
hooks["render-overlay"](new_ctx(false))
check(pomo.state.phase == "idle", "pomodoro returned to idle after the break")
config.keys.F7(window, pane)
check(pomo.state.phase == "idle", "pomodoro reset returns to idle")

-- Quick actions: menu rendering, new tab, prompt guard, send_text.
config.keys["Ctrl+Shift+Space"](window, pane)
check(actions.state.visible, "quick actions opened")
local menu = new_ctx(true)
hooks["render-overlay"](menu)
check(has_text(menu, "Quick actions"), "quick actions rendered")
actions.run(1, window, pane)
check(window.new_tabs == 1, "quick action opened a new tab")
check(not actions.state.visible, "quick action closed the menu")
actions.show()
pane.running = true
actions.run(2, window, pane)
check(#pane.sent == sent_before + 1, "quick action honored the prompt guard")
check(window.window_toasts[#window.window_toasts]:find("idle prompt", 1, true)
      ~= nil, "quick action warned about the running command")
pane.running = false
actions.run(2, window, pane)
check(pane.sent[#pane.sent] == "git status\r", "quick action sent shell input")

-- Tab titles: branch and detached HEAD.
local base = os.tmpname()
os.remove(base)
base = base .. (package.config:sub(1, 1) == "\\" and "\\termica-smoke"
                                                 or "-termica-smoke")
check(mkdir(base) ~= nil, "created tab-title temp directory")
check(mkdir(base .. "/.git") ~= nil, "created tab-title fake .git")
write_file(base .. "/.git/HEAD", "ref: refs/heads/feature/lua\n")
local title = hooks["format-tab-title"]({
    tab_index = 2,
    is_active = true,
    title = "",
    cwd = base,
    command_running = false,
})
check(title:find("2:", 1, true) ~= nil, "tab title included the index")
check(title:find("feature/lua", 1, true) ~= nil, "tab title included the branch")
check(title:find("termica%-smoke") ~= nil,
      "tab title included the cwd basename")

write_file(base .. "/.git/HEAD", "abcdef1234567890\n")
local detached = hooks["format-tab-title"]({
    tab_index = 1,
    is_active = false,
    title = "",
    cwd = base,
    command_running = true,
})
check(detached:find("abcdef1", 1, true) ~= nil, "tab title used detached hash")
check(detached:find("\u{25CF}", 1, true) ~= nil, "tab title flagged a running command")
remove_tree(base)

-- Overlay error isolation: a broken layer is dropped, others keep drawing.
overlay.add(function() error("intentional smoke-test failure") end)
local after_error = new_ctx(false)
local ok, err = pcall(hooks["render-overlay"], after_error)
check(ok, "broken overlay layer did not abort the hook: " .. tostring(err))
check(#after_error.commands > 0, "healthy overlay layers still rendered")
check(logs[#logs]:find("overlay layer failed", 1, true) ~= nil,
      "broken overlay layer was logged")

-- Agent Hub: user-var-changed, tab badges, 7-harness launcher, send context.
do
    local hub_cfg = { keys = {} }
    local agent_hub = require("modules.agent_hub")
    agent_hub.setup(hub_cfg, { show_hud = true, format_tabs = true })

    local launched_opts = nil
    local focused_id = nil
    local sent_to_tab = nil
    local hub_win = {
        toasts = {},
        redraws = 0,
        tabs = {
            { tab_index = 1, tab_id = 1, is_active = true, title = "shell", cwd = "/work/app", user_vars = {} },
            { tab_index = 2, tab_id = 2, is_active = false, title = "claude", cwd = "/work/app", user_vars = { AGENT_NAME = "claude", AGENT_STATE = "approval", AGENT_TASK = "edit main.c" } },
        },
    }
    function hub_win:toast(level, msg) table.insert(self.toasts, level .. ":" .. msg) end
    function hub_win:request_redraw() self.redraws = self.redraws + 1 end
    function hub_win:get_dimensions() return { tab_count = #self.tabs, active_tab = 1 } end
    function hub_win:get_tabs() return self.tabs end
    function hub_win:new_tab(opts) launched_opts = opts return 3 end
    function hub_win:focus_tab_by_id(id) focused_id = id return true end
    function hub_win:send_text_to_tab(id, text) sent_to_tab = { id = id, text = text } return true end

    local bg_pane = {}
    function bg_pane:get_tab_id() return 2 end
    function bg_pane:get_user_vars() return hub_win.tabs[2].user_vars end
    function bg_pane:get_cwd() return "/work/app" end

    hooks["user-var-changed"](hub_win, bg_pane, "AGENT_STATE", "approval")
    check(#hub_win.toasts > 0 and hub_win.toasts[#hub_win.toasts]:find("claude", 1, true) ~= nil,
          "agent_hub toasted on background approval attention")

    local badge = hooks["format-tab-title"](hub_win.tabs[2])
    check(badge:find("claude", 1, true) ~= nil and badge:find("edit main.c", 1, true) ~= nil,
          "agent_hub formatted tab title with agent name and task")

    hub_cfg.keys["Ctrl+Shift+A"].__termica_callback(hub_win, bg_pane)
    hub_cfg.keys["Ctrl+Shift+4"].__termica_callback(hub_win, bg_pane)
    check(launched_opts ~= nil and launched_opts.command[1] == "claude",
          "agent_hub launcher spawned claude tab with options")

    local src_pane = {}
    function src_pane:get_tab_id() return 1 end
    function src_pane:get_selection() return "error: undefined reference" end
    function src_pane:get_visible_text() return "" end
    hub_cfg.keys["Ctrl+Shift+E"].__termica_callback(hub_win, src_pane)
    check(focused_id == 2 and sent_to_tab ~= nil and sent_to_tab.text == "error: undefined reference",
          "agent_hub sent selection to agent tab")
    local hud_ctx = new_ctx(true)
    hooks["render-overlay"](hud_ctx)
    check(has_command(hud_ctx, "text", function(args)
              return tostring(args[1]):find("claude:approval", 1, true) ~= nil
          end),
          "agent_hub overlay HUD rendered active agent badge")
end

-- Copilot Usage HUD: snapshot parsing, overlay pill + bar, low-budget toast, detail hotkey.
do
    local tmp_dir = os.getenv("TEMP") or os.getenv("TMPDIR") or "/tmp"
    local usage_file = tmp_dir .. "/termica-copilot-usage-smoke.json"
    write_file(usage_file,
        '{"host":"aptv.ghe.com","plan":"enterprise","remaining":42,"entitlement":300,' ..
        '"percent_remaining":14.0,"unlimited":false,"overage":0,' ..
        '"reset_date":"2026-12-31T00:00:00Z","updated_at":1733660000,"error":""}')

    local u_cfg = { keys = {} }
    local copilot_usage = require("modules.copilot_usage")
    copilot_usage.setup(u_cfg, {
        host = "aptv.ghe.com",
        cache_path = usage_file,
        poll_ms = 1000,
        warn_percent = 25,
        critical_percent = 10,
        detail_key = "Ctrl+Shift+U",
    })

    local u_ctx = new_ctx(true)
    u_ctx.time_ms = 5000
    hooks["render-overlay"](u_ctx)
    check(has_command(u_ctx, "text", function(args)
              return tostring(args[1]):find("Copilot 42/300 (14%)", 1, true) ~= nil
          end),
          "copilot_usage rendered remaining quota and percentage")
    check(has_command(u_ctx, "fill_rect", function() return true end),
          "copilot_usage rendered progress bar")
    check(toasts[#toasts]:find("Copilot budget low", 1, true) ~= nil,
          "copilot_usage fired low-budget warning toast")

    local u_win = { toasts = {}, redraws = 0 }
    function u_win:toast(level, msg) table.insert(self.toasts, level .. ":" .. msg) end
    function u_win:request_redraw() self.redraws = self.redraws + 1 end
    u_cfg.keys["Ctrl+Shift+U"].__termica_callback(u_win, nil)
    check(#u_win.toasts == 1 and u_win.toasts[1]:find("aptv.ghe.com", 1, true) ~= nil and
          u_win.toasts[1]:find("Dec 31", 1, true) ~= nil,
          "copilot_usage detail hotkey showed host and reset date")
    u_cfg.keys["Ctrl+Shift+G"].__termica_callback(u_win, nil)
    check(not copilot_usage.state.visible, "copilot_usage toggle key hid the HUD")
    local hidden_ctx = new_ctx(true)
    hidden_ctx.time_ms = 6000
    hooks["render-overlay"](hidden_ctx)
    check(not has_command(hidden_ctx, "text", function(args)
              return tostring(args[1]):find("Copilot 42/300", 1, true) ~= nil
          end),
          "copilot_usage drew nothing while hidden")
    u_cfg.keys["Ctrl+Shift+G"].__termica_callback(u_win, nil)
    check(copilot_usage.state.visible, "copilot_usage toggle key showed the HUD again")
    local pct_cfg = { keys = {} }
    copilot_usage.setup(pct_cfg, {
        host = "aptv.ghe.com",
        cache_path = usage_file,
        display = "percent",
        poll_ms = 1000,
        toggle_key = false,
        detail_key = false,
    })
    local pct_ctx = new_ctx(true)
    pct_ctx.time_ms = 7000
    hooks["render-overlay"](pct_ctx)
    check(has_command(pct_ctx, "text", function(args)
              local s = tostring(args[1])
              return s:find("Copilot 14%", 1, true) ~= nil and s:find("42/300", 1, true) == nil
          end),
          "copilot_usage display = percent shows only percentage")
    os.remove(usage_file)
end

-- Hybrid TOML + Lua custom statusbar modules (`custom_bars.lua` + `bars/dev_context.toml`).
do
    local custom_bars = require("modules.custom_bars")
    local termica_mod = require("termica")
    local cb_cfg = {}
    custom_bars.setup(cb_cfg, { preset = "bars/dev_context.toml" })
    check(type(cb_cfg.statusbar) == "table" and
          cb_cfg.statusbar.right_format:find("$custom.venv", 1, true) ~= nil,
          "custom_bars loaded bars/dev_context.toml into config.statusbar")
    check(type(termica_mod.statusbar.registered.venv) == "table" and
          type(termica_mod.statusbar.registered.node) == "table" and
          type(termica_mod.statusbar.registered.agent) == "table",
          "custom_bars registered venv, node, and agent statusbar modules")

    local sb_dir = os.tmpname()
    os.remove(sb_dir)
    sb_dir = sb_dir .. (package.config:sub(1, 1) == "\\" and "\\termica-cb"
                                                        or "-termica-cb")
    check(mkdir(sb_dir) ~= nil, "created custom_bars temp directory")
    check(mkdir(sb_dir .. "/.venv") ~= nil, "created custom_bars .venv")
    write_file(sb_dir .. "/.venv/pyvenv.cfg", "version = 3.12.4\n")
    write_file(sb_dir .. "/.nvmrc", "v22.9.0\n")

    local cb_pane = new_pane()
    cb_pane.cwd = sb_dir
    cb_pane.user_vars = { AGENT_NAME = "omp", AGENT_STATE = "needs_input" }
    cb_pane.get_user_vars = function() return cb_pane.user_vars end

    local venv_val = termica_mod.statusbar.registered.venv.update(window, cb_pane)
    local node_val = termica_mod.statusbar.registered.node.update(window, cb_pane)
    local agent_val = termica_mod.statusbar.registered.agent.update(window, cb_pane)
    check(venv_val == ".venv (3.12)", "custom_bars detected Python venv version")
    check(node_val == "v22.9.0", "custom_bars detected .nvmrc Node version")
    check(type(agent_val) == "table" and agent_val.value == "omp:needs_input" and
          agent_val.severity == "warn",
          "custom_bars formatted agent warning status from user vars")
    remove_tree(sb_dir)
end

-- Hybrid TOML + Lua weather bar module (`weather_bar.lua` + `bars/weather.toml` + `curl` via `spawn_async`).
do
    local weather_bar = require("modules.weather_bar")
    local termica_mod = require("termica")
    local w_tmp = os.tmpname()
    os.remove(w_tmp)
    local cache_file = w_tmp .. "-wttr-cache.txt"
    local fake_now = 1700000000

    -- Verify icon & severity mapping across conditions and day/night hours.
    local sun_icon, sun_sev = weather_bar.pick_icon_and_severity("o", "Sunny", "+22°C", 13)
    local night_icon, _     = weather_bar.pick_icon_and_severity("o", "Clear", "+16°C", 23)
    local rain_icon, rain_s = weather_bar.pick_icon_and_severity("/", "Light rain", "+14°C", 10)
    local stm_icon, stm_sev = weather_bar.pick_icon_and_severity("/!", "Thunderstorm", "+25°C", 15)
    check(sun_icon == "\u{F0599}" and sun_sev == "ok", "weather_bar maps sunny day to nf-md-weather_sunny")
    check(night_icon == "\u{F0594}", "weather_bar maps clear night to nf-md-weather_night")
    check(rain_icon == "\u{F0597}" and rain_s == "warn", "weather_bar maps rain to warning severity")
    check(stm_icon == "\u{F0593}" and stm_sev == "crit", "weather_bar maps thunderstorm to critical severity")

    -- Setup on top_bar with `display_mode = "temp"`, trigger update -> curl spawn_async -> statusbar.set.
    -- Regression check: Windows uncached setup must pass strict string-only argv to spawn_async.
    termica_mod.platform = "windows"
    termica_mod.spawn_Queue = {}
    weather_bar.setup({}, {
        bar = "top_bar",
        location = "Monterrey",
        cache_path = "C:/nonexistent-termica-test/integrations/weather/wttr-cache.txt",
        now = function() return fake_now end,
    })
    check(#termica_mod.spawn_Queue == 1 and termica_mod.spawn_Queue[1].argv[1] == "cmd.exe" and
          #termica_mod.spawn_Queue[1].argv == 4,
          "weather_bar Windows ensure_parent_dir passes 4 string args without gsub count leak")
    termica_mod.platform = "linux"

    termica_mod.spawn_Queue = {}
    local w_cfg = {}
    weather_bar.setup(w_cfg, {
        bar = "top_bar",
        location = "New York",
        units = "m",
        display_mode = "temp",
        cache_path = cache_file,
        now = function() return fake_now end,
    })
    check(type(w_cfg.top_bar) == "table" and
          w_cfg.top_bar.right_format:find("$custom.weather", 1, true) ~= nil and
          type(w_cfg.top_bar.custom) == "table" and
          type(w_cfg.top_bar.custom.weather) == "table",
          "weather_bar loaded bars/weather.toml and injected $custom.weather into top_bar")

    local reg = termica_mod.statusbar.registered.weather
    check(type(reg) == "table" and type(reg.update) == "function",
          "weather_bar registered $custom.weather provider")
    check(reg.update() == nil and #termica_mod.spawn_Queue == 1,
          "weather_bar spawns async curl job when uncached")
    local job = termica_mod.spawn_Queue[1]
    check(job.argv[1] == "curl" and job.argv[#job.argv]:find("wttr.in/New+York", 1, true) ~= nil,
          "weather_bar builds URL-encoded wttr.in curl command")

    -- Deliver simulated curl stdout and verify pushed icon + temperature and disk cache.
    -- The icon depends on the hour, so pin it to noon.
    local real_date = os.date
    os.date = function(format, ...)
        if format == "%H" then return "12" end
        return real_date(format, ...)
    end
    job.cb(0, "o|Sunny|+24°C|+25°C|42%|↑9km/h\n", false)
    os.date = real_date
    local pushed = termica_mod.statusbar.values.weather
    check(type(pushed) == "table" and pushed.symbol == "\u{F0599} " and
          pushed.value == "24°C" and pushed.severity == "ok",
          "weather_bar pushes Nerd Font icon and temperature on curl completion")

    -- Test standalone icon-only mode (`display_mode = "icon"`) reading warm cache immediately.
    weather_bar.setup(w_cfg, {
        bar = "statusbar",
        display_mode = "icon",
        cache_path = cache_file,
        now = function() return fake_now + 10 end,
    })
    local icon_init = termica_mod.statusbar.registered.weather.value
    check(type(icon_init) == "table" and icon_init.symbol == "\u{F0599}" and icon_init.value == "",
          "weather_bar icon mode loads cached standalone icon immediately")

    -- Detail hotkey shows toast with condition, feels-like, humidity, and wind.
    toasts = {}
    local detail_win = new_window()
    w_cfg.keys["Ctrl+Shift+Y"].__termica_callback(detail_win, new_pane())
    check(#detail_win.window_toasts == 1 and
          detail_win.window_toasts[1]:find("Humidity 42%", 1, true) ~= nil,
          "weather_bar Ctrl+Shift+Y toast displays full wttr.in details")
    os.remove(cache_file)
end

-- folder_tree: CWD-synchronized Clay sidebar + async fs worker integration
do
    local termica_mod = package.loaded["termica"]
    local folder_tree = require("modules.folder_tree")
    local ft_cfg = { keys = {} }
    hooks["pane-focus-changed"] = nil
    hooks["pane-cwd-changed"] = nil
    termica_mod.fs.queue = {}

    folder_tree.setup(ft_cfg, {
        key = "Ctrl+Shift+E",
        width = 260,
        visible = false,
    })
    local spec = termica_mod.panel.specs.folder_tree
    check(type(spec) == "table" and spec.width == 260 and spec.visible == false,
          "folder_tree registered Clay panel with expected dimensions")
    check(type(ft_cfg.keys["Ctrl+Shift+E"]) == "table",
          "folder_tree bound Ctrl+Shift+E toggle keybinding")
    ft_cfg.keys["Ctrl+Shift+E"].__termica_callback()
    check(spec.visible == true,
          "folder_tree toggle keybinding toggles visibility")

    -- Focus change uses pane:get_cwd() and schedules async directory listing.
    local p1 = new_pane()
    p1.cwd = "/repo/alpha"
    hooks["pane-focus-changed"](new_window(), p1)
    check(#termica_mod.fs.queue == 1 and termica_mod.fs.queue[1].path == "/repo/alpha",
          "folder_tree pane-focus-changed queries pane:get_cwd() and starts async scan")

    local first_job = termica_mod.fs.queue[1]
    -- Trigger CWD change before first scan finishes (generation becomes stale).
    hooks["pane-cwd-changed"](new_window(), p1, "/repo/beta")
    check(#termica_mod.fs.queue == 2 and termica_mod.fs.queue[2].path == "/repo/beta",
          "folder_tree pane-cwd-changed enqueues updated root scan")

    local second_job = termica_mod.fs.queue[2]
    -- Deliver newer generation first, then stale older generation for /repo/beta (should be ignored if mismatched gen).
    second_job.cb({
        { name = "src", is_dir = true, is_symlink = false, size = 0, mtime = 1 },
        { name = "README.md", is_dir = false, is_symlink = false, size = 42, mtime = 1 },
    }, nil, { req_id = second_job.req_id, generation = second_job.opts.generation, path = "/repo/beta", truncated = false })

    first_job.cb({
        { name = "stale_dir", is_dir = true, is_symlink = false, size = 0, mtime = 1 },
    }, nil, { req_id = first_job.req_id, generation = first_job.opts.generation, path = "/repo/alpha", truncated = false })

    -- Build rendered UI nodes via fake UiBuilder and verify texts + click/key events.
    local texts = {}
    local fake_ui = {}
    function fake_ui:column(_opts, fn) if fn then fn() end end
    function fake_ui:row(_opts, fn) if fn then fn() end end
    function fake_ui:scroll(_id, _opts, fn) if fn then fn() end end
    function fake_ui:button(_id, _opts, fn) if fn then fn() end end
    function fake_ui:divider(_opts) end
    function fake_ui:spacer(_px) end
    function fake_ui:text(str, _opts) texts[#texts + 1] = str end

    spec.on_build(fake_ui, { id = "folder_tree", width = 260, height = 600, cwd = "/repo/beta" })
    local rendered = table.concat(texts, "\n")
    check(rendered:find("/repo/beta", 1, true) ~= nil and
          rendered:find("> src", 1, true) ~= nil and
          rendered:find("README.md", 1, true) ~= nil,
          "folder_tree on_build renders root header and directory/file rows")

    -- Click folder row -> expands it and requests subdirectory scan; Up/Down/R/H navigate cleanly.
    check(spec.on_event({ type = "click", id = "row:/repo/beta/src" }) == true and
          #termica_mod.fs.queue == 3 and termica_mod.fs.queue[3].path == "/repo/beta/src",
          "folder_tree clicking folder row expands directory and scans child folder")
    check(spec.on_event({ type = "key", key = "Down" }) == true,
          "folder_tree handles Down key navigation")
    check(spec.on_event({ type = "key", key = "H" }) == true and #termica_mod.fs.queue == 4,
          "folder_tree H key toggles hidden files and rescans")
end

-- serial_console: ports, profiles, live settings and line control over a fake termica.serial.
do
    local termica_mod = package.loaded["termica"]
    local palette = {}
    termica_mod.palette = { register = function(spec) palette[spec.label] = spec end }
    local active, next_tab, opened, breaks = nil, 10, {}, 0
    local consoles = {}
    termica_mod.serial = {
        list_ports = function()
            return { { name = "COM1", description = "Communications Port (COM1)" },
                     { name = "COM3", description = "" } }
        end,
        check = function(s)
            if type(s.port) ~= "string" then return nil, "port must be a port name" end
            if s.bauds then return nil, "unknown serial setting 'bauds'" end
            return true
        end,
        open = function(s)
            next_tab = next_tab + 1
            opened[#opened + 1] = s
            active = { tab_id = next_tab, connected = s.port ~= "COM9", cts = true, dsr = false, cd = false, ri = false }
            for k, v in pairs(s) do active[k] = v end
            consoles[next_tab] = active
            return next_tab
        end,
        info = function(id) if id then return consoles[id] end return active end,
        configure = function(s)
            if s.parity == "mark" then return nil, "the port refused these settings" end
            for k, v in pairs(s) do active[k] = v end
            return true
        end,
        send_break = function() breaks = breaks + 1 return true end,
        set_line = function(line, on) active[line] = on return true end,
        connect = function() active.connected = true return true end,
        disconnect = function() active.connected = false return true end,
    }

    local sc = require("modules.serial_console")
    local sc_cfg = { keys = {} }
    toasts = {}
    sc.setup(sc_cfg, {
        defaults = { newline = "lf" },
        profiles = {
            { name = "Router", port = "COM4", baud = 9600 },
            { name = "Typo", port = "COM5", bauds = 9600 },
        },
    })
    local spec = termica_mod.panel.specs.serial_console
    check(spec ~= nil and spec.visible == false and type(sc_cfg.keys["Ctrl+Shift+L"]) == "table",
          "serial_console registered a hidden panel and its key")
    check(palette["Serial: Router"] ~= nil and palette["Serial: Typo"] == nil and #toasts == 1 and
          toasts[1]:find("bauds", 1, true) ~= nil,
          "serial_console adds valid profiles to the palette and reports a misspelled setting")

    local function render()
        local texts, ids = {}, {}
        local ui = {}
        local function open(fn) if fn then fn() end end
        function ui:column(_o, fn) open(fn) end
        function ui:row(_o, fn) open(fn) end
        function ui:box(_o, fn) open(fn) end
        function ui:scroll(_id, _o, fn) open(fn) end
        function ui:button(id, _o, fn)
            check(not ids[id], "serial_console button ids are unique: " .. id)
            ids[id] = true
            open(fn)
        end
        function ui:divider() end
        function ui:text(s) texts[#texts + 1] = s end
        spec.on_build(ui, { id = "serial_console" })
        return table.concat(texts, "\n"), ids
    end
    local function click(id) return spec.on_event({ type = "click", id = id }) end

    local text, ids = render()
    check(text:find("COM1", 1, true) and text:find("Communications Port", 1, true) and
          not text:find("(COM1)", 1, true) and text:find("next port", 1, true) and ids["port:2"],
          "serial_console lists ports with their descriptions")

    click("more:1")
    check(sc.state.settings.baud == 230400, "serial_console + picks the next speed")
    click("prev:1")
    check(sc.state.settings.baud == 115200, "serial_console - picks the previous speed")
    check(click("port:2") == true and opened[1].port == "COM3" and opened[1].baud == 115200 and
          opened[1].newline == "lf" and termica_mod.panel.focused_id == nil,
          "serial_console opens a clicked port with the panel's settings")
    text = render()
    check(text:find("Active console", 1, true) and text:find("COM3  115200 8N1", 1, true) and
          text:find("CTS on", 1, true), "serial_console shows the active console")
    click("port:2")
    check(#opened == 1, "serial_console does not open a port twice")

    click("more:1")
    check(active.baud == 230400 and sc.state.settings.baud == 115200,
          "serial_console changes the active console, not the defaults")
    active.parity = "even"
    click("more:3")
    check(active.parity == "even" and sc.state.failed and
          sc.state.status:find("refused", 1, true) ~= nil,
          "serial_console reports settings the port refuses")
    click("line:dtr")
    click("break")
    click("connection")
    check(active.dtr == false and breaks == 1 and active.connected == false,
          "serial_console controls DTR, break and the connection")
    click("connection")
    check(active.connected == true, "serial_console reconnects")

    palette["Serial: Router"].action()
    check(opened[2].port == "COM4" and opened[2].baud == 9600 and opened[2].newline == "lf",
          "serial_console opens a profile with its own settings over the defaults")
    active = nil
    sc.toggle_connection()
    check(sc.state.failed and click("nothing") == false and
          spec.on_event({ type = "key", key = "A" }) == false,
          "serial_console refuses actions without a console and ignores other events")
    local missing = sc.open({ port = "COM9" })
    check(missing ~= nil and sc.state.failed and
          sc.state.status:find("Could not open COM9", 1, true) ~= nil,
          "serial_console does not report a port that failed to open as opened")
    active = nil
    palette = {}
    sc.setup({ profiles = { { name = "Solo", port = "COM8" } } })
    check(palette["Serial: Solo"] ~= nil and #sc.state.profiles == 1,
          "serial_console setup takes its options as the only argument")
    sc.state.settings.baud = 74880
    click("more:1")
    check(sc.state.settings.baud == 115200, "serial_console steps from an unlisted speed")
end

print(string.format("PASS: %d module smoke checks", checks))
