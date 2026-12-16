# Troubleshooting & Known Limitations

On Windows, Termica requires Windows 10 version 1809 or later; Mica and Acrylic require Windows 11 22H2 or later. Linux needs an X11 or Wayland session, Fontconfig and GIO; macOS uses the app bundle. See the [configuration reference](configuration.md) and [Lua scripting guide](scripting.md) for all settings.

## Start with `termica doctor`

Run `termica doctor` (`termica.exe doctor` on Windows) from any terminal. It checks, without opening a window or starting a shell:

- **Configuration:** whether `termica.lua`, `ui_overrides.toml`, `statusbar.toml` and `top_bar.toml` exist and parse, with the error message when they do not.
- **PTY:** on Windows, whether the bundled `conpty.dll` + `OpenConsole.exe` (needed for Kitty graphics) or the inbox ConPTY is used; on Linux and macOS, whether a pseudo-terminal can be opened.
- **Shell:** which program `terminal.shell` or `terminal.command` starts, whether it is on `PATH`, and whether `terminal.cwd` exists.
- **Shell integration:** whether your PowerShell profile, `~/.bashrc`/`~/.bash_profile`/`~/.profile` or `~/.zshrc` loads the matching script from [`shell/`](../shell/). `cmd.exe` has none; inside WSL it is not checked.
- **Fonts:** whether the configured face and each fallback resolve to a file.
- **Backdrop:** whether the configured material is supported on this OS build, or falls back to the drawn panel.
- **Policies:** OSC 52 clipboard reads, notifications, bell, IPC, and crash diagnostics.

Each line is tagged `[ok]`, `[info]`, `[warn]` or `[FAIL]`; the exit status is `1` when any check fails. The report replaces your home directory with `~` and your user and host names with `<user>` and `<host>`, and prints neither `terminal.env` values nor the Copilot host, so it can be pasted into an issue. Read it before posting anyway.

## Startup and shells

- If the executable cannot find `ghostty-vt.dll`, keep the DLL from the same build next to `termica.exe`.
- If a shell does not start, read the message in the terminal. Check that the configured executable is installed and on `PATH`, and that `terminal.cwd` exists. `terminal.command` is an array of executable and individual arguments (not a shell command line) and takes precedence over `terminal.shell`. An empty table (`{}`) uses the selected shell. For example, in `termica.lua`:

  ```lua
  return {
    terminal = {
      command = { "wsl.exe", "-d", "Ubuntu" },
      cwd = [[C:\work]],
    },
  }
  ```

- On Linux and macOS, `shell = "auto"` selects `$SHELL` when it names an executable, otherwise `/bin/sh`. Use `command = { "/bin/bash", "-l" }` for a specific shell; there is no shell-string interpolation of command arguments.
- To isolate configuration problems, close Termica, back up `termica.lua`, `ui_overrides.toml`, `statusbar.toml`, and `top_bar.toml` under `%APPDATA%\termica` on Windows or `${XDG_CONFIG_HOME:-$HOME/.config}/termica` on Unix, then temporarily rename them and restart. Missing files use defaults.

## Configuration and appearance

