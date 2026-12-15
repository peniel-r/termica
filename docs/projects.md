# Project workspaces (`.termica.toml`)

Put a `.termica.toml` in a project folder and termica can open the project
the way you work on it: its tabs and splits, each in the right folder,
with environment variables, startup commands and a theme.

It needs shell integration (see [status bar & shell
integration](status-bar.md#shell-integration)), because termica follows
your shell's working directory to notice that you entered a project.

## What happens when you enter a project

When the focused pane changes to a folder, termica looks for the nearest
`.termica.toml` in that folder or the folders above it. Network shares
(`\\server\share`) are never searched.

- **The first time**, termica asks before applying anything. The prompt
  shows the folder and everything the file would do: the workspace name,
  the theme, every environment variable, and every tab and pane with its
  folder and startup command.
  - **Trust and open** applies this file. If the file changes later (for
    example after `git pull`), termica asks again.
  - **Trust folder and below** also trusts the `.termica.toml` files in
    subfolders, and later edits to any of them, without asking.
  - **Not now** leaves everything as it is; termica asks again the next
    time it starts, or as soon as the file changes.
  - **Never for this folder** stops asking about this folder.
- **A trusted project** opens as its own workspace, named after the project,
  and becomes active. The pane where you changed directory stays where it
  was, in its own workspace.
- **Entering the project again**, from any pane, switches to its
  workspace instead of opening another one.

A file with a mistake never blocks anything: a notification names the line
and the problem, and nothing from the file is applied.

Project workspaces are not available while attached to a mux session.

## The file

```toml
version = 1                  # required
name = "my-app"              # the workspace's name; default: the folder's name
theme = "dark"               # shown while the workspace is active

[env]                        # set in every pane started in the workspace
RUST_LOG = "debug"
APP_ENV = "development"

[[tabs]]                     # the first tab
title = "code"
cwd = "src"                  # a folder inside the project; default: the project folder
run = "nvim ."               # typed into the shell at its first prompt

[[tabs.panes]]               # more panes in the same tab, each split off the last
split = "down"               # "right" (default) or "down"
run = "cargo watch -x test"

[[tabs]]                     # a second tab
title = "server"
run = "npm run dev"
```

| Key | Type | Meaning |
|---|---|---|
| `version` | number | `1`, or `2` for a file with `[[agents.allow]]`. A file for a newer termica is refused with a message. |
| `name` | string | Workspace name, up to 63 bytes. |
| `theme` | string | A theme name, as in `config.theme`. Applied while the workspace is active; switching to another workspace brings your colours back. The theme is not saved to your settings. |
| `[env]` | strings | Environment variables for every pane started in the workspace, including tabs and splits you open later. Names are letters, digits and `_`; `TERMICA_*` names are reserved. At most 32. |
| `[[tabs]]` | tables | Up to 8 tabs. Without any, the workspace has one tab in the project folder. |
| `title` | string | The tab's name. |
| `cwd` | string | A folder relative to the project folder. Absolute paths and `..` are refused. A folder that does not exist falls back to the project folder. |
| `run` | string | One line typed into the pane's shell at its first prompt (or after 5 seconds without shell integration). The shell stays open when the command ends. |
| `[[tabs.panes]]` | tables | Up to 3 more panes per tab, with `split`, `cwd` and `run`. |

Any other key is an error, so a typo is reported instead of silently
ignored.

## Agent allow rules (version 2)

With agent approvals on (`terminal.agent_approval = "ask"`, the default),
a version 2 project file can approve commands that agents in the project
run often, so they skip the approval card:

```toml
version = 2

[[agents.allow]]
command = "zig build test"   # exact match
[[agents.allow]]
prefix = "git status"        # this command, with or without arguments
agent  = "claude"            # optional: only this agent
cwd    = "."                 # optional: relative, may not leave the project
```

| Key | Type | Meaning |
|---|---|---|
| `command` | string | The whole command, matched exactly. One line. |
| `prefix` | string | A command and any arguments after it, matched on a word boundary. Only for a single-line command with no `;`, `&`, `|`, `` ` ``, `$(` or redirection. Give `command` or `prefix`, not both. |
| `agent` | string | Only requests from this agent. |
| `cwd` | string | A folder relative to the project folder; the request's folder must be inside it. Default: the project folder. |

- Up to 32 rules. A rule applies only to a request from a pane in this
  project's workspace whose folder is inside the project (or the rule's
  `cwd`).
- A rule never approves a `high` risk command (forced or recursive
  deletes, downloads piped to a shell, elevation and the like); those
  always go to the card.
- The trust prompt lists every rule, and editing a rule asks for trust
  again. A project file cannot turn approvals off.
- Requests a rule approved are in the ledger with `decided_by =
  "project_rule"`, the rule's number and the file's hash.

## Trust

Your answers are kept in `trusted_projects.toml` in the termica config
folder (`%APPDATA%\termica` on Windows). Each entry holds the project
folder, your decision and, for **Trust and open**, the SHA-256 of the file
you trusted.

- To be asked again about the current project, run **revoke_project_trust**
  from the command palette (`Ctrl+Shift+P`). The project's workspace stays
  open as an ordinary workspace, and its theme goes away.
- You can also delete entries from `trusted_projects.toml` by hand. If the
  file cannot be read, termica trusts no project until it is fixed, and
  never overwrites it.

A project file can run commands in your shell, so trust it only when you
trust the folder's contents. termica never runs Lua from a project.
