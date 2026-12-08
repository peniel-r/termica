-- termica - two small key-bound helpers that exercise the Pane/Window proxies.
--
--   F2  shows a toast with the pane cwd, grid size, tab position, and whether a
--       command is running (`pane:get_cwd`, `get_dimensions`, `get_title`,
--       `is_command_running`, `window:get_dimensions`, `window:toast`).
--   F4  inserts a timestamp at the prompt with `pane:send_text`, unless a
--       command is already running.
--
--   require("modules.key_tools").setup(config, {
--     info_key = "F2",
--     time_key = "F4",
--   })

local termica = require("termica")

local M = {}

function M.setup(config, opts)
    opts = opts or {}

    local info_key = opts.info_key or "F2"
    local time_key = opts.time_key or "F4"
    local time_format = opts.time_format or "%Y-%m-%d %H:%M:%S"

    config.keys = config.keys or {}

    if config.keys[info_key] ~= nil then
        termica.log_warn("key_tools: replacing existing binding for " .. info_key)
    end
    config.keys[info_key] = function(window, pane)
        local window_dims = window:get_dimensions()
        local pane_dims = pane:get_dimensions()
        local title = pane:get_title()
        if title == "" then
            title = "(untitled)"
        end

        window:toast("info", string.format(
            "%s | %s | %dx%d | tab %d/%d | running=%s",
            pane:get_cwd(), title, pane_dims.columns, pane_dims.rows,
            window_dims.active_tab, window_dims.tab_count,
            tostring(pane:is_command_running())
        ))
    end

    if config.keys[time_key] ~= nil then
        termica.log_warn("key_tools: replacing existing binding for " .. time_key)
    end
    config.keys[time_key] = function(window, pane)
        if pane:is_command_running() then
            window:toast("warning", "Timestamp insert is only available at the prompt")
            return
        end
        pane:send_text(os.date(time_format))
    end

    return M
end

return M
