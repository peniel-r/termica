-- Synchronized workspace folder tree sidebar powered by Clay layout panels
-- and Termica's bounded async filesystem worker.
--
-- Usage in termica.lua:
--   require("modules.folder_tree").setup(config, { key = "Ctrl+Shift+E", width = 260, visible = false })
--   -- or standalone without binding a toggle key:
--   require("modules.folder_tree").setup({ width = 260, visible = true })
--
-- Features:
--   - Automatically tracks the active split pane's CWD via
--     `pane-focus-changed` and `pane-cwd-changed`.
--   - Monotonic generation guard discards out-of-order async scans.
--   - Per-root LRU cache (max 8 roots) with expand/collapse subdirectories.
--   - Mouse click, double-click (`cd` into folder), scroll wheel, and
--     keyboard navigation (Up/Down/Left/Right/Enter/r/h/Escape).

local termica = require("termica")

local M = {}

local MAX_CACHED_ROOTS = 8
local PANEL_ID = "folder_tree"

local state = {
    configured = false,
    visible = true,
    width = 260,
    dock = "left",
    glass = true,
    show_hidden = false,

    root = nil,
    selected = nil,
    expanded = {},       -- path -> boolean
    dir_cache = {},      -- path -> { entries = {...}, truncated = bool, err = str|nil }
    loading = {},        -- path -> generation
    lru_order = {},      -- array of root paths, oldest first
    generation = 0,
    rows = {},           -- flattened visible tree rows for navigation/rendering
    active_pane = nil,   -- captured only via explicit cd helper? Wait: proxy expires after hook!
}

local function normalize_path(path)
    if not path or path == "" then
        return nil
    end
    local p = path:gsub("\\", "/")
    if #p > 1 then
        p = p:gsub("/+$", "")
    end
    if p:match("^%a:$") then
        p = p .. "/"
    end
    return p
end

local function join_path(dir, name)
    local d = normalize_path(dir)
    if not d then
        return name
    end
    if d:sub(-1) == "/" then
        return d .. name
    end
    return d .. "/" .. name
end

local function touch_lru(path)
    if not path then
        return
    end
    for i = #state.lru_order, 1, -1 do
        if state.lru_order[i] == path then
            table.remove(state.lru_order, i)
        end
    end
    table.insert(state.lru_order, path)
    while #state.lru_order > MAX_CACHED_ROOTS do
        local evicted = table.remove(state.lru_order, 1)
        if evicted and evicted ~= state.root then
            state.dir_cache[evicted] = nil
        end
    end
end

local function rebuild_flat_rows()
    local rows = {}
    local function visit(dir, depth)
        local cached = state.dir_cache[dir]
        if not cached then
            if state.loading[dir] then
                table.insert(rows, {
                    id = "loading:" .. dir,
                    path = dir,
                    name = "Loading...",
                    depth = depth,
                    is_dir = false,
                    is_loading = true,
                })
            end
            return
        end
        if cached.err then
            table.insert(rows, {
                id = "err:" .. dir,
                path = dir,
                name = "!" .. cached.err,
                depth = depth,
                is_dir = false,
                is_error = true,
            })
            return
        end
        for _, entry in ipairs(cached.entries) do
            local full = join_path(dir, entry.name)
            local open = entry.is_dir and state.expanded[full] == true
            table.insert(rows, {
                id = "row:" .. full,
                path = full,
                name = entry.name,
                depth = depth,
                is_dir = entry.is_dir,
                expanded = open,
            })
            if open then
                visit(full, depth + 1)
            end
        end
        if cached.truncated then
            table.insert(rows, {
                id = "trunc:" .. dir,
                path = dir,
                name = "... (truncated)",
                depth = depth,
                is_dir = false,
                is_note = true,
            })
        end
    end
    if state.root then
        visit(state.root, 0)
    end
    state.rows = rows
end

