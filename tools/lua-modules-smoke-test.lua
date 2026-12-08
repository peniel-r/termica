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

print(string.format("PASS: %d module smoke checks", checks))
