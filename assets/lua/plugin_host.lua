-- Embedded plugin host (IP-303). Loads each granted plugin in its own
-- environment: no io/os/debug/package/require of the real Lua, a `termica`
-- facade that exposes only what the plugin's grants allow, and window/pane
-- wrappers that refuse methods outside them. Anything refused fails closed
-- with an error that names the capability and how to grant it.
--
-- Called as host = chunk(termica, priv); priv holds C helpers that are not
-- part of the public `termica` module.

local termica, priv = ...

local real_load, real_getmetatable, real_setmetatable = load, getmetatable, setmetatable
local real_open, real_lines = io.open, io.lines
local pairs, ipairs, type, error, pcall, tostring, select = pairs, ipairs, type, error, pcall, tostring, select
local table_pack, table_unpack = table.pack, table.unpack
local home = os.getenv("USERPROFILE") or os.getenv("HOME") or ""

local host = {}
local handlers = {}  -- event -> { { plugin = p, fn = f, dead = false }, ... }

local SIMPLE = {
  terminal_read = true, terminal_write = true, process = true,
  clipboard = true, notifications = true,
}

-- Window and pane methods a plugin may call, by the capability each needs.
-- `true` means no capability is needed.
local METHOD_CAP = {
  get_dimensions = true, get_tab_id = true, request_redraw = true,
  pending_attention = true, is_command_running = true,

  toast = "notifications",

  get_title = "terminal_read", get_cwd = "terminal_read", get_tabs = "terminal_read",
  get_selection = "terminal_read", get_visible_text = "terminal_read",
  get_screen_text = "terminal_read", export_text = "terminal_read", blocks = "terminal_read",
  get_user_vars = "terminal_read", get_user_var = "terminal_read",
  program_status = "terminal_read", approval_queue = "terminal_read", attention = "terminal_read",

  send_text = "terminal_write", send_text_to_tab = "terminal_write",
  set_user_var = "terminal_write", new_tab = "terminal_write", close_tab = "terminal_write",
  activate_tab = "terminal_write", switch_tab = "terminal_write",
  focus_tab_by_id = "terminal_write", next_tab = "terminal_write", prev_tab = "terminal_write",
}

-- Events a plugin may handle; a string is the capability the event needs.
-- render-* and format-tab-title stay with termica.lua.
local EVENTS = {
  ["config-reloaded"] = true, ["window-config-changed"] = true,
  ["pane-focus-changed"] = true, ["pane-cwd-changed"] = true,
  ["program-status-changed"] = true,
  ["command-finished"] = "terminal_read", ["user-var-changed"] = "terminal_read",
  ["approval-requested"] = "terminal_read", ["approval-decided"] = "terminal_read",
}

local DENIED_GLOBALS = {
  debug = "the debug library", package = "package", dofile = "dofile",
  loadfile = "loadfile", collectgarbage = "collectgarbage", loadstring = "loadstring",
}

local function deny(p, cap, what, level)
  error(("plugin '%s' needs the '%s' capability for %s; grant it with "
         .. "`termica plugin grant %s %s`"):format(p.name, cap, what, p.name, cap),
        (level or 2) + 1)
end

local function need(p, cap, what)
  if not p.caps[cap] then deny(p, cap, what, 2) end
end

local function proxy_kind(v)
  if type(v) ~= "userdata" then return nil end
  local mt = real_getmetatable(v)
  local name = type(mt) == "table" and mt.__name or nil
  if name == "termica.Window" or name == "termica.Pane" then return name end
  return nil
end

local function wrap_proxy(p, proxy)
  local label = proxy_kind(proxy) == "termica.Window" and "window" or "pane"
  local cache = {}
  return real_setmetatable({}, {
    __index = function(_, k)
      if cache[k] then return cache[k] end
      local cap = METHOD_CAP[k]
      if cap == nil then
        error(("%s:%s is not available to plugins"):format(label, tostring(k)), 2)
      end
      if cap ~= true and not p.caps[cap] then
        deny(p, cap, label .. ":" .. k, 1)
      end
      local f = function(_, ...)
        if cap == "terminal_read" and priv.secure_input() then
          error(label .. ":" .. k .. " is paused while secure input is on", 2)
        end
        return proxy[k](proxy, ...)
      end
      cache[k] = f
      return f
    end,
    __newindex = function() error(label .. " is read-only", 2) end,
    __metatable = false,
  })
end

local function wrap_args(p, ...)
  local n = select("#", ...)
  local args = table_pack(...)
  for i = 1, n do
    if proxy_kind(args[i]) then args[i] = wrap_proxy(p, args[i]) end
  end
  return table_unpack(args, 1, n)
end

-- Paths: relative paths are inside the plugin's folder; "~" is home.
local function resolve(p, path)
  if type(path) ~= "string" or path == "" then error("expected a path", 3) end
  if path:sub(1, 1) == "~" then return home .. path:sub(2) end
  if path:match("^%a:[/\\]") or path:match("^[/\\]") then return path end
  return p.dir .. "/" .. path
