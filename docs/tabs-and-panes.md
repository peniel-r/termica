# Tabs and panes

How to name, style, pin, reorder and move tabs, and rearrange the panes in
them. Every mouse gesture has a key action. You can bind any action in
`termica.lua` (see [configuration](configuration.md)), and they are all in
the command palette (`Ctrl+Shift+P`).

## Tabs

| What | Mouse | Action (default key) |
|---|---|---|
| Rename | double-click the tab, or *Rename* in its menu | `rename_tab` (`Ctrl+Shift+R`) |
| Back to the automatic name | *Reset name* in the menu | `reset_tab_name` |
| Open the tab menu | right-click the tab | `tab_menu` (`Ctrl+Shift+M`) |
| Colour | a swatch in the menu | palette: *Tab colour: ...* |
| Icon | an icon in the menu | palette: *Tab icon: ...* |
| Pin / unpin | *Pin tab* in the menu | `pin_tab` |
| Reorder | drag the tab | `move_tab_left` / `move_tab_right` (`Ctrl+Shift+Alt+PageUp/PageDown`) |
| Duplicate | *Duplicate tab* in the menu | `duplicate_tab` (`Ctrl+Shift+D`) |
| Move to another workspace | *Move to ...* in the menu | |
| Close every other tab | *Close other tabs* in the menu | `close_other_tabs` |
| Close | the tab's `x`, middle-click, or *Close tab* | `close_tab` (`Ctrl+Shift+W`) |

- **Renaming** edits the name in place. Enter keeps it, Escape cancels,
  and an empty name goes back to the automatic one (the shell's title or
  folder). A name you give wins over `format-tab-title`.
- **The menu** works from the keyboard too: Up and Down choose a row,
  Left and Right choose a colour or icon, and Enter or Space applies it.
  Escape closes the menu.
- **Colours**: red, orange, yellow, green, teal, blue, purple and pink.
  A coloured tab is tinted and underlined in its colour.
- **Icons** come from the bundled Nerd Font: terminal, code, server,
  database, globe, git, bug, flask, rocket, home, star, book, cloud and cog.
- **Pinned tabs** sit at the left as small squares showing their icon, or
  the first letter of their name, in their colour. Tabs never move across
  the boundary between pinned and unpinned tabs. *Close other tabs* leaves
  pinned tabs open. Closed tabs can be reopened with `reopen_tab`, and they
  come back with their name, colour, icon and pin.
- **Activity**: the dot before a tab's title shows its most important
  state (blocked, failed, notification, bell, done). A ring means a command
  is running there, with nothing else to report. A thin bar shows progress
  (OSC 9;4).

Names, colours, icons and pins are kept in saved sessions
(`save_session` / `restore_session`) and in mux sessions, so they survive
detaching and attaching.

## Panes

| What | Action (default key) |
|---|---|
| Move the focused pane to a new tab | `move_pane_to_new_tab` |
| Move it into the next / previous tab | `move_pane_to_next_tab` / `move_pane_to_prev_tab` |
| Move it to the next workspace, as a new tab | `move_pane_to_next_workspace` |
| Rotate the panes through their positions | `rotate_panes` / `rotate_panes_reverse` |
| Make the splits even | `equalize_panes` (`Ctrl+Shift+E`) |

A moved pane keeps its shell, its scrollback and its selection. A pane
moved into another tab is split beside that tab's focused pane. termica
refuses a move that would leave a workspace with no tabs.

## Layout presets

| Preset | Action | Panes |
|---|---|---|
| 2x2 grid (a near-square grid for more) | `layout_grid` | 4 |
| Main pane on the left, the rest stacked | `layout_main_stack` | 2 |
| Side-by-side columns | `layout_columns` | 3 |

A preset rearranges the current tab. When the tab has fewer panes than the
preset needs, termica adds panes in the focused pane's folder. The focused
pane takes the first position (the main pane), and the others follow in
their current order.

**Your own presets**: arrange a tab, run `save_layout_preset` and type a
name. The palette then lists it as *Layout: name*, and *Delete layout:
name* removes it. Saved presets live in `layout_presets.toml` in the
termica config folder:

```toml
[[preset]]
name = "dev"
shape = "h(0.60,p,v(0.50,p,p))"
```

`p` is a pane. `h(share,left,right)` puts two parts side by side, and
`v(share,top,bottom)` stacks them; `share` (0.1 to 0.9) is the first
part's share. Applying a saved preset adds panes when the tab has fewer
than the preset. It refuses when the tab has more, so that no shell is
closed without you asking.
