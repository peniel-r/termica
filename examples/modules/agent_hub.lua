-- termica - Agentic LLM Harness Hub (HUD, tab badges, launcher, context send).
--
-- Integrates OpenCode, OMP, Pi, Claude Code, Codex CLI, Antigravity-CLI, and
-- GitHub Copilot CLI via OSC 1337 SetUserVar / `termica ctl` user variables:
--   AGENT_NAME   : "opencode" | "omp" | "pi" | "claude" | "codex" | "antigravity" | "copilot"
--   AGENT_STATE  : "thinking" | "tool" | "waiting" | "approval" | "done" | "error" | "idle"
--   AGENT_MODEL  : optional model identifier
--   AGENT_TASK   : optional short current task or tool name
--
-- Usage in termica.lua:
--   require("modules.agent_hub").setup(config, {
--     toggle_key = "Ctrl+Shift+A",       -- open/close 7-harness launcher
--     send_context_key = "Ctrl+Shift+E", -- send selection/screen to agent tab
--     toast_on_background_attention = true,
--     show_hud = true,
--     format_tabs = true,
--   })

local termica = require("termica")
local overlay = require("modules.overlay")

local M = {}

local DEFAULT_HARNESSES = {
    { id = "opencode",    label = "OpenCode",        command = { "opencode" } },
    { id = "omp",         label = "OMP (Oh My Pi)",  command = { "omp" } },
    { id = "pi",          label = "Pi Agent",        command = { "pi" } },
    { id = "claude",      label = "Claude Code",     command = { "claude" } },
    { id = "codex",       label = "Codex CLI",       command = { "codex" } },
    { id = "antigravity", label = "Antigravity-CLI", command = { "agy" } },
    { id = "copilot",     label = "GitHub Copilot",  command = { "copilot" } },
}

local STATE_META = {
    thinking = { glyph = "●", color = "#7aa2f7", label = "thinking", attention = false },
    running  = { glyph = "●", color = "#7aa2f7", label = "running",  attention = false },
    tool     = { glyph = "⚙", color = "#bb9af7", label = "tool",     attention = false },
    waiting  = { glyph = "⚠", color = "#e0af68", label = "waiting",  attention = true  },
    approval = { glyph = "⚠", color = "#e0af68", label = "approval", attention = true  },
    error    = { glyph = "✖", color = "#f7768e", label = "error",    attention = true  },
    done     = { glyph = "✓", color = "#9ece6a", label = "done",     attention = true  },
    idle     = { glyph = "○", color = "#737aa2", label = "idle",     attention = false },
}

local function shorten_folder(cwd)
    if not cwd or cwd == "" then
        return ""
    end
    local clean = cwd:gsub("[/\\]+$", "")
    return clean:match("([^/\\]+)$") or clean
end

local function truncate(text, max_chars)
    if not text or #text <= max_chars then
        return text or ""
    end
    return text:sub(1, math.max(1, max_chars - 1)) .. "…"
end

local function state_info(state)
    if not state or state == "" then
        return STATE_META.idle
    end
    return STATE_META[state:lower()] or {
        glyph = "●",
        color = "#7aa2f7",
        label = state,
        attention = false,
    }
end

