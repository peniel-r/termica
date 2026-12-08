-- termica - compose a color theme from `termica.color_presets` and a few
-- optional overrides. This is a config-time module, not a render hook.
--
--   local theme = require("modules.theme")
--   theme.apply(config, {
--     preset = "dark",          -- "dark" or "light"
--     cursor = "#ff7a2a",
--     opacity = 0.94,
--     font_size = 11.5,
--   })
--
-- `preset` may also be passed directly: `theme.apply(config, "light")`.

local termica = require("termica")

local M = {}

local function copy_palette(palette)
    local copy = {}
    if type(palette) == "table" then
        for index = 1, #palette do
            copy[index] = palette[index]
        end
    end
    return copy
end

function M.get(name)
    name = name or "dark"
    local preset = termica.color_presets and termica.color_presets[name]
    if not preset then
        termica.log_warn("theme: unknown preset '" .. tostring(name) ..
                         "', falling back to dark")
        preset = termica.color_presets and termica.color_presets.dark
    end
    return preset
end

function M.apply(config, opts)
    if type(opts) == "string" then
        opts = { preset = opts }
    end
    opts = opts or {}

    local preset = M.get(opts.preset)
    if not preset then
        termica.log_warn("theme: no color presets are available")
        return config
    end

    config.colors = config.colors or {}
    config.window = config.window or {}

    config.colors.scheme = preset.scheme or opts.preset or "dark"
    config.colors.palette = copy_palette(preset.palette)
    config.colors.foreground = opts.foreground or preset.foreground
    config.colors.background = opts.background or preset.background
    config.colors.cursor = opts.cursor or preset.cursor

    if preset.selection_foreground then
        config.colors.selection_foreground = opts.selection_foreground or
                                             preset.selection_foreground
    end
    if preset.selection_background then
        config.colors.selection_background = opts.selection_background or
                                             preset.selection_background
    end

    if opts.opacity then
        config.window.opacity = opts.opacity
    end
    if opts.font_size then
        config.font = config.font or {}
        config.font.size = opts.font_size
    end

    return config
end

return M
