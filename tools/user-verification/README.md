# User verification kit

One command checks the features of termica 0.7.0 (the v0.4 to v0.7 items), in a sandbox that never touches your own termica settings.

```powershell
pwsh -File tools\user-verification\Invoke-UserVerification.ps1          # uses zig-out\bin\termica.exe
pwsh -File tools\user-verification\Invoke-UserVerification.ps1 -Build   # zig build first
```

It does four things:

1. **Creates the sandbox** in `%LOCALAPPDATA%\termica-uv-sandbox` (replaced
   on each run): a copy of the build, its own config folder, a generated
   `termica.lua`, and the demo files the checklist uses.
2. **Runs the built-in self tests** (`termica --selftest`).
3. **Runs the end-to-end verifier** (`tools\verify-v0.4.ps1`) against the
   sandbox copy. Test windows open and close, and a few Windows
   notifications appear; do not type into them. It takes a few minutes.
4. **Writes `results\CHECKLIST.md`** in the sandbox: every feature with its
   tier, how to enable it, its automated checks ticked from this run, and the
   manual steps for you to do.

Then start the sandbox termica and work through the manual steps:

```powershell
& "$env:LOCALAPPDATA\termica-uv-sandbox\Start-Termica.cmd"
```

The exit code is the number of failed automated checks. The HTML report with
screenshots is `results\e2e\report.html` in the sandbox.

When you have filled in the checklist, list what is still open (unticked
steps, failed checks, features accepted with open steps, and your notes):

```powershell
pwsh -File tools\user-verification\Invoke-UserVerification.ps1 -Review "$env:LOCALAPPDATA\termica-uv-sandbox\results\CHECKLIST.md"
```

It prints the list and writes `REVIEW.md` next to the checklist.

## Files

| File | What it is |
| --- | --- |
| `features.json` | The configuration: every feature, its tier, how to enable it, its options, its verifier section, and its manual steps. Edit this to change the checklist or the sandbox config. |
| `Invoke-UserVerification.ps1` | The single run described above. `-Profile core`, `-Only IP-204,IP-205`, `-Perf`, `-SkipAutomated`, `-Template`, `-Review <checklist>`. |
| `New-TermicaSandbox.ps1` | Creates the sandbox on its own (`-Profile all\|core`, `-Enable IP-204`, `-Force`). |
| `UserVerification.psm1` | Shared code: reads `features.json`, writes `termica.lua` and the checklist. |
| `CHECKLIST.md` | The blank checklist. Regenerate it with `-Template` after editing `features.json` or the verifier. |

## Core and additional features

Each feature and option in `features.json` has a `tier`:

- **`core`**: on by default; nothing to configure (`"via": "default"`).
- **`optional`** (shown as *Additional*): off by default, or invoked on
  demand. `via` says how it is reached: `"lua"` (the `lua` lines go in
  `termica.lua`), `"config-panel"` (toggled interactively and kept in
  `ui_overrides.toml`), `"palette"` (run from `Ctrl+Shift+P`), or `"cli"`
  (run via `Start-Termica.ps1` / `termica` subcommands). `"sandbox": true`
  turns a `lua` feature or option on in the sandbox with profile `all`.

The sandbox profile decides what you test by hand:

- `all` (default): every additional `lua` feature/option marked
  `sandbox: true` is on.
- `core`: they stay commented out in `termica.lua`, so you test the
  defaults. Remove the `-- ` from a line to turn one on; termica reloads the
  file when you save it.

Additional features: IP-102's on-screen command blocks (`terminal.command_blocks`)
and IP-204 (layout autosave and attach), the 0.7 items (IP-401 serial
consoles, IP-402 background image, IP-403 tab shape and padding, IP-404
screensaver), on-demand CLI/palette features
(IP-303 plugins, IP-304 SSH hosts and remote mux, IP-305 signed updates,
IP-307 policy dashboard and secure input), plus some options (OSC 9 desktop
notifications, local IPC for `termica ctl`, the editor command, recording
keystrokes, language/high-contrast/reduced-motion overrides). When VS Code
is not installed, the sandbox sets Notepad as the editor
(`sandbox_when: no-vscode`). None of the new features has a config panel
toggle; the panel's tab bar and status bar toggles are listed as
prerequisites.

## The sandbox

```
termica-uv-sandbox\
  bin\              termica.exe and its DLLs
  appdata\termica\  termica.lua (generated), the example Lua modules, and everything termica saves
  home\             paths.txt, hints.txt, wide.txt, secrets.txt (fake),
                    demo-project\, broken-project\, demo-plugin\,
                    src\main.c, a file.rs
  locales\          termica.pot translation template
  shell\            shell integration scripts
  tools\            program-status-demo.ps1, approval-demo.ps1
  results\          CHECKLIST.md, selftest.txt, e2e\report.html
  Start-Termica.cmd / Start-Termica.ps1
```

`Start-Termica.ps1` passes arguments through, for example
`.\Start-Termica.ps1 --fresh`, `.\Start-Termica.ps1 mux start uvsandbox`,
`.\Start-Termica.ps1 plugin list`, or `.\Start-Termica.ps1 update status`.
The fake secrets are assembled by the script, so the repository holds no
secret-shaped text.
