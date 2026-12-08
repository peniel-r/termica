-- termica - a small action launcher rendered as an overlay.
--
-- `Ctrl+Shift+Space` opens the menu; while it is open, `Ctrl+Shift+1` through
-- `Ctrl+Shift+9` run the numbered actions. `Ctrl+Shift+Space` closes it.
--
-- Demonstrates persistent Lua state, `config.keys`, `window:new_tab()`,
-- `window:reload_config()`, `pane:send_text()`, and proxy error handling.
--
--   require("modules.quick_actions").setup(config, {
--     actions = {
--       { label = "New tab", run = function(window) window:new_tab() end },
--       {
--         label = "git status",
--         requires_prompt = true,
--         run = function(_, pane) pane:send_text("git status\r") end,
--       },
--     },
--   })

local termica = require("termica")
local overlay = require("modules.overlay")

local M = {}

local DEFAULT_ACTIONS = {
    {
        label = "New tab",
        run = function(window) window:new_tab() end,
    },
    {
        label = "git status",
        requires_prompt = true,
        run = function(_, pane) pane:send_text("git status\r") end,
    },
    {
        label = "Insert timestamp",
        requires_prompt = true,
        run = function(_, pane)
            pane:send_text(os.date("%Y-%m-%d %H:%M:%S"))
        end,
    },
    {
        label = "List files",
        requires_prompt = true,
        run = function(_, pane)
            pane:send_text(termica.platform == "windows" and "dir\r" or "ls\r")
        end,
    },
    {
        label = "Reload config",
        run = function(window) window:reload_config() end,
    },
}

local function utf8_count(text)
    if utf8 and utf8.len then
        local count = utf8.len(text)
        if count then
            return count
        end
    end
    return #text
end

local function truncate(text, limit)
    if not limit or limit <= 0 then
        return text
    end

    local count = utf8 and utf8.len(text)
    if not count then
        if #text <= limit then
            return text
        end
        return text:sub(1, limit - 1) .. "\u{2026}"
    end
    if count <= limit then
        return text
    end

    local offset = utf8.offset(text, limit)
    return text:sub(1, offset - 1) .. "\u{2026}"
end

function M.setup(config, opts)
    opts = opts or {}

    local toggle_key = opts.toggle_key or "Ctrl+Shift+Space"
    local prefix = opts.action_prefix or "Ctrl+Shift+"
    local actions = opts.actions or DEFAULT_ACTIONS
    local count = math.min(#actions, 9)

    local color = opts.color or "#cdd6f4"
    local muted = opts.muted or "#a6adc8"
    local accent = opts.accent or "#89b4fa"
    local background = opts.background or "#11111bdd"
    local border = opts.border or "#45475a"
    local shadow = opts.shadow or "#00000066"
    local dim = opts.dim or "#00000066"

    config.keys = config.keys or {}

    local state = { visible = false }

    local function show()
        state.visible = true
    end

    local function hide()
        state.visible = false
    end

    local function run_action(index, window, pane)
        local action = actions[index]
        if not action then
            return
        end
        if action.requires_prompt and pane:is_command_running() then
            window:toast("warning", "Quick action needs an idle prompt")
            return
        end

        hide()
        window:request_redraw()

        local ok, err = pcall(action.run, window, pane, action)
        if not ok then
            window:toast("error", tostring(err))
        end
    end

    local function draw(ctx)
        if not state.visible then
            return
        end

        local cell_w = ctx.cell_width
        local cell_h = ctx.cell_height
        if cell_w <= 0 or cell_h <= 0 or ctx.grid_width <= 0 then
            return
        end

        local pad_x = opts.pad_x or math.max(8, math.floor(cell_w * 1.2))
        local pad_y = opts.pad_y or math.max(6, math.floor(cell_h * 0.6))
        local margin = opts.margin or math.max(8, math.floor(cell_w * 1.0))
        local max_columns = math.max(
            1,
            math.floor((ctx.grid_width - margin * 2 - pad_x * 2) / cell_w)
        )

        local title = truncate(opts.title or "Quick actions", max_columns)
        local footer = truncate(
            opts.footer or (prefix .. "1.." .. count .. " to run"),
            max_columns
        )

        local labels = {}
        local label_columns = 0
        for index = 1, count do
            local label = truncate(tostring(actions[index].label or ""),
                                   max_columns)
            labels[index] = label
            label_columns = math.max(label_columns, utf8_count(label))
        end

        local columns = math.max(utf8_count(title), utf8_count(footer))
        columns = math.max(columns, 4 + label_columns)
        columns = math.min(columns, max_columns)

        local width = columns * cell_w + pad_x * 2
        local height = (count + 3) * cell_h + pad_y * 2
        if width > ctx.grid_width - margin * 2 or
           height > ctx.grid_height - margin * 2 then
            return
        end

        local x = ctx.grid_left + math.floor((ctx.grid_width - width) * 0.5)
        local y = ctx.grid_top + math.floor((ctx.grid_height - height) * 0.5)
        local radius = opts.radius or math.min(10, cell_h * 0.7)

        ctx:fill_rect(ctx.grid_left, ctx.grid_top,
                      ctx.grid_width, ctx.grid_height, dim)
        ctx:rounded_rect(x + 4, y + 6, width, height, radius, shadow)
        ctx:rounded_rect(x, y, width, height, radius, background, border)

        local title_width = utf8_count(title) * cell_w
        local title_x = x + math.floor((width - title_width) * 0.5)
        ctx:text(title, title_x, y + pad_y, accent, { bold = true })

        local rows_y = y + pad_y + 2 * cell_h
        local number_x = x + pad_x
        local label_x = number_x + 3 * cell_w
        local description_columns = math.max(1, columns - 3)
        for index = 1, count do
            local row_y = rows_y + (index - 1) * cell_h
            ctx:text(tostring(index), number_x, row_y, accent)
            local label = truncate(labels[index], description_columns)
            ctx:text(label, label_x, row_y, color)
        end

        local footer_width = utf8_count(footer) * cell_w
        local footer_x = x + math.floor((width - footer_width) * 0.5)
        ctx:text(footer, footer_x, y + height - pad_y - cell_h, muted)
    end

    overlay.add(draw)

    if config.keys[toggle_key] ~= nil then
        termica.log_warn("quick_actions: replacing existing binding for " ..
                         toggle_key)
    end
    config.keys[toggle_key] = function(window, _pane)
        state.visible = not state.visible
        window:request_redraw()
    end

    for index = 1, count do
        local chord = prefix .. tostring(index)
        if config.keys[chord] ~= nil then
            termica.log_warn("quick_actions: replacing existing binding for " ..
                             chord)
        end
        config.keys[chord] = function(window, pane)
            if not state.visible then
                return
            end
            run_action(index, window, pane)
        end
    end

    return {
        state = state,
        show = show,
        hide = hide,
        run = run_action,
    }
end

return M
