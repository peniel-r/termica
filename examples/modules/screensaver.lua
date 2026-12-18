-- termica - configurable Matrix-style screensaver overlay.
--
-- Activate after no keyboard or mouse input and no active-grid VT output:
--
--   require("modules.screensaver").setup({
--     timeout_seconds = 300,
--     interval_ms = 60,
--     char_set = "01アイウエオカキクケコ",
--     background = "#00140dcc",
--     trail = "#00c853",
--     head = "#d8ffb5",
--     seed = 1,
--   })

local overlay = require("modules.overlay")

local M = {}

local function clamp_number(value, fallback, low, high)
    local n = tonumber(value)
    if not n or n ~= n then
        n = fallback
    end
    if n < low then
        return low
    elseif n > high then
        return high
    end
    return n
end

local function with_alpha(color, alpha)
    local hex = tostring(color or "")
    if hex:sub(1, 1) ~= "#" then
        hex = "#00c853"
    end
    if #hex == 9 then
        return hex
    end
    if #hex == 7 then
        return hex .. string.format("%02X", alpha)
    end
    return "#00c853" .. string.format("%02X", alpha)
end

local function noise(column, row, seed)
    local value = (column + 1) * 73856093 +
                  (row + 1) * 19349663 +
                  math.floor(seed) * 83492791
    value = value % 2147483647
    return (value % 100000) / 100000
end

function M.setup(opts)
    opts = opts or {}

    local timeout_ms = opts.timeout_ms
    if timeout_ms == nil then
        timeout_ms = (opts.timeout_seconds or 300) * 1000
    end
    timeout_ms = math.floor(clamp_number(timeout_ms, 300000, 16, 86400000))

    local interval_ms = math.floor(clamp_number(opts.interval_ms or 60,
                                                60, 16, 1000))
    local char_set_text = tostring(opts.char_set or
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789@#$%&*+-/\\[]{}<>|~^;:,.'")
    local char_set = {}
    for _, codepoint in utf8.codes(char_set_text) do
        char_set[#char_set + 1] = utf8.char(codepoint)
    end
    if #char_set == 0 then
        char_set = { "1", "0" }
    end
    local background = opts.background or "#00140dcc"
    local trail = opts.trail or "#00c853"
    local head = opts.head or "#d8ffb5"
    local seed = clamp_number(opts.seed or 1, 1, 0, 1000000)
    local active_started_ms = nil

    local function draw(ctx)
        if ctx.grid_width <= 0 or ctx.grid_height <= 0
                or ctx.cell_width <= 0 or ctx.cell_height <= 0 then
            return
        end

        local idle_ms = tonumber(ctx.idle_ms) or 0
        if idle_ms < timeout_ms then
            active_started_ms = nil
            local remaining = timeout_ms - idle_ms
            ctx:request_redraw(math.min(interval_ms,
                                        math.max(16, remaining)))
            return
        end

        local now_ms = tonumber(ctx.time_ms) or 0
        if active_started_ms == nil then
            active_started_ms = now_ms
        end

        ctx:fill_rect(ctx.grid_left, ctx.grid_top,
                      ctx.grid_width, ctx.grid_height, background)

        local columns = math.floor(ctx.grid_width / ctx.cell_width)
        if columns > 180 then
            columns = 180
        end
        local rows = math.max(1, math.floor(ctx.grid_height / ctx.cell_height))

        local elapsed_ms = math.max(0, now_ms - active_started_ms)
        local frame = math.floor(now_ms / 180)
        local streams = {}

        -- Each stream owns a column and moves independently from the top.
        -- elapsed_ms prevents all trails from being at a random height when
        -- the screensaver first activates.
        for column = 0, columns - 1 do
            local birth_ms = column % 7 == 0
                and 0
                or math.floor(noise(column, 13, seed) * 2200)
            local age_ms = elapsed_ms - birth_ms
            if age_ms >= 0 then
                local speed = 75 + math.floor(noise(column, 2, seed) * 155)
                local trail_rows = 5 + math.floor(noise(column, 7, seed) * 13)
                local cycle_rows = rows + trail_rows + 8
                local distance = math.floor(age_ms / speed)
                local head_row = distance % (cycle_rows)

                if head_row < rows then
                    streams[column] = {
                        head = head_row,
                        trail = trail_rows,
                    }
                end
            end
        end

        -- Batch the trail characters into one text command per row.
        for row = 0, rows - 1 do
            local line = {}
            local heads = {}
            for column = 0, columns - 1 do
                local stream = streams[column]
                if stream then
                    local top_row = stream.head - stream.trail
                    if row >= top_row and row <= stream.head then
                        local char_index = 1 + math.floor(
                            noise(column + frame, row * 7 + frame * 11, seed) *
                            #char_set)
                        if char_index > #char_set then
                            char_index = #char_set
                        end
                        line[#line + 1] = char_set[char_index]
                        if row == stream.head then
                            heads[#heads + 1] = {
                                column = column,
                                char_index = char_index,
                            }
                        end
                    else
                        line[#line + 1] = " "
                    end
                else
                    line[#line + 1] = " "
                end
            end

            ctx:text(table.concat(line), ctx.grid_left,
                     ctx.grid_top + row * ctx.cell_height,
                     with_alpha(trail, 210), { bold = false })

            for _, bright_head in ipairs(heads) do
                ctx:text(char_set[bright_head.char_index],
                         ctx.grid_left + bright_head.column * ctx.cell_width,
                         ctx.grid_top + row * ctx.cell_height,
                         with_alpha(head, 255), { bold = true })
            end
        end

        ctx:request_redraw(interval_ms)
    end

    overlay.add(draw)
    M.draw = draw
    M.timeout_ms = timeout_ms
    M.interval_ms = interval_ms
    return draw
end

return M
