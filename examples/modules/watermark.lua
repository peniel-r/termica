-- termica - draw a translucent SVG/PNG/BMP/JPEG watermark behind the UI.
--
-- Demonstrates `ctx:image()` and termica's cached image textures. Relative
-- paths resolve next to `termica.lua`, so the default expects a copy of
-- `examples/termica-banner.svg` in the config directory.
--
--   require("modules.watermark").setup({
--     path = "termica-banner.svg",
--     position = "bottom_right",
--     width = 240,
--     aspect = 4.5,
--     alpha = 0.18,
--   })

local overlay = require("modules.overlay")

local M = {}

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
    elseif position == "center" then
        x = ctx.grid_left + math.floor((ctx.grid_width - width) * 0.5)
        y = ctx.grid_top + math.floor((ctx.grid_height - height) * 0.5)
    else -- top_right
        x = ctx.grid_left + ctx.grid_width - width - margin
    end

    return x, y
end

function M.setup(opts)
    opts = opts or {}

    local path = opts.path or "termica-banner.svg"
    local position = opts.position or "bottom_right"
    local width = opts.width or 240
    local height = opts.height
    local aspect = opts.aspect or 4.5
    local alpha = math.max(0, math.min(1, opts.alpha or 0.18))
    local margin = opts.margin or 12

    if not height then
        height = width / aspect
    end

    local function draw(ctx)
        if not path or path == "" or width <= 0 or height <= 0 then
            return
        end

        local x, y = place(position, ctx, width, height, margin)
        ctx:image(path, x, y, width, height, alpha)
    end

    overlay.add(draw)
    return draw
end

return M