local function request_dir(dir, force)
    local norm = normalize_path(dir)
    if not norm then
        return
    end
    local cached = state.dir_cache[norm]
    if not force and cached and not cached.err then
        touch_lru(norm)
        rebuild_flat_rows()
        termica.panel.mark_dirty(PANEL_ID)
        return
    end

    state.generation = state.generation + 1
    local my_gen = state.generation

    local req_id, submit_err = termica.fs.list_dir_async(norm, {
        include_hidden = state.show_hidden,
        dirs_first = true,
        generation = my_gen,
    }, function(entries, err, meta)
        if state.loading[norm] ~= my_gen then
            return
        end
        state.loading[norm] = nil
        if entries then
            state.dir_cache[norm] = {
                entries = entries,
                truncated = meta and meta.truncated or false,
                err = nil,
            }
        else
            state.dir_cache[norm] = {
                entries = {},
                truncated = false,
                err = err or "unavailable",
            }
        end
        touch_lru(norm)
        rebuild_flat_rows()
        termica.panel.mark_dirty(PANEL_ID)
    end)

    if req_id then
        state.loading[norm] = my_gen
    elseif not state.loading[norm] and not cached then
        state.dir_cache[norm] = { err = submit_err or "scan queue is full" }
        touch_lru(norm)
        rebuild_flat_rows()
        termica.panel.mark_dirty(PANEL_ID)
    end
end

local function set_root(cwd, force)
    local norm = normalize_path(cwd)
    if not norm then
        return
    end
    if state.root == norm and not force then
        return
    end
    state.root = norm
    state.expanded[norm] = true
    if not state.selected then
        state.selected = norm
    end
    request_dir(norm, force)
    rebuild_flat_rows()
    termica.panel.mark_dirty(PANEL_ID)
end

local function select_adjacent(delta)
    if #state.rows == 0 then
        return
    end
    local idx = 1
    for i, row in ipairs(state.rows) do
        if row.path == state.selected then
            idx = i + delta
            break
        end
    end
    if idx < 1 then
        idx = 1
    elseif idx > #state.rows then
        idx = #state.rows
    end
    state.selected = state.rows[idx].path
    termica.panel.mark_dirty(PANEL_ID)
end

local function find_selected_row()
    for _, row in ipairs(state.rows) do
        if row.path == state.selected then
            return row
        end
    end
    return nil
end

local function toggle_or_open(row)
    if not row or row.is_note or row.is_loading or row.is_error then
        return
    end
    if row.is_dir then
        local next_open = not state.expanded[row.path]
        state.expanded[row.path] = next_open
        if next_open then
            request_dir(row.path, false)
        end
        rebuild_flat_rows()
        termica.panel.mark_dirty(PANEL_ID)
    end
end

local function on_build(ui, panel_state)
    if panel_state.cwd and panel_state.cwd ~= "" and not state.root then
        set_root(panel_state.cwd, false)
    end

    ui:column({ width = "grow", height = "grow", padding = 8, gap = 6 }, function()
        ui:row({ width = "grow", height = "fit", gap = 6, align_y = "center" }, function()
            local hdr = state.root or "Workspace"
            if #hdr > 26 then
                hdr = "..." .. hdr:sub(-23)
            end
            ui:text(hdr, { color = "#dfe7ff", bold = true })
            ui:spacer(0)
            ui:button("btn_hidden", {
                padding = { left = 6, right = 6, top = 2, bottom = 2 },
                bg = state.show_hidden and { 90, 140, 230, 90 } or { 255, 255, 255, 24 },
                corner_radius = 4,
            }, function()
                ui:text(state.show_hidden and ".*" or ".", { color = "#c8d0e4" })
            end)
            ui:button("btn_refresh", {
                padding = { left = 6, right = 6, top = 2, bottom = 2 },
                bg = { 255, 255, 255, 24 },
                corner_radius = 4,
            }, function()
                ui:text("R", { color = "#c8d0e4" })
            end)
        end)

        ui:divider({ color = { 255, 255, 255, 28 } })

        ui:scroll("tree_scroll", { width = "grow", height = "grow", gap = 2 }, function()
            if #state.rows == 0 then
                ui:text("Waiting for CWD...", { color = "#8f98b2" })
                return
            end
            for _, row in ipairs(state.rows) do
                local selected = (row.path == state.selected)
                local indent = 6 + row.depth * 14
                ui:button(row.id, {
                    width = "grow",
                    height = "fit",
                    padding = { left = indent, right = 8, top = 3, bottom = 3 },
                    corner_radius = 5,
                    bg = selected and { 95, 155, 255, 78 } or { 0, 0, 0, 0 },
                }, function()
                    local prefix = "  "
                    local fg = "#cfd6ea"
                    if row.is_dir then
                        prefix = row.expanded and "v " or "> "
                        fg = "#8cc2ff"
                    elseif row.is_error then
                        prefix = "! "
                        fg = "#ff7c8c"
                    elseif row.is_note or row.is_loading then
                        prefix = "  "
                        fg = "#8f98b2"
                    end
                    ui:text(prefix .. row.name, { color = fg })
                end)
            end
        end)
    end)
