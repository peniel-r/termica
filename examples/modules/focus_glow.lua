-- termica - a pulsing border around the grid while the window is unfocused.
--
-- Demonstrates `ctx.focused`, alpha colours, and a timed animation driven by
-- `ctx:request_redraw()`. Nothing is drawn while the window has focus.
--
--   require("modules.focus_glow").setup({
--     color = "#7aa2f7",
--     alpha = 0.55,
--     dim = 0.05,       -- 0 disables the translucent dimming layer
--   })

local overlay = require("modules.overlay")

local M = {}

local function with_alpha(color, alpha)
    if type(color) == "table" then
        return {
            color[1] or 122,
            color[2] or 162,
            color[3] or 247,
            alpha,
        }
    end

    local hex = tostring(color)
    if hex:sub(1, 1) ~= "#" then
        hex = "#7aa2f7"
    end
    if #hex == 9 then
        return hex:sub(1, 7) .. string.format("%02X", alpha)
    end
    if #hex == 7 then
        return hex .. string.format("%02X", alpha)
    end
    return hex
end

function M.setup(opts)
    opts = opts or {}

    local color = opts.color or "#7aa2f7"
    local alpha = math.max(0, math.min(1, opts.alpha or 0.55))
    local dim = math.max(0, math.min(1, opts.dim or 0.0))
    local thickness = math.max(1, opts.thickness or 2)
    local speed = opts.speed or 1.6
    local interval = math.max(16, opts.interval_ms or 50)

    local function draw(ctx)
        if ctx.focused or ctx.grid_width <= 0 or ctx.grid_height <= 0 then
            return
        end

        if dim > 0 then
            ctx:fill_rect(ctx.grid_left, ctx.grid_top,
                          ctx.grid_width, ctx.grid_height,
                          { 0, 0, 0, math.floor(dim * 255) })
        end

        local pulse = 0.5 + 0.5 * math.sin(ctx.time_ms / 1000 * speed)
        local a = math.floor(alpha * (0.55 + 0.45 * pulse) * 255)
        ctx:stroke_rect(ctx.grid_left, ctx.grid_top,
                        ctx.grid_width, ctx.grid_height,
                        with_alpha(color, a), thickness)
        ctx:request_redraw(interval)
    end

    overlay.add(draw)
    return draw
end

return M
