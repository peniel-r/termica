-- termica - richer tab titles with a shortcut directory, a running marker,
-- and the current git branch read from `.git/HEAD` with the Lua io library.
--
-- Demonstrates `format-tab-title` and the fact that termica caches the result
-- until tab/title/cwd/command state changes; git lookups therefore run only
-- when a title is actually rebuilt.
--
--   require("modules.tab_titles").setup({
--     show_index = true,
--     show_git = true,
--     max_length = 64,
--   })

local termica = require("termica")

local M = {}

local function utf8_count(text)
    if utf8 and utf8.len then
        local count = utf8.len(text)
        if count then
            return count
        end
    end
    return #text
end

local function truncate(text, limit)
    if not limit or limit <= 0 then
        return text
    end

    local count = utf8 and utf8.len(text)
    if not count then
        if #text <= limit then
            return text
        end
        return text:sub(1, limit - 1) .. "\u{2026}"
    end
    if count <= limit then
        return text
    end

    local offset = utf8.offset(text, limit)
    return text:sub(1, offset - 1) .. "\u{2026}"
end

local function read_first_line(path)
    local file = io.open(path, "rb")
    if not file then
        return nil
    end
    local line = file:read("*l")
    file:close()
    return line and line:gsub("\r$", "") or nil
end

local function head_path(directory)
    local dot_git = directory .. "/.git"
    local first = read_first_line(dot_git)

    -- A worktree or submodule stores `gitdir: <path>` in a `.git` file.
    if first then
        local gitdir = first:match("^gitdir:%s*(.+)$")
        if gitdir then
            gitdir = gitdir:gsub("\\", "/")
            if not gitdir:match("^/") and not gitdir:match("^%a:/") then
                gitdir = directory .. "/" .. gitdir
            end
            return gitdir .. "/HEAD"
        end
    end

    return dot_git .. "/HEAD"
end

local function find_git_branch(cwd)
    if not cwd or cwd == "" then
        return nil
    end

    local directory = cwd:gsub("\\", "/"):gsub("/+$", "")
    if directory == "" then
        return nil
    end

    for _ = 1, 64 do
        local head = read_first_line(head_path(directory))
        if head then
            local branch = head:match("^ref:%s*refs/heads/(.+)$")
            if branch and branch ~= "" then
                return branch
            end
            local detached = head:match("^(%x%x%x%x%x%x%x)")
            if detached then
                return detached
            end
        end

        local parent = directory:match("^(.*)/[^/]+$")
        if not parent or parent == "" or parent == directory then
            break
        end
        directory = parent
    end

    return nil
end

local function basename(path)
    if not path or path == "" then
        return ""
    end
    local trimmed = path:gsub("[/\\]+$", "")
    return trimmed:match("([^/\\]+)$") or trimmed
end

local function home_path(path)
    local home = os.getenv("HOME")
    if not home or home == "" then
        home = os.getenv("USERPROFILE")
    end
    if not home or home == "" then
        return path
    end

    home = home:gsub("\\", "/"):gsub("/+$", "")
    local normalized = path:gsub("\\", "/")
    if normalized == home then
        return "~"
    end
    if normalized:sub(1, #home + 1) == home .. "/" then
        return "~" .. normalized:sub(#home + 1)
    end
    return normalized
end

function M.setup(opts)
    opts = opts or {}

    local show_index = opts.show_index ~= false
    local show_git = opts.show_git ~= false
    local running_marker = opts.running_marker or " \u{25CF}"
    local separator = opts.separator or " "
    local max_length = opts.max_length or 64
    local cwd_mode = opts.cwd_mode or "basename"

    local function format(tab)
        local cwd = tab.cwd or ""
        local label = tab.title or ""
        if label == "" then
            if cwd_mode == "full" then
                label = home_path(cwd)
            else
                label = basename(cwd)
            end
        end
        if label == "" then
            label = "Tab " .. tostring(tab.tab_index or "?")
        end

        local parts = {}
        if show_index then
            parts[#parts + 1] = tostring(tab.tab_index or "?") .. ":"
        end
        if show_git then
            local ok, branch = pcall(find_git_branch, cwd)
            if ok and branch then
                parts[#parts + 1] = truncate(branch, 24)
            end
        end
        parts[#parts + 1] = truncate(label, max_length)

        local text = table.concat(parts, separator)
        if tab.command_running then
            text = text .. running_marker
        end
        return truncate(text, max_length)
    end

    termica.on("format-tab-title", format)
    return format
end

return M