end

local function may_access(p, path, write)
  if not write and priv.path_within(path, p.dir) then return true end
  for _, root in ipairs(p.fs) do
    if priv.path_within(path, root) then return true end
  end
  return false
end

local function check_path(p, path, write, what)
  local full = resolve(p, path)
  if not may_access(p, full, write) then
    if write and priv.path_within(full, p.dir) then
      error(("plugin '%s' cannot change its own files (%s)"):format(p.name, path), 3)
    end
    deny(p, "filesystem", ("%s on %s"):format(what, path), 2)
  end
  return full
end

local function make_io(p)
  return real_setmetatable({
    open = function(path, mode)
      mode = mode or "r"
      if type(mode) ~= "string" then error("bad mode", 2) end
      local write = mode:find("[wa+]") ~= nil
      return real_open(check_path(p, path, write, "io.open"), mode)
    end,
    lines = function(path, ...)
      if path == nil then error("io.lines needs a path in a plugin", 2) end
      return real_lines(check_path(p, path, false, "io.lines"), ...)
    end,
    type = io.type,
  }, {
    __index = function(_, k)
      error(("io.%s is not available to plugins"):format(tostring(k)), 2)
    end,
  })
end

local function make_os(p)
  return real_setmetatable({
    clock = os.clock, date = os.date, time = os.time, difftime = os.difftime,
    remove = function(path) return os.remove(check_path(p, path, true, "os.remove")) end,
  }, {
    __index = function(_, k)
      if k == "execute" or k == "exit" or k == "getenv" or k == "tmpname" or k == "rename" then
        error(("os.%s is not available to plugins%s"):format(k,
          k == "execute" and "; use termica.spawn_async (capability 'process')" or ""), 2)
      end
      return nil
    end,
  })
end

local function copy(t)
  local c = {}
  for k, v in pairs(t) do c[k] = v end
  return c
end

