-- termica - compose several `render-overlay` callbacks behind termica's
-- single overlay hook. Load this module once; other modules add layers to it.
--
--   local overlay = require("modules.overlay")
--   overlay.add(function(ctx) ... end)
--
-- A layer that raises an error is removed and logged instead of taking the
-- whole overlay hook down with it.

local termica = require("termica")

local M = { layers = {} }

local function render(ctx)
    local index = 1
    while index <= #M.layers do
        local ok, err = pcall(M.layers[index], ctx)
        if ok then
            index = index + 1
        else
            table.remove(M.layers, index)
            termica.log_error("overlay layer failed and was removed: " ..
                              tostring(err))
        end
    end
end

-- Register a draw callback. The callback receives the same retained
-- DrawContext as a normal `render-overlay` hook.
function M.add(layer)
    if type(layer) ~= "function" then
        error("overlay.add expects a function", 2)
    end
    M.layers[#M.layers + 1] = layer
    return layer
end

-- Remove every layer without unregistering the dispatcher.
function M.clear()
    M.layers = {}
end

termica.on("render-overlay", render)
M.render = render

return M