- Check the configuration directory and verify valid Lua 5.4 syntax in `termica.lua` (and valid TOML in `statusbar.toml` / `top_bar.toml`). On Windows paths, use long Lua strings (`[[C:\Fonts\font.ttf]]`) or escape backslashes (`"C:\\Fonts\\font.ttf"`).
- Types and bounds are strict (`size = "16"` is rejected, not coerced). On syntax errors, runtime errors, memory/watchdog limits (`100 ms` load, `4 ms` hook), or invalid values, startup falls back to defaults with an error toast, and live reloads retain the previous configuration and VM intact.
- If a `render-background`, `render-overlay`, or `format-tab-title` callback raises an error or exceeds the 4 ms budget, it is disabled until the next configuration reload and displays a warning toast.
- If a hotkey-adjusted setting (opacity, backdrop, bar/tab visibility) does not match what `termica.lua` sets, check `ui_overrides.toml` in the config directory. Changing that key in `termica.lua` clears its override automatically on reload; deleting `ui_overrides.toml` clears all UI overrides.
- A command-line font or size override takes precedence for that run. If an installed font family or fallback does not appear, check its spelling and installation scope; an empty `font.face = ""` selects the embedded Lilex Nerd Font.
- Backdrops fall back to the drawn panel on unsupported Windows versions. If the window unexpectedly appears opaque, try launching from PowerShell with `$env:SDL_RENDER_DRIVER = 'direct3d11'` (and `Remove-Item Env:SDL_RENDER_DRIVER` afterwards).
- Status bar directory, git, and command modules need shell integration: source the matching script in [`shell/`](../shell/) after prompt initialization (see [status bar & shell integration](status-bar.md#shell-integration)). Git modules stay empty outside a repository.

## Input, clipboard, and notifications

- `Ctrl+V` is sent to the program by default; paste with `Ctrl+Shift+V` or configure a binding in `config.keys`. Key bindings use physical SDL scancodes and exact modifiers. Search has its own overlay shortcuts (`Enter`/`F3`, `Shift+Enter`/`Shift+F3`, `Alt+C`, `Alt+R`, `Escape`).
- A **Review paste** dialog appears when the clipboard could run a command or hide something: line breaks while the program has not enabled bracketed paste (mode 2004), control characters or escape sequences, bidi text-direction characters, or an embedded end-of-paste marker. It shows a preview with hidden characters made visible (`^[`, `<U+202E>`). **Paste** inserts the text with trailing line breaks removed, so nothing runs (offered only when that is true); **Paste and run** presses Enter afterwards; `Escape` cancels. Multi-line pastes into a shell with bracketed paste go through without a prompt, because the shell does not run them until you press Enter. Escape and other C0 control characters are always replaced with spaces.
- **Close confirmation:** closing a pane or tab, or quitting, asks first when something is still running there. With shell integration (OSC 133, see [`shell/`](../shell/)) Termica uses the shell's own report: a running command asks, an idle prompt does not. Without it, Termica counts the shell's child processes (the ConPTY job object on Windows, the terminal's foreground process group on POSIX); a shell that always keeps a helper process (some WSL launchers) will then ask every time, and installing shell integration fixes that. Quitting a mux client only detaches, so it never asks. Closes from Lua or IPC scripts and shells that exit on their own never ask.
- **Drag and drop:** dropping files or folders onto a pane inserts their paths, quoted for that pane's shell and followed by a space, without pressing Enter: PowerShell gets `'C:\a b\it''s.txt'`, cmd and unknown Windows programs `"C:\a b\x.txt"`, bash/zsh `'/a b/it'\''s'`, Git Bash `'C:/a b/x.txt'`, and WSL `'/mnt/c/a b/x.txt'` (paths under `\\wsl$\<distro>` or `\\wsl.localhost\<distro>` become Linux paths). The pane under the pointer receives them and takes focus. Hold `Ctrl` while dropping to open a new tab in the dropped folder (or a file's folder) instead. At most 64 items are inserted per drop; names containing control or text-direction characters, and network paths in a WSL pane, are skipped with a warning. Dropped text (not files) is ignored. Windows does not deliver drops from Explorer to a Termica window running as administrator.
- **Reopen closed tab** (`reopen_tab`, default `Ctrl+Shift+Alt+T`) restores the last 10 closed tabs with their splits, focus, titles and working directories, at their old position, but with new shells: processes and scrollback are not kept (use the [live mux](multiplexer.md) for that). A pane opened from Lua or IPC with its own program (for example `wsl -d Ubuntu`) and environment restarts that program. In a mux session the tab reopens as a single pane in the directory that had focus.
- **Attention badges:** a tab you are not looking at gets a dot before its title when one of its panes needs you: red when a command failed (non-zero exit) or a program reported a progress error, accent for a bell or an OSC 9 / OSC 777 notification (shown even when desktop notifications are denied), green when a command finished. Finished commands need shell integration (OSC 133). The dot clears when you look at the pane. `Ctrl+Shift+A` (`next_attention`) jumps to the most urgent pane (a waiting program, then a failure, a notification, a bell, a finished command), the longest-waiting first; with nothing pending it cycles through panes whose program is still blocked. Clicking a termica desktop notification focuses the pane that sent it. OSC 9;4 progress draws a thin bar along the tab's bottom edge. The tab bar must be visible (`Ctrl+Shift+H`) to see dots; scripts can read `pane:attention()` or `ctl list-tabs`.
- **Notification inbox** (`notification_inbox`, default `Ctrl+Shift+I`): OSC 9 / OSC 777 notifications, and programs that report `blocked` or `error` (OSC 7501), are kept after their toast or desktop popup is gone, newest first, with the tab they came from and the time. Unread entries have a dot; an entry becomes read when you look at its pane or go to it. Enter goes to the pane that sent it (or says it was closed), Delete dismisses one, `Ctrl+R` marks all read and `Ctrl+Delete` clears the inbox; `mark_notifications_read` and `clear_notifications` do the same from a binding. Typing filters the list. Notifications are kept even when desktop notifications are denied (`terminal.notifications`), since they never leave the window. The inbox holds the latest 100 entries per window and is not saved.
- **Program status (OSC 7501):** programs such as build tools and coding agents can report what they are doing with `ESC ] 7501 ; state=...` (see [the protocol](https://www.superlogical.com/rex/docs/build/program-status)). A `blocked` report gives its tab an amber dot (the most urgent badge), `error` a red one and `done` a green one. Working and blocked reports fill the tab's progress bar and the taskbar button when the program sends no OSC 9;4 progress. `$program_status` in the status bar (on by default) shows the most urgent report: the app's icon (or its name) and the message, which scrolls when it is longer than `config.program_status.width` (32 columns). Set your own icons with `config.program_status.icons["my-agent"] = "󰚩"`. While the window is not focused, `blocked` and `error` also show a desktop notification naming the tab, at most one per pane every 5 seconds; turn this off with `config.terminal = { program_status_notifications = false }`. Working and blocked reports go away at the next shell prompt; done and error stay until you look at the pane or start another command. `tools\program-status-demo.ps1` shows every state.
- **Theme picker and system appearance:** `Ctrl+Shift+Alt+P` (`theme_picker`) lists every theme with a colour swatch. Arrow keys preview, typing filters, Enter keeps the theme and Escape (or clicking elsewhere) restores the previous one. To follow Windows' light/dark app mode, set `config.theme = { light = "<theme>", dark = "<theme>" }`. While following, a theme you pick lasts until the mode next changes or termica restarts, and a theme saved earlier in `ui_overrides.toml` is ignored. If the theme does not switch, check *Settings > Personalization > Colors > Choose your app mode* (the separate Windows mode setting does not count).
- **Save or copy the scrollback:** `Ctrl+Shift+S` (`save_scrollback`) saves the active pane's whole buffer, scrollback included. In the dialog, pick *Text* or *HTML*, or type a name ending in `.txt` or `.html`. HTML keeps the colours and opens in any browser. What is saved is the buffer as it was when you pressed the keys. `Ctrl+Shift+Alt+C` (`copy_scrollback`) copies the same buffer: plain editors paste text, and on Windows rich editors such as Word or Outlook paste it with colours. Lines that scrolled past `scrollback_lines` are gone and cannot be saved.
- **Record a pane** (`toggle_recording`, default `Ctrl+Shift+Alt+R`): records the active pane's output, size changes and timing as an [asciinema](https://asciinema.org) v2 `.cast` file, which `asciinema play` and the asciinema web player replay. A red **REC** badge with the elapsed time stays on the pane while it records. Press the keys again to stop: termica checks the recording for likely secrets (see below), then asks where to save it. Until then it is written to the `recordings` folder in the termica config folder, which is also where it stays if you cancel, if the pane closes, or if termica exits while recording. Keystrokes are not recorded unless you set `config.terminal.record_input = true` (they would include typed passwords); clipboard contents and environment variables are never recorded. Recordings of more than 64 MiB are not scanned and stay in the recordings folder.
- **Save the screen** (`save_screen`, default `Ctrl+Shift+Alt+S`) saves what the active pane shows now as text, HTML (colours, bold, italic, every underline style and wide characters) or a PNG image of the pane. `save_scrollback` saves the whole buffer as text or HTML.
- **Possible secrets** in an export: before `save_scrollback`, `save_screen` or a recording is written, termica looks for API keys and tokens (AWS, GitHub, Slack, Google, `sk-...`), JSON web tokens, private key blocks, `Bearer` tokens and assignments such as `password=...` or `api_key: ...`. If it finds any, it lists them (the line, the kind and the first characters, never the whole secret) and offers **Redact and save** (each becomes `[REDACTED]`), **Save as is** or **Cancel**. A PNG cannot be redacted, so a snapshot with a visible secret only offers to save anyway. The check looks for common patterns, so review anything sensitive yourself; in a recording, a secret split across two output chunks may be missed.
- **Duplicate tab** (`duplicate_tab`, default `Ctrl+Shift+D`) opens a tab next to the current one running the active pane's program in its folder. **New tab here** (`new_tab_here`, unbound by default) opens the configured shell in that folder. The folder is the one the shell last reported through shell integration (OSC 7 / OSC 9;9); without integration (plain cmd) it is the folder the pane started in. In a mux session both start the configured shell, and the duplicate goes to the end of the tab bar.
- Applications can capture the mouse; hold `Shift` while selecting or scrolling to take the pointer back. OSC 52 clipboard access and OSC notifications are denied by default; enable them only for trusted programs.
- On Linux, notifications require a session D-Bus notification service and URL opening requires a working desktop opener. On macOS, run the app bundle and grant notification permission when prompted. Windows Focus Assist or notification settings may suppress alerts.

## Updates, language and accessibility

- **`termica update` says this build has no update signing key:** the
  build cannot verify releases, so it installs nothing. Download the zip
  from the GitHub release and run its `install.ps1`. See
  [updating.md](updating.md).
- **`termica update apply` says a file could not be moved aside:** another
  program holds it open in a way that forbids renaming (an antivirus scan
  or an editor). Close it and run the command again; nothing was changed.
- **An update went wrong:** `termica update rollback` returns to the
  version before, and running it again returns to the newer one.
- **The interface is in the wrong language:** set
  `config.window.language = "en"` (or another tag) in `termica.lua`. A
  translation of your own in `%APPDATA%\termica\locales` that does not
  show: termica drops entries whose `%` placeholders differ from the
  English text; see [localization.md](localization.md).
- **A screen reader says nothing:** termica starts its UI Automation
  bridge when a reader first asks for the window; switch away and back.
  Full-screen programs (vim, less) are not announced; use the reader's
  review cursor. See [accessibility.md](accessibility.md).

## Known limitations

- Saved sessions restore layout and working directories, not running processes
  or scrollback. Use a [live multiplexer session](multiplexer.md) to keep shells
  running after closing the window.
- On Windows, Kitty graphics require `conpty.dll` and `OpenConsole.exe` (`Microsoft.Windows.Console.ConPTY`) beside `termica.exe`; builds and release zips include them. Inbox ConPTY consumes APC sequences, and ConPTY answers DA1 itself so programs probing Kitty support with APC + DA1 may not detect it. Sixel is not supported.
- Windows backdrop materials (`mica`, `mica_alt`, `acrylic`, `glass`, `glass_dark`) fall back to the drawn panel on Linux and macOS; native compositor blur is not implemented there.
- Linux taskbar progress has no standard freedesktop protocol. The macOS backend has not yet been validated on native macOS hardware.

## Crash reports and privacy

Diagnostics are enabled by default. On Windows, logs and unhandled-exception minidumps are written under `%LOCALAPPDATA%\termica\logs` when possible. To opt out before launching from PowerShell, set `$env:TERMICA_DIAGNOSTICS = '0'`; remove the variable to restore the default.

To report a crash, record the OS version, exact steps, and the output of `termica --version` and `termica doctor`. **Minidumps can contain private terminal and process memory, secrets, and paths.** Inspect logs and config before sharing and never upload a dump to a public issue; use the [bug report template](../.github/ISSUE_TEMPLATE/bug_report.yml).
