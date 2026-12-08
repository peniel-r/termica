-- termica - a small live clock drawn over the terminal grid.
--
-- Demonstrates `render-overlay`, the DrawContext primitives
-- (`rounded_rect`, `text`), and animation via `ctx:request_redraw()`.
--
--   require("modules.hud_clock").setup({
--     position = "top_right",   -- top_left | top_right | bottom_left | bottom_right
--     show_date = true,
--     format = "%H:%M",
--   })

local overlay = require("modules.overlay")

local M = {}

local function utf8_count(text)
    if utf8 and utf8.len then
        local count = utf8.len(text)
        if count then
            return count
        end
    end
    return #text
end

local function place(position, ctx, width, height, margin)
    local x = ctx.grid_left + margin
    local y = ctx.grid_top + margin

    if position == "top_left" then
        -- default
    elseif position == "bottom_left" then
        y = ctx.grid_top + ctx.grid_height - height - margin
    elseif position == "bottom_right" then
        x = ctx.grid_left + ctx.grid_width - width - margin
        y = ctx.grid_top + ctx.grid_height - height - margin
    else -- top_right
        x = ctx.grid_left + ctx.grid_width - width - margin
    end

    -- Keep the badge inside the grid even when the window is very small.
    x = math.max(ctx.grid_left, x)
    y = math.max(ctx.grid_top, y)
    return x, y
end

function M.setup(opts)
    opts = opts or {}

    local position = opts.position or "top_right"
    local time_format = opts.format or "%H:%M"
    local date_format = opts.date_format or "%a %d %b"
    local show_date = opts.show_date ~= false
    local tick_ms = math.max(250, opts.tick_ms or 1000)

    local color = opts.color or "#cdd6f4"
    local date_color = opts.date_color or "#a6adc8"
    local background = opts.background or "#181825cc"
    local border = opts.border or "#313244"

    local function draw(ctx)
        local ok, now = pcall(os.date, time_format)
        if not ok or not now then
            now = tostring(os.time())
        end

        local date
        if show_date then
            local date_ok, formatted = pcall(os.date, date_format)
            if date_ok then
                date = formatted
            end
        end

        local cell_w = ctx.cell_width
        local cell_h = ctx.cell_height
        if cell_w <= 0 or cell_h <= 0 then
            return
        end

        local pad_x = opts.pad_x or math.max(4, math.floor(cell_w * 0.6))
        local pad_y = opts.pad_y or math.max(2, math.floor(cell_h * 0.2))
        local margin = opts.margin or math.max(4, math.floor(cell_w * 0.5))

        local columns = utf8_count(now)
        if date then
            columns = math.max(columns, utf8_count(date))
        end

        local width = columns * cell_w + pad_x * 2
        local height = (date and 2 or 1) * cell_h + pad_y * 2
        local x, y = place(position, ctx, width, height, margin)
        local radius = opts.radius or math.min(8, height * 0.5)

        if background then
            ctx:rounded_rect(x, y, width, height, radius, background, border)
        end
        ctx:text(now, x + pad_x, y + pad_y, color, { bold = true })
        if date then
            ctx:text(date, x + pad_x, y + pad_y + cell_h, date_color)
        end

        -- Wake the retained overlay up on the next clock tick.
        ctx:request_redraw(tick_ms - (ctx.time_ms % tick_ms))
    end

    overlay.add(draw)
    return draw
end

return M
