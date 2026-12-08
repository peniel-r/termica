-- termica - a focus/break timer drawn as an overlay badge.
--
-- Demonstrates persistent Lua state, `ctx:request_redraw()` for a countdown,
-- a `config.keys` callback, and `termica.toast` notifications.
--
--   require("modules.pomodoro").setup(config, {
--     key = "F6",
--     work_minutes = 25,
--     break_minutes = 5,
--   })
--
-- The same key starts, pauses, and resumes. A completed focus phase starts the
-- break phase automatically; completing the break returns to idle.

local termica = require("termica")
local overlay = require("modules.overlay")

local M = {}

local function format_time(seconds)
    seconds = math.max(0, math.floor(seconds + 0.5))
    return string.format("%02d:%02d", math.floor(seconds / 60), seconds % 60)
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

    x = math.max(ctx.grid_left, x)
    y = math.max(ctx.grid_top, y)
    return x, y
end

function M.setup(config, opts)
    opts = opts or {}

    local toggle_key = opts.key or "F6"
    local reset_key = opts.reset_key
    local work_seconds = math.max(1, math.floor((opts.work_minutes or 25) * 60))
    local break_seconds = math.max(0, math.floor((opts.break_minutes or 5) * 60))
    local position = opts.position or "top_left"
    local now = opts.now or os.time
    local notify = opts.notify or function(level, message)
        termica.toast(level, message)
    end

    local color = opts.color or "#f9e2af"
    local break_color = opts.break_color or "#a6e3a1"
    local paused_color = opts.paused_color or "#a6adc8"
    local time_color = opts.time_color or "#cdd6f4"
    local background = opts.background or "#181825dd"
    local border = opts.border or "#313244"
    local track = opts.track or "#313244"
    local tick_ms = math.max(250, opts.tick_ms or 500)

    local state = {
        phase = "idle",   -- idle | work | break
        total = 0,
        remaining = 0,
        ends_at = 0,
        paused = false,
    }

    local function start_phase(phase, seconds)
        state.phase = phase
        state.total = seconds
        state.remaining = seconds
        state.ends_at = now() + seconds
        state.paused = false
    end

    local function finish_phase()
        if state.phase == "work" then
            if break_seconds > 0 then
                start_phase("break", break_seconds)
                notify("info", "Focus complete - break started")
            else
                state.phase = "idle"
                state.total = 0
                state.remaining = 0
                state.ends_at = 0
                notify("info", "Focus complete")
            end
        elseif state.phase == "break" then
            state.phase = "idle"
            state.total = 0
            state.remaining = 0
            state.ends_at = 0
            notify("info", "Break complete - ready for focus")
        end
    end

    local function tick()
        if state.phase == "idle" or state.paused then
            return
        end

        state.remaining = math.max(0, state.ends_at - now())
        if state.remaining <= 0 then
            finish_phase()
        end
    end

    local function toggle()
        tick()

        if state.phase == "idle" then
            start_phase("work", work_seconds)
            notify("info", "Focus timer started")
        elseif state.paused then
            state.ends_at = now() + state.remaining
            state.paused = false
            notify("info", "Focus timer resumed")
        else
            state.remaining = math.max(0, state.ends_at - now())
            state.paused = true
            notify("info", "Focus timer paused")
        end
    end

    local function reset()
        state.phase = "idle"
        state.total = 0
        state.remaining = 0
        state.ends_at = 0
        state.paused = false
    end

    local function draw(ctx)
        tick()
        if state.phase == "idle" then
            return
        end

        local cell_w = ctx.cell_width
        local cell_h = ctx.cell_height
        if cell_w <= 0 or cell_h <= 0 then
            return
        end

        local label
        local accent
        if state.paused then
            label = "PAUSED"
            accent = paused_color
        elseif state.phase == "work" then
            label = "FOCUS"
            accent = color
        else
            label = "BREAK"
            accent = break_color
        end

        local clock = format_time(state.remaining)
        local pad_x = opts.pad_x or math.max(4, math.floor(cell_w * 0.7))
        local pad_y = opts.pad_y or math.max(3, math.floor(cell_h * 0.3))
        local margin = opts.margin or math.max(4, math.floor(cell_w * 0.5))
        local columns = 13
        local width = columns * cell_w + pad_x * 2
        local height = 2 * cell_h + pad_y * 2 + 4
        local x, y = place(position, ctx, width, height, margin)
        local radius = opts.radius or math.min(8, height * 0.5)

        ctx:rounded_rect(x, y, width, height, radius, background, border)
        ctx:text(label, x + pad_x, y + pad_y, accent, { bold = true })
        local clock_x = x + width - pad_x - 5 * cell_w
        ctx:text(clock, clock_x, y + pad_y, time_color, { bold = true })

        local bar_x = x + pad_x
        local bar_y = y + height - pad_y - 3
        local bar_w = width - pad_x * 2
        local progress = 0
        if state.total > 0 then
            progress = (state.total - state.remaining) / state.total
            progress = math.max(0, math.min(1, progress))
        end
        ctx:fill_rect(bar_x, bar_y, bar_w, 3, track)
        if progress > 0 then
            ctx:fill_rect(bar_x, bar_y, bar_w * progress, 3, accent)
        end

        if not state.paused then
            ctx:request_redraw(tick_ms)
        end
    end

    overlay.add(draw)
    config.keys = config.keys or {}

    if config.keys[toggle_key] ~= nil then
        termica.log_warn("pomodoro: replacing existing binding for " .. toggle_key)
    end
    config.keys[toggle_key] = function(window, _pane)
        toggle()
        window:request_redraw()
    end

    if reset_key then
        if config.keys[reset_key] ~= nil then
            termica.log_warn("pomodoro: replacing existing binding for " .. reset_key)
        end
        config.keys[reset_key] = function(window, _pane)
            reset()
            window:request_redraw()
        end
    end

    return {
        state = state,
        toggle = toggle,
        reset = reset,
        tick = tick,
    }
end

return M
