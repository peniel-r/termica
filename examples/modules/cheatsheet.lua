-- termica - a keyboard-shortcut overlay toggled from a Lua key binding.
--
-- Demonstrates persistent Lua state, `config.keys` callbacks, a WindowProxy
-- (`window:request_redraw()`), and a multi-colour DrawContext panel.
--
--   require("modules.cheatsheet").setup(config, {
--     key = "F1",
--     rows = {
--       { "Ctrl+Shift+C", "Copy" },
--       { "Ctrl+Shift+V", "Paste" },
--     },
--   })

local termica = require("termica")
local overlay = require("modules.overlay")

local M = {}

local DEFAULT_ROWS = {
    { "Ctrl+Shift+C / V", "Copy / paste" },
    { "Ctrl+Shift+T / W", "New / close tab" },
    { "Ctrl+Tab", "Next tab" },
    { "Ctrl+Shift+F", "Search scrollback" },
    { "Ctrl+=", "Font zoom in" },
    { "Ctrl+-", "Font zoom out" },
    { "Ctrl+0", "Reset font size" },
    { "Ctrl+Shift+B", "Cycle backdrop" },
    { "Ctrl+Shift+H", "Toggle tab bar" },
    { "Ctrl+Shift+Q", "Quit" },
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

local function row_text(row)
    if type(row) == "table" then
        local key = tostring(row[1] or "")
        local description = tostring(row[2] or "")
        return key, description
    end
    return "", tostring(row)
end

function M.setup(config, opts)
    opts = opts or {}

    local toggle_key = opts.key or "F1"
    local title = opts.title or "termica shortcuts"
    local rows = opts.rows or DEFAULT_ROWS
    local footer = opts.footer or (toggle_key .. " to close")

    local color = opts.color or "#cdd6f4"
    local muted = opts.muted or "#a6adc8"
    local accent = opts.accent or "#89b4fa"
    local background = opts.background or "#11111bdd"
    local border = opts.border or "#45475a"
    local shadow = opts.shadow or "#00000066"
    local dim = opts.dim or "#00000066"

    local visible = false

    local function draw(ctx)
        if not visible then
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
        local max_rows = math.max(
            1,
            math.floor((ctx.grid_height - margin * 2 - pad_y * 2 - 3 * cell_h) / cell_h)
        )

        local shown = {}
        local key_columns = 0
        for index = 1, math.min(#rows, max_rows) do
            local key, description = row_text(rows[index])
            key = truncate(key, math.max(1, math.floor(max_columns * 0.4)))
            description = truncate(description, max_columns)
            key_columns = math.max(key_columns, utf8_count(key))
            shown[#shown + 1] = { key = key, description = description }
        end

        local shown_title = truncate(title, max_columns)
        local shown_footer = truncate(footer, max_columns)
        local columns = math.max(utf8_count(shown_title), utf8_count(shown_footer))
        columns = math.max(columns, key_columns + 2 + 8)
        for index = 1, #shown do
            columns = math.max(columns, key_columns + 2 +
                               utf8_count(shown[index].description))
        end
        columns = math.min(columns, max_columns)

        local description_columns = math.max(1, columns - key_columns - 2)
        for index = 1, #shown do
            shown[index].description =
                truncate(shown[index].description, description_columns)
        end

        local width = columns * cell_w + pad_x * 2
        local height = (#shown + 3) * cell_h + pad_y * 2
        if width > ctx.grid_width - margin * 2 or
           height > ctx.grid_height - margin * 2 then
            return
        end
        local x = ctx.grid_left + math.floor((ctx.grid_width - width) * 0.5)
        local y = ctx.grid_top + math.floor((ctx.grid_height - height) * 0.5)
        local radius = opts.radius or math.min(10, cell_h * 0.7)

        -- Dim the terminal so the panel reads as modal without hiding context.
        ctx:fill_rect(ctx.grid_left, ctx.grid_top,
                      ctx.grid_width, ctx.grid_height, dim)
        ctx:rounded_rect(x + 4, y + 6, width, height, radius, shadow)
        ctx:rounded_rect(x, y, width, height, radius, background, border)

        local title_width = utf8_count(shown_title) * cell_w
        local title_x = x + math.floor((width - title_width) * 0.5)
        ctx:text(shown_title, title_x, y + pad_y, accent, { bold = true })

        local rows_y = y + pad_y + 2 * cell_h
        local key_x = x + pad_x
        local description_x = key_x + (key_columns + 2) * cell_w
        for index = 1, #shown do
            local row = shown[index]
            local row_y = rows_y + (index - 1) * cell_h
            ctx:text(row.key, key_x, row_y, accent)
            ctx:text(row.description, description_x, row_y, color)
        end

        local footer_width = utf8_count(shown_footer) * cell_w
        local footer_x = x + math.floor((width - footer_width) * 0.5)
        ctx:text(shown_footer, footer_x,
                 y + height - pad_y - cell_h, muted)
    end

    overlay.add(draw)

    config.keys = config.keys or {}
    if config.keys[toggle_key] ~= nil then
        termica.log_warn("cheatsheet: replacing existing binding for " ..
                         toggle_key)
    end
    config.keys[toggle_key] = function(window, _pane)
        visible = not visible
        window:request_redraw()
    end

    return draw
end

return M
