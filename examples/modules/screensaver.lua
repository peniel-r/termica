-- termica - cmatrix-style Matrix rain screensaver overlay.
--
-- Replicates the column state machine of https://github.com/abishekvashok/cmatrix:
--   * Each column owns independent falling streams (with spaces between them).
--   * Streams start at row 0 with a random target length and random speed.
--   * When a head reaches the bottom edge, it exits off-screen while the tail
--     continues dropping row by row until the entire segment has disappeared.
--   * Multiple segments can occupy the same column simultaneously.
--
-- Triggered by keyboard/mouse inactivity (ctx.input_idle_ms, falling back to
-- ctx.idle_ms) so background VT output or prompt updates do not suppress it.
--
-- Usage in termica.lua (every option is optional; these are the defaults):
--   require("modules.screensaver").setup({
--     timeout_seconds = 300,
--     interval_ms = 60,          -- time between frames
--     spacing = 2,               -- columns per stream, 1 (dense) to 4
--     char_set = "01",           -- default: ASCII letters, digits, symbols
--     background = "#000c08ff",
--     trail = "#00c853",
--     head = "#e8ffe8",
--     seed = 1,                  -- default: different on every run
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

function M.setup(opts)
    opts = opts or {}

    local timeout_ms = opts.timeout_ms
    if timeout_ms == nil then
        timeout_ms = (opts.timeout_seconds or 300) * 1000
    end
    timeout_ms = math.floor(clamp_number(timeout_ms, 300000, 16, 86400000))

    local interval_ms = math.floor(clamp_number(opts.interval_ms or 60,
                                                60, 16, 1000))
    local spacing = math.floor(clamp_number(opts.spacing or 2, 2, 1, 4))
    local char_set_text = tostring(opts.char_set or
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789@#$%&*+-/\\[]{}<>|~^;:,.'")
    local char_set = {}
    for _, codepoint in utf8.codes(char_set_text) do
        char_set[#char_set + 1] = utf8.char(codepoint)
    end
    if #char_set == 0 then
        char_set = { "1", "0" }
    end
    local char_count = #char_set

    local background = opts.background or "#000c08ff"
    local trail_color = with_alpha(opts.trail or "#00c853", 220)
    local head_color = with_alpha(opts.head or "#e8ffe8", 255)
    local trail_opts = { bold = false }
    local head_opts = { bold = true }

    if opts.seed ~= nil then
        math.randomseed(math.floor(clamp_number(opts.seed, 1, 0, 1000000)))
    end

    local function rand_char()
        return char_set[math.random(char_count)]
    end

    -- cmatrix state. Only the ends of a stream change in a frame, so streams
    -- are kept as top/bottom rows and only rows that changed are rebuilt:
    -- visiting every cell would exceed the 4 ms hook budget in big windows.
    local cur_cols = 0
    local cur_rows = 0
    local active = false
    local count = 0

    -- Per-column arrays (1..cur_cols, active on step = spacing).
    local col_length = {}
    local col_spaces = {}
    local col_updates = {}
    local streams = {}     -- column -> { { top, bottom, head }, ... }, lowest first

    -- Per-row arrays.
    local cells = {}       -- row -> characters by column
    local filled = {}      -- row -> number of characters that are not blank
    local lines = {}       -- row -> cells as a string, or false when changed
    local row_heads = {}   -- row -> columns with a bright head in this frame

    local function random_length(rows)
        local lo = math.min(3, rows)
        local hi = math.max(lo, rows - 3)
        return math.random(lo, hi)
    end

    local function reset_grid(cols, rows)
        cur_cols = cols
        cur_rows = rows
        count = 0
        for r = 1, rows do
            local row = {}
            for c = 1, cols do
                row[c] = " "
            end
            cells[r], filled[r], lines[r], row_heads[r] = row, 0, false, {}
        end
        for c = 1, cols, spacing do
            col_length[c] = random_length(rows)
            col_spaces[c] = math.random(1, rows)
            col_updates[c] = math.random(1, 3)
            streams[c] = {}
        end
    end

    local function set_cell(r, c, char)
        cells[r][c] = char
        filled[r] = filled[r] + (char == " " and -1 or 1)
        lines[r] = false
    end

    local function step_column(c)
        local rows = cur_rows
        local column = streams[c]
        local moving = #column

        -- Wait out the blank gap at the top before spawning a new stream.
        -- New streams can begin while earlier ones are still on their way
        -- down. A new stream starts to move in the next step.
        if moving == 0 or column[moving].top > 1 then
            if col_spaces[c] > 1 then
                col_spaces[c] = col_spaces[c] - 1
            else
                set_cell(1, c, rand_char())
                col_length[c] = random_length(rows)
                col_spaces[c] = math.random(1, rows)
                column[moving + 1] = { top = 1, bottom = 1, head = true }
            end
        end

        for i = moving, 1, -1 do
            local s = column[i]
            -- A stream still growing out of row 1 keeps its tail until it has
            -- its target length; any other tail falls row by row.
            local erase_tail = s.top > 1 or s.bottom == rows or
                               s.bottom - s.top + 1 >= col_length[c]

            if s.bottom < rows then
                s.bottom = s.bottom + 1
                set_cell(s.bottom, c, rand_char())
            else
                -- The head left the screen; the tail keeps dropping.
                s.head = false
            end
            if erase_tail then
                set_cell(s.top, c, " ")
                s.top = s.top + 1
            end
        end
        if column[1] and column[1].top > column[1].bottom then
            table.remove(column, 1)
        end
    end

    local function step_all()
        count = (count % 4) + 1
        for c = 1, cur_cols, spacing do
            if col_updates[c] <= count then
                step_column(c)
            end
        end
    end

    local function draw(ctx)
        -- Always keep the redraw timer armed first so transient 0-size frames
        -- (during tab switches or focus transitions) never stall the loop.
        local idle_ms = tonumber(ctx.input_idle_ms) or tonumber(ctx.idle_ms) or 0
        if idle_ms < timeout_ms then
            active = false
            local remaining = timeout_ms - idle_ms
            ctx:request_redraw(math.min(interval_ms,
                                        math.max(16, remaining)))
            return
        end

        ctx:request_redraw(interval_ms)

        local gw = ctx.grid_width or 0
        local gh = ctx.grid_height or 0
        local cw = ctx.cell_width or 0
        local ch = ctx.cell_height or 0
        if gw <= 0 or gh <= 0 or cw <= 0 or ch <= 0 then
            return
        end

        local cols = math.floor(gw / cw)
        if cols > 180 then
            cols = 180
        elseif cols < 1 then
            cols = 1
        end
        local rows = math.floor(gh / ch)
        if rows > 80 then
            rows = 80
        elseif rows < 1 then
            rows = 1
        end

        if not active or cols ~= cur_cols or rows ~= cur_rows then
            reset_grid(cols, rows)
            active = true
        end

        step_all()

        local grid_left = ctx.grid_left
        local grid_top = ctx.grid_top
        ctx:fill_rect(grid_left, grid_top, gw, gh, background)

        for c = 1, cols, spacing do
            for _, s in ipairs(streams[c]) do
                if s.head then
                    local heads = row_heads[s.bottom]
                    heads[#heads + 1] = c
                end
            end
        end

        -- Render one batched text command per non-empty row, plus bright heads.
        for r = 1, rows do
            if filled[r] > 0 then
                local y = grid_top + (r - 1) * ch
                local row, heads = cells[r], row_heads[r]
                lines[r] = lines[r] or table.concat(row, "", 1, cols)
                ctx:text(lines[r], grid_left, y, trail_color, trail_opts)
                for h = 1, #heads do
                    ctx:text(row[heads[h]], grid_left + (heads[h] - 1) * cw, y,
                             head_color, head_opts)
                    heads[h] = nil
                end
            end
        end
    end

    overlay.add(draw)
    M.draw = draw
    M.timeout_ms = timeout_ms
    M.interval_ms = interval_ms
    return draw
end

return M
