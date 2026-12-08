-- Hybrid TOML + Lua custom status bar modules (`$custom.venv`, `$custom.node`, `$custom.agent`).
--
-- Demonstrates:
--   1. Loading a declarative TOML bar preset with `termica.load_toml(...)`
--      (automatically tracked by the live-reload file watcher).
--   2. Layering it non-destructively onto `config.statusbar` or `config.top_bar`
--      via `termica.statusbar.merge(...)` without overwriting `statusbar.toml`.
--   3. Backing `$custom.<name>` tokens with fast, event-driven (`on_change`) Lua
--      callbacks that inspect `pane:get_cwd()` and `pane:get_user_vars()`.

local termica = require("termica")

local M = {}

local function file_exists(path)
    local f = io.open(path, "rb")
    if f then
        f:close()
        return true
    end
    return false
end

local function read_first_line(path)
    local f = io.open(path, "r")
    if not f then
        return nil
    end
    local line = f:read("*l")
    f:close()
    if not line then
        return nil
    end
    return (line:gsub("^%s+", ""):gsub("%s+$", ""))
end

local function detect_venv(cwd)
    if cwd and cwd ~= "" then
        for _, dir in ipairs({ ".venv", "venv" }) do
            local cfg = cwd .. "/" .. dir .. "/pyvenv.cfg"
            if file_exists(cfg) then
                local f = io.open(cfg, "r")
                if f then
                    for line in f:lines() do
                        local ver = line:match("^version%s*=%s*(%d+%.%d+)")
                        if ver then
                            f:close()
                            return dir .. " (" .. ver .. ")"
                        end
                    end
                    f:close()
                end
                return dir
            end
        end
    end
    local env_venv = os.getenv("VIRTUAL_ENV") or os.getenv("CONDA_DEFAULT_ENV")
    if env_venv and env_venv ~= "" then
        return env_venv:gsub("\\", "/"):match("([^/]+)$") or env_venv
    end
    return nil
end

local function detect_node(cwd)
    if not cwd or cwd == "" then
        return nil
    end
    local nvm = read_first_line(cwd .. "/.nvmrc") or
                read_first_line(cwd .. "/.node-version")
    if nvm and nvm ~= "" then
        return nvm
    end
    if file_exists(cwd .. "/package.json") then
        return "pkg"
    end
    return nil
end

function M.setup(config, opts)
    opts = opts or {}
    local target = opts.bar == "top_bar" and "top_bar" or "statusbar"
    local preset_path = opts.preset or "bars/dev_context.toml"

    if opts.load_preset ~= false and type(termica.load_toml) == "function" then
        local ok, preset = pcall(termica.load_toml, preset_path)
        if ok and type(preset) == "table" then
            config[target] = termica.statusbar.merge(config[target] or {}, preset)
        end
    end

    if opts.inherit ~= nil then
        config[target] = config[target] or {}
        config[target].inherit = opts.inherit and true or false
    end

    termica.statusbar.register("venv", {
        symbol = " ",
        style = "fg:#a6e3a1 bold",
        interval_ms = 0,
        on_change = true,
        update = function(_window, pane)
            if not pane then
                return nil
            end
            return detect_venv(pane:get_cwd())
        end,
    })

    termica.statusbar.register("node", {
        symbol = " ",
        style = "fg:#94e2d5",
        interval_ms = 0,
        on_change = true,
        update = function(_window, pane)
            if not pane then
                return nil
            end
            return detect_node(pane:get_cwd())
        end,
    })

    termica.statusbar.register("agent", {
        symbol = "󰚩 ",
        style = "fg:#89b4fa bold",
        style_warning = "fg:#f9e2af bold",
        style_critical = "fg:#f38ba8 bold",
        interval_ms = 0,
        on_change = true,
        update = function(_window, pane)
            if not pane or type(pane.get_user_vars) ~= "function" then
                return nil
            end
            local vars = pane:get_user_vars()
            if type(vars) ~= "table" then
                return nil
            end
            local name = vars.AGENT_NAME or vars.agent_name or ""
            local state = vars.AGENT_STATE or vars.agent_state or ""
            if name == "" and state == "" then
                return nil
            end
            local sev = "ok"
            if state == "needs_input" or state == "approval" or state == "waiting" then
                sev = "warn"
            elseif state == "error" or state == "failed" then
                sev = "crit"
            end
            local label = name ~= "" and state ~= "" and (name .. ":" .. state)
                          or (name ~= "" and name or state)
            return {
                value = label,
                severity = sev,
            }
        end,
    })

    return M
end

return M