local function make_facade(p, env)
  local t = {
    version = termica.version,
    platform = termica.platform,
    language = termica.language,
    tr = termica.tr,
    plugin = {
      name = p.name, version = p.version, dir = p.dir,
      capabilities = copy(p.cap_list),
      has = function(cap) return p.caps[cap] == true end,
    },
  }
  local prefix = "[" .. p.name .. "] "
  t.log_info = function(m) termica.log_info(prefix .. tostring(m)) end
  t.log_warn = function(m) termica.log_warn(prefix .. tostring(m)) end
  t.log_error = function(m) termica.log_error(prefix .. tostring(m)) end

  t.on = function(event, fn)
    local rule = EVENTS[event]
    if rule == nil then
      error(("event '%s' is not available to plugins"):format(tostring(event)), 2)
    end
    if type(fn) ~= "function" then error("termica.on expects a function", 2) end
    if rule ~= true then need(p, rule, "the '" .. event .. "' event") end
    local list = handlers[event] or {}
    handlers[event] = list
    list[#list + 1] = { plugin = p, fn = fn }
  end

  t.palette = {
    register = function(spec, fn)
      if type(spec) == "string" then spec = { label = spec, action = fn } end
      if type(spec) ~= "table" or type(spec.label) ~= "string" or spec.label == ""
          or type(spec.action) ~= "function" then
        error("termica.palette.register expects { label = string, action = function }", 2)
      end
      local action = spec.action
      termica.palette.register({
        label = p.name .. ": " .. spec.label,
        detail = (spec.detail and (tostring(spec.detail) .. " · ") or "") .. "plugin " .. p.name,
        action = function(...) return action(wrap_args(p, ...)) end,
      })
    end,
  }

  t.statusbar = {
    -- Shown where your termica.lua's statusbar layout names
    -- "<plugin>_<module>" (dashes in the plugin name become underscores).
    register = function(module, fn)
      if type(module) ~= "string" or not module:match("^[%w_]+$") then
        error("statusbar.register expects a module name of letters, digits and _", 2)
      end
      if type(fn) ~= "function" then
        error("a plugin's statusbar module must be a function", 2)
      end
      termica.statusbar.register(p.name:gsub("-", "_") .. "_" .. module,
        function(...) return fn(wrap_args(p, ...)) end)
    end,
  }

  t.toast = function(level, msg)
    need(p, "notifications", "termica.toast")
    return termica.toast(level, msg)
  end

  t.spawn_async = function(...)
    need(p, "process", "termica.spawn_async")
    return termica.spawn_async(...)
  end

  t.fs = {
    list_dir_async = function(path, ...)
      return termica.fs.list_dir_async(check_path(p, path, false, "termica.fs.list_dir_async"), ...)
    end,
  }

  t.clipboard = {
    get = function()
      need(p, "clipboard", "termica.clipboard.get")
      return priv.clipboard_get()
    end,
    set = function(text)
      need(p, "clipboard", "termica.clipboard.set")
      return priv.clipboard_set(tostring(text))
    end,
  }

  return real_setmetatable(t, {
    __index = function(_, k)
      error(("termica.%s is not available to plugins"):format(tostring(k)), 2)
    end,
    __newindex = function() error("termica is read-only in a plugin", 2) end,
    __metatable = false,
  })
end

local function make_require(p, env)
  local cache = {}
  return function(mod)
    if mod == "termica" then return env.termica end
    if type(mod) ~= "string" or not mod:match("^[%w_][%w_%.%-]*$") or mod:find("..", 1, true) then
      error(("plugin '%s': bad module name %s"):format(p.name, tostring(mod)), 2)
    end
    if cache[mod] ~= nil then return cache[mod] end
    local rel = mod:gsub("%.", "/")
    for _, cand in ipairs({ rel .. ".lua", rel .. "/init.lua" }) do
      local f = real_open(p.dir .. "/" .. cand, "rb")
      if f then
        local code = f:read("a")
        f:close()
        local chunk, err = real_load(code, "@" .. p.name .. "/" .. cand, "t", env)
        if not chunk then error(err, 2) end
        local r = chunk(mod)
        if r == nil then r = true end
        cache[mod] = r
        return r
      end
    end
    error(("plugin '%s': module '%s' is not in its folder"):format(p.name, mod), 2)
  end
end

local function make_env(p)
  local env = {}
  for _, k in ipairs({ "assert", "error", "ipairs", "next", "pairs", "pcall", "select",
                       "tonumber", "tostring", "type", "xpcall", "rawequal", "rawlen",
                       "rawget", "rawset", "setmetatable", "_VERSION" }) do
    env[k] = _G[k]
  end
  env.getmetatable = function(v)
    if type(v) == "string" or type(v) == "userdata" then return nil end
    return real_getmetatable(v)
  end
  for _, lib in ipairs({ "string", "table", "math", "utf8", "coroutine" }) do
    env[lib] = copy(_G[lib])
  end
  env.io = make_io(p)
  env.os = make_os(p)
  env.print = function(...)
    local parts = table_pack(...)
    for i = 1, parts.n do parts[i] = tostring(parts[i]) end
    termica.log_info("[" .. p.name .. "] " .. table.concat(parts, "\t", 1, parts.n))
  end
  env.load = function(chunk, name, _, e)
    return real_load(chunk, name, "t", e or env)
  end
  env.termica = make_facade(p, env)
  env.require = make_require(p, env)
  env._G = env
  return real_setmetatable(env, {
    __index = function(_, k)
      local what = DENIED_GLOBALS[k]
      if what then error(what .. " is not available to plugins", 2) end
      return nil
    end,
  })
end

-- Runs one plugin's entry file. `caps` is the list of granted capability
-- strings ("process", "filesystem:C:/notes", ...).
function host.load(name, version, dir, entry, caps)
  local p = { name = name, version = version, dir = dir, caps = {}, fs = {}, net = {},
              cap_list = {} }
  for _, c in ipairs(caps) do
    p.cap_list[#p.cap_list + 1] = c
    if SIMPLE[c] then
      p.caps[c] = true
    else
      local kind, value = c:match("^(%a+):(.+)$")
      if kind == "filesystem" then
        p.fs[#p.fs + 1] = resolve(p, value)
        p.caps.filesystem = true
      elseif kind == "network" then
        p.net[#p.net + 1] = value
        p.caps.network = true
      end
    end
  end
  local env = make_env(p)
  local f, err = real_open(dir .. "/" .. entry, "rb")
  if not f then error(("cannot read %s: %s"):format(entry, tostring(err)), 0) end
  local code = f:read("a")
  f:close()
  local chunk, lerr = real_load(code, "@" .. name .. "/" .. entry, "t", env)
  if not chunk then error(lerr, 0) end
  chunk(name)
end

-- Installs one dispatcher per event the plugins handle. termica.lua's own
-- handler runs last and keeps its return value; a plugin handler that
-- raises or runs out of time is logged and switched off until the next
-- reload. priv.call_handler, not pcall: only it survives a timeout.
function host.finish()
  for event, list in pairs(handlers) do
    local user = priv.hook_get(event)
    termica.on(event, function(...)
      local quiet = EVENTS[event] == "terminal_read" and priv.secure_input()
      for _, h in ipairs(list) do
        if not h.dead and not quiet then
          local ok, err = priv.call_handler(h.fn, wrap_args(h.plugin, ...))
          if not ok then
            h.dead = true
            termica.log_error(("[%s] %s handler failed, off until reload: %s")
              :format(h.plugin.name, event, tostring(err)))
          end
        end
      end
      if user then return user(...) end
    end)
  end
end

return host
