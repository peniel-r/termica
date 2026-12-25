# Plugins

Your `termica.lua` is trusted: it runs with the whole Lua standard library,
because you wrote it. A plugin is code someone else wrote, so termica runs
it in a sandbox and lets it do only what you granted when you installed it.

## Installing

```powershell
termica plugin install C:\src\my-plugin
```

termica reads the plugin's `plugin.toml`, prints what it asks for, and
installs nothing until you say which capabilities you accept:

```text
notes 1.2.0 - Keeps notes per project
  asks for:
    terminal_read                    read terminal text, titles, folders and command blocks
    filesystem:~/notes               read and write files under this folder

termica plugin: not installed: notes asks for 'terminal_read', which is not granted.
```

```powershell
termica plugin install C:\src\my-plugin --grant all
termica plugin install C:\src\my-plugin --grant terminal_read,filesystem
```

From the web, pin the archive's SHA-256; anything else is refused:

```powershell
termica plugin install --from https://example.com/notes-1.2.0.zip `
  --sha256 6f1c...e9 --grant all
```

The plugin is copied to `%APPDATA%\termica\plugins\<name>\`, and
`plugins\plugins.lock` records where it came from, a SHA-256 of all its
files, and what you granted. A running termica notices the change and
loads the plugin at once.

## Managing

| Command | What it does |
| --- | --- |
| `termica plugin list [--json]` | Each plugin, whether it runs, what it asks for and what it has |
| `termica plugin grant NAME LIST\|all` | Grant more capabilities |
| `termica plugin revoke NAME [LIST]` | Take capabilities back (all when no list) |
| `termica plugin disable NAME` / `enable NAME` | Stop or resume running it |
| `termica plugin uninstall NAME` | Remove it |
| `termica plugin rollback NAME` | Go back to the copy that the last install or uninstall replaced |

A plugin does not run, and `list` says why, when:

- its files changed after install (an edit, or a hand-copied update):
  install it again to review it;
- it asks for something you did not grant, for example after an update
  asks for more: grant it, or keep the plugin blocked;
- its folder is in `plugins\` but was never installed;
- it needs a newer termica (`min_termica`);
- it raised an error while loading.

termica shows one toast when any plugin did not load.

## Capabilities

| Capability | Lets the plugin |
| --- | --- |
| *(none)* | add palette commands and status bar modules, handle events, log, read its own files |
| `notifications` | show toasts (`termica.toast`, `window:toast`) |
| `terminal_read` | read screen text, selection, titles, folders, user variables and command blocks; receive `command-finished`, `user-var-changed` and approval events |
| `terminal_write` | type into panes, set user variables, open, close and switch tabs |
| `clipboard` | `termica.clipboard.get()` and `.set(text)` |
| `process` | run programs with `termica.spawn_async`. A program can do anything you can, so treat this as full trust |
| `filesystem = [roots]` | `io.open`, `io.lines`, `os.remove` and `termica.fs.list_dir_async` under those folders |
| `network = [hosts]` | reserved: termica has no network API for Lua yet, so this grants nothing today |

Anything else fails with an error that names the capability, for example:

```text
plugin 'notes' needs the 'process' capability for termica.spawn_async;
grant it with `termica plugin grant notes process`
```

## Writing a plugin

```text
notes/
  plugin.toml
  init.lua
  lib/store.lua
```

```toml
name = "notes"              # lowercase letters, digits, - and _
version = "1.2.0"
min_termica = "0.6.0"       # optional
entry = "init.lua"          # optional, the default
description = "Keeps notes per project"

[capabilities]
terminal_read = true
filesystem = ["~/notes"]
```

```lua
-- init.lua: `termica` is the plugin's facade; no require needed.
local store = require("lib.store")       -- modules come from the plugin folder

termica.palette.register{ label = "Add note", action = function(window, pane)
  store.add(pane:get_cwd(), pane:get_selection())
end }

termica.on("pane-cwd-changed", function(window, pane)
  termica.log_info("now in " .. pane:get_cwd())
end)

termica.statusbar.register("count", function()
  return tostring(store.count())        -- a string, or a table like termica.lua's modules
end)
```

What a plugin gets:

- Lua's `string`, `table`, `math`, `utf8` and `coroutine`; `pairs`,
  `pcall` and the other basics; `os.clock`, `os.date`, `os.time`.
- `io.open` / `io.lines` on its own folder (read only) and on granted
  roots; relative paths start in the plugin folder, `~` is your home.
- `load` for text chunks only; `require` for the plugin's own modules.
- `termica.version`, `.platform`, `.language()`, `.tr()`, `.log_info`,
  `.log_warn`, `.log_error` (prefixed with the plugin name), `.on`,
  `.palette.register`, `.statusbar.register`, and, with their
  capabilities, `.toast`, `.spawn_async`, `.fs.list_dir_async` and
  `.clipboard`.
- `termica.plugin`: `name`, `version`, `dir`, `capabilities` and
  `has(cap)`.

What it does not get: `debug`, `package`, `dofile`, `loadfile`,
`os.execute`, `os.getenv`, settings, themes, appearance, render hooks and
`format-tab-title` (those stay with your `termica.lua`).

How plugins sit beside your config:

- Palette commands appear as `<plugin>: <label>`, with "plugin <name>" in
  their detail.
- A status bar module is named `<plugin>_<module>` (dashes become `_`);
  add it to your status bar layout to show it.
- Event handlers from plugins run first, then your own `termica.on`
  handler, whose result counts. A plugin handler that raises or takes too
  long is logged and switched off until the next reload; it never disables
  yours.
- Plugins run after `termica.lua`, share its time budget and memory cap,
  and are rebuilt with it on every reload, so a removed or disabled plugin
  leaves nothing running.

## Limits

The sandbox stops a plugin from reaching what you did not grant through
termica's Lua. It is not a process boundary: a plugin you grant `process`
can run anything, and a plugin shares termica's memory and time budget.
The time budget stops loops, also those that catch its error. It cannot
stop a plugin that hangs on purpose in a finalizer (`__gc`), a slow string
pattern, or the `__close` of a coroutine that the budget has stopped.
Install plugins you have reason to trust, and grant the least they need.
See ADR-032 in `DESIGN.md`.
