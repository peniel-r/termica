# Accessibility

termica works with screen readers, Windows high contrast and reduced
motion, and every feature can be reached from the keyboard.

## Screen readers

termica exposes its window to UI Automation, the interface NVDA,
Narrator and JAWS use on Windows 11:

- The window is a **document** with a text pattern holding the active
  pane's visible screen. Readers can review it by character, word and
  line, and the caret is the terminal cursor (or the copy-mode cursor in
  copy mode).
- **New output is announced** as it appears: the lines a command printed
  and the next prompt. The line you are typing on is not read back while
  you type, as your reader already echoes keys. Output from full-screen
  programs (vim, less, htop) is not announced; review it with the reader's
  review cursor instead.
- More than 12 new lines at once are announced as their count followed by
  the last three lines. The whole screen is there to review.
- **Toasts are announced** (for example "Copied to clipboard" or a
  configuration error).
- **Overlays are announced as focus**: the command palette's selected row
  and its position ("Open the command palette: Next theme (1/3)"), the tab
  menu's row, the rename field, copy mode, hint mode, the find bar and the
  agent approval card. The window's accessible name includes them as well.

The bridge does no work until a UI Automation client asks for the window,
so it costs nothing when no reader runs.

What is not exposed yet: per-cell bounding rectangles (a reader's
highlight follows the window, not the text), text attributes such as
colours, and panes other than the active one (switch panes to read them).

## Keyboard access

Every feature has a key or a command palette entry (`Ctrl+Shift+P`):

| Mouse habit | Keyboard |
|---|---|
| Click a tab, right-click for its menu | `Ctrl+Tab` / `Ctrl+Shift+Tab`; `Ctrl+Shift+M` opens the tab menu |
| Select text | Copy mode, `Ctrl+Shift+X` ([key reference](configuration.md#default-key-bindings)) |
| Click a link or path | Hint mode, `Ctrl+Shift+Space`, labels them for the keyboard |
| Drag a divider | `move_divider_*` actions |
| Drop files on the window | Paste the path, or type it |
| Approval card buttons | `A`, `S`, `D`, `G`, `Tab` |
| Dialog buttons | Arrow keys and `Enter` (Windows message boxes) |

## High contrast

`config.window.high_contrast` is `"auto"` by default: when Windows runs a
contrast theme (Settings > Accessibility > Contrast themes), termica
uses its colours for the text, background and selection, picks an ANSI
palette that stays readable on that background, and makes the window
opaque. Turning the contrast theme on or off applies at once.

`true` forces a built-in white-on-black scheme; `false` keeps your theme.
The palette command "Turn high contrast on or off"
(`toggle_high_contrast`) flips it and remembers the choice in
`ui_overrides.toml`.

## Reduced motion

`config.window.reduced_motion` is `"auto"` by default and follows Windows'
"Animation effects" setting. When it is on, termica stops:

- the cursor's smooth movement and its visual effects (`cursor.vfx_mode`);
- cursor blinking and the smooth blink;
- the scrolling program-status message (it is cut with an ellipsis);
- animated images (they stay on their current frame);
- the live Liquid Glass backdrop, which is replaced by Mica.

"Turn reduced motion on or off" (`toggle_reduced_motion`) flips it and
remembers the choice.

## Manual test matrix

Automated checks (`tools/verify-v0.4.ps1 -Only IP-301`) read the window
through the same UI Automation client API screen readers use. The checks
below need a person with a screen reader; record the versions used.

| Check | NVDA (version) | Narrator (Windows build) |
|---|---|---|
| Focusing the window reads its name and the prompt line | | |
| `Write-Output hello` reads "hello" and then the new prompt once | | |
| `dir` in a large folder reads the count and the last lines, not the whole screen | | |
| Reading the current line / previous line with the review cursor | | |
| Copy mode: moving the cursor reads the character / line | | |
| Command palette: arrowing through results reads each row | | |
| A toast (e.g. `Ctrl+Shift+C` with a selection) is read | | |
| The approval card is announced when an agent asks | | |
| vim / less: nothing is read automatically; the review cursor reads the screen | | |
| High contrast on (Windows contrast theme): text, selection and cursor are visible | | |
| Reduced motion on: no cursor animation, blinking or marquee | | |

Report problems with the reader and its version at
<https://github.com/peniel-r/termica/issues>.