function M.setup(config, opts)
    opts = opts or {}
    local harnesses = opts.harnesses or DEFAULT_HARNESSES
    local toggle_key = opts.toggle_key or "Ctrl+Shift+A"
    local send_context_key = opts.send_context_key or "Ctrl+Shift+E"
    local show_hud = opts.show_hud ~= false
    local format_tabs = opts.format_tabs ~= false
    local toast_bg = opts.toast_on_background_attention ~= false

    local launcher_open = false
    local agents_by_tab = {} -- [tab_id] = { name, state, model, task, tab_index }
    local last_agent_tab_id = nil

    local function update_agent_record(tab_id, tab_index, uv)
        if not tab_id or not uv then
            return
        end
        local name = uv.AGENT_NAME
        if not name or name == "" then
            agents_by_tab[tab_id] = nil
            return
        end
        agents_by_tab[tab_id] = {
            tab_id = tab_id,
            tab_index = tab_index,
            name = name,
            state = uv.AGENT_STATE or "idle",
            model = uv.AGENT_MODEL or "",
            task = uv.AGENT_TASK or "",
        }
        last_agent_tab_id = tab_id
    end

    -- 1. Live user-var-changed hook (OSC 1337 SetUserVar or `termica ctl set-var`)
    termica.on("user-var-changed", function(window, pane, name, value)
        if name ~= "AGENT_NAME" and name ~= "AGENT_STATE" and
           name ~= "AGENT_MODEL" and name ~= "AGENT_TASK" then
            return
        end
        local tab_id = pane:get_tab_id()
        local uv = pane:get_user_vars()
        update_agent_record(tab_id, nil, uv)

        if toast_bg and name == "AGENT_STATE" and value ~= "" then
            local info = state_info(value)
            if info.attention then
                local dims = window:get_dimensions()
                local tabs = window:get_tabs()
                local is_active = false
                for _, t in ipairs(tabs) do
                    if t.tab_id == tab_id then
                        is_active = t.is_active
                        break
                    end
                end
                if not is_active and dims.tab_count > 1 then
                    local agent = uv.AGENT_NAME or "agent"
                    local level = (value == "error") and "error"
                        or ((value == "approval" or value == "waiting") and "warning" or "info")
                    local task_suffix = (uv.AGENT_TASK and uv.AGENT_TASK ~= "")
                        and (" — " .. truncate(uv.AGENT_TASK, 48)) or ""
                    window:toast(level, agent .. ": " .. info.label .. task_suffix)
                end
            end
        end
        window:request_redraw()
    end)

    -- 2. Tab title badges
    if format_tabs then
        termica.on("format-tab-title", function(tab)
            local uv = tab.user_vars or {}
            update_agent_record(tab.tab_id, tab.tab_index, uv)

            local agent = uv.AGENT_NAME
            if agent and agent ~= "" then
                local info = state_info(uv.AGENT_STATE)
                local detail = (uv.AGENT_TASK and uv.AGENT_TASK ~= "")
                    and truncate(uv.AGENT_TASK, 20)
                    or shorten_folder(tab.cwd)
                if detail ~= "" then
                    return string.format("%s %s (%s)", info.glyph, agent, detail)
                end
                return string.format("%s %s", info.glyph, agent)
            end

            local folder = shorten_folder(tab.cwd)
            if folder ~= "" then
                return folder
            end
            if tab.title and tab.title ~= "" then
                return tab.title
            end
            return "Tab " .. tostring(tab.tab_index)
        end)
    end

    -- 3. Overlay: compact Agent HUD pill + optional Launcher menu
    if show_hud then
        overlay.add(function(ctx)
            -- Compact status pill in top-right when any agent is active
            local active_list = {}
            for _, rec in pairs(agents_by_tab) do
                table.insert(active_list, rec)
            end
            table.sort(active_list, function(a, b) return a.tab_id < b.tab_id end)

            if #active_list > 0 then
                local parts = {}
                local accent = "#7aa2f7"
                for _, rec in ipairs(active_list) do
                    local info = state_info(rec.state)
                    if info.attention then
                        accent = info.color
                    end
                    local s = info.glyph .. " " .. rec.name
                    if rec.state ~= "" and rec.state ~= "idle" then
                        s = s .. ":" .. info.label
                    end
                    table.insert(parts, s)
                end
                local text = table.concat(parts, "  ")
                local pad_x = 10
                local pad_y = 5
                local w = math.min(ctx.width - 24, #text * ctx.cell_width * 0.72 + pad_x * 2 + 12)
                local h = ctx.cell_height + pad_y * 2
                local x = ctx.width - w - 12
                local y = ctx.grid_top + 8
                ctx:rounded_rect(x, y, w, h, 8, "#161822D8", accent .. "CC")
                ctx:text(text, x + pad_x, y + pad_y, "#c0caf5", { bar_font = true })
            end

            -- Launcher modal when toggled open
            if launcher_open then
                local row_h = ctx.cell_height + 6
                local panel_w = math.min(380, ctx.width - 32)
                local panel_h = (#harnesses + 2) * row_h + 24
                local x = math.floor((ctx.width - panel_w) / 2)
                local y = math.floor((ctx.height - panel_h) / 2)

                ctx:rounded_rect(x, y, panel_w, panel_h, 10, "#131620EE", "#7aa2f7CC")
                ctx:text("Launch LLM Harness  (" .. toggle_key .. " to close)",
                         x + 14, y + 12, "#7aa2f7", { bold = true, bar_font = true })
                for idx, h in ipairs(harnesses) do
                    local ry = y + 14 + idx * row_h
                    local line = string.format("[%d]  %s  (%s)",
                                               idx, h.label, table.concat(h.command, " "))
                    ctx:text(line, x + 16, ry, "#c0caf5", { bar_font = true })
                end
                ctx:text("Press Ctrl+Shift+1.." .. tostring(#harnesses) .. " to launch in current CWD",
                         x + 14, y + panel_h - row_h, "#737aa2", { bar_font = true })
            end
        end)
    end

    -- 4. Keybindings: launcher toggle, 1..N launch chords, send-selection-to-agent
    config.keys = config.keys or {}

    config.keys[toggle_key] = termica.action_callback(function(window, _pane)
        launcher_open = not launcher_open
        window:request_redraw()
    end)

    for idx, h in ipairs(harnesses) do
        if idx <= 9 then
            local chord = "Ctrl+Shift+" .. tostring(idx)
            config.keys[chord] = termica.action_callback(function(window, pane)
                if not launcher_open then
                    return
                end
                launcher_open = false
                local cwd = pane and pane:get_cwd() or ""
                local tab_id = window:new_tab({
                    command = h.command,
                    cwd = cwd ~= "" and cwd or nil,
                    env = { TERMICA_AGENT = h.id },
                    user_vars = {
                        AGENT_NAME = h.id,
                        AGENT_STATE = "idle",
                    },
                    activate = true,
                })
                if tab_id then
                    last_agent_tab_id = tab_id
                    window:toast("info", "Launched " .. h.label)
                else
                    window:toast("error", "Could not launch " .. h.label)
                end
                window:request_redraw()
            end)
        end
    end

    config.keys[send_context_key] = termica.action_callback(function(window, pane)
        if not pane then
            return
        end
        local text = pane:get_selection()
        if not text or text == "" then
            text = pane:get_visible_text()
        end
        if not text or text == "" then
            window:toast("warning", "No selection or visible text to send")
            return
        end

        local target_id = nil
        local tabs = window:get_tabs()
        local current_id = pane:get_tab_id()
        for _, t in ipairs(tabs) do
            if t.tab_id ~= current_id and t.user_vars and t.user_vars.AGENT_NAME then
                if t.tab_id == last_agent_tab_id then
                    target_id = t.tab_id
                    break
                end
                target_id = target_id or t.tab_id
            end
        end
        if not target_id then
            window:toast("warning", "No agent tab open (press " .. toggle_key .. " to launch one)")
            return
        end

        window:focus_tab_by_id(target_id)
        window:send_text_to_tab(target_id, text)
        window:toast("info", "Sent context to agent tab #" .. tostring(target_id))
    end)

    return M
end

M.DEFAULT_HARNESSES = DEFAULT_HARNESSES
return M