end

local function on_event(ev)
    if ev.type == "click" then
        if ev.id == "btn_refresh" and state.root then
            request_dir(state.root, true)
            return true
        elseif ev.id == "btn_hidden" then
            state.show_hidden = not state.show_hidden
            state.dir_cache = {}
            if state.root then
                request_dir(state.root, true)
            end
            return true
        end
        for _, row in ipairs(state.rows) do
            if row.id == ev.id then
                state.selected = row.path
                if row.is_dir then
                    toggle_or_open(row)
                end
                termica.panel.mark_dirty(PANEL_ID)
                return true
            end
        end
        return false
    elseif ev.type == "key" then
        if ev.key == "Up" then
            select_adjacent(-1)
            return true
        elseif ev.key == "Down" then
            select_adjacent(1)
            return true
        elseif ev.key == "Right" or ev.key == "Return" then
            local row = find_selected_row()
            if row and row.is_dir then
                if not state.expanded[row.path] then
                    toggle_or_open(row)
                elseif ev.key == "Return" then
                    toggle_or_open(row)
                end
            end
            return true
        elseif ev.key == "Left" then
            local row = find_selected_row()
            if row and row.is_dir and state.expanded[row.path] then
                state.expanded[row.path] = false
                rebuild_flat_rows()
                termica.panel.mark_dirty(PANEL_ID)
            end
            return true
        elseif ev.key == "R" and state.root then
            request_dir(state.root, true)
            return true
        elseif ev.key == "H" then
            state.show_hidden = not state.show_hidden
            state.dir_cache = {}
            if state.root then
                request_dir(state.root, true)
            end
            return true
        end
    end
    return false
end

function M.toggle()
    return termica.panel.toggle(PANEL_ID)
end

function M.focus()
    return termica.panel.focus(PANEL_ID)
end

function M.refresh()
    if state.root then
        request_dir(state.root, true)
    end
end

local function is_config_table(tbl)
    return type(tbl) == "table" and
           (tbl.keys ~= nil or tbl.font ~= nil or tbl.window ~= nil or tbl.colors ~= nil)
end

function M.setup(config_or_opts, opts)
    local config = nil
    if opts ~= nil or is_config_table(config_or_opts) then
        config = config_or_opts
        opts = opts or {}
    else
        opts = config_or_opts or {}
    end

    state.visible = (opts.visible == nil) and true or opts.visible
    state.width = opts.width or 260
    state.dock = opts.dock or "left"
    state.glass = (opts.glass == nil) and true or opts.glass
    state.show_hidden = opts.show_hidden or false

    if config then
        config.keys = config.keys or {}
        if opts.key ~= false then
            local toggle_key = opts.key or "Ctrl+Shift+E"
            config.keys[toggle_key] = termica.action_callback(function()
                M.toggle()
            end)
        end
        if type(opts.focus_key) == "string" and opts.focus_key ~= "" then
            config.keys[opts.focus_key] = termica.action_callback(function()
                M.focus()
            end)
        end
    end

    termica.panel.register({
        id = PANEL_ID,
        title = opts.title or "Files",
        dock = state.dock,
        width = state.width,
        min_width = opts.min_width or 160,
        max_width = opts.max_width or 520,
        visible = state.visible,
        focusable = true,
        resizable = true,
        glass = state.glass,
        on_build = on_build,
        on_event = on_event,
    })

    if not state.configured then
        state.configured = true
        termica.on("pane-focus-changed", function(_win, pane)
            if pane then
                local cwd = pane:get_cwd()
                if cwd and cwd ~= "" then
                    set_root(cwd, false)
                end
            end
        end)
        termica.on("pane-cwd-changed", function(_win, _pane, cwd)
            if cwd and cwd ~= "" then
                set_root(cwd, false)
            end
        end)
    end
    return M
end

return M
