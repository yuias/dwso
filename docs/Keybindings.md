# Keybindings

Every keyboard shortcut in the TUI, the screens ("contexts") each one works in,
and how to change them. The `?` help screen in the app lists the current
bindings.

## Contexts

A key press is resolved against the screen or overlay that is currently shown,
so the same key can mean different things in different places:

| Context    | Where it applies |
|------------|------------------|
| `Normal`   | The three-pane main screen. |
| `Settings` | The Settings tabs (General, Downloads, Scripts, Folders) and the folder editor. |
| `Menu`     | The download context menu and the folder context menu. |
| `Dialog`   | Change Folder, Switch Folder, Confirm Delete, and the download preview dialog. |
| `Help`     | The help overlay (opened with `?`). |

## Default bindings

The **Config key** column is the name used under `[keybindings]` in
`config.toml` (see `examples/config.example.toml`).

| Action                             | Default key(s)        | Config key               | Contexts                             |
|------------------------------------|-----------------------|--------------------------|--------------------------------------|
| Move up                            | `k`, `Up`             | `move_up`                | Normal, Settings, Menu, Dialog, Help |
| Move down                          | `j`, `Down`           | `move_down`              | Normal, Settings, Menu, Dialog, Help |
| Move to top                        | `g`, `Home`           | `move_to_top`            | Normal, Settings, Dialog, Help       |
| Move to bottom                     | `G`, `End`            | `move_to_bottom`         | Normal, Settings, Dialog, Help       |
| Page up                            | `Ctrl+u`              | `page_up`                | Normal, Settings, Dialog, Help       |
| Page down                          | `Ctrl+d`              | `page_down`              | Normal, Settings, Dialog, Help       |
| Focus next pane / next tab         | `Tab`                 | `focus_next_pane`        | Normal, Settings                     |
| Focus previous pane / previous tab | `BackTab` (`Shift+Tab` alias) | `focus_prev_pane` | Normal, Settings                   |
| Focus left                         | `h`, `Left`           | `focus_left`             | Normal, Settings                     |
| Focus right                        | `l`, `Right`          | `focus_right`            | Normal, Settings                     |
| Select item                        | `Enter`               | `select_item`            | Normal, Settings, Menu, Dialog       |
| Toggle selection                   | `Space`               | `toggle_selection`       | Normal, Settings                     |
| Select all                         | `V`                   | `select_all`             | Normal                               |
| Deselect all                       | `Escape`              | `deselect_all`           | Normal                               |
| Add download                       | `a`                   | `add_download`           | Normal, Settings                     |
| Delete download                    | `d`                   | `delete_download`        | Normal, Settings, Menu               |
| Start/pause download               | `s`                   | `toggle_download`        | Normal, Menu                         |
| Retry download                     | `r`                   | `retry_download`         | Normal, Menu                         |
| Resume all                         | `S`                   | `resume_all`             | Normal                               |
| Pause all                          | `P`                   | `pause_all`              | Normal                               |
| Open context menu                  | `m`                   | `open_context_menu`      | Normal                               |
| Edit item (save path/referrer)     | `e`                   | `edit_item`              | Normal, Menu                         |
| Toggle details pane                | `i`                   | `toggle_details`         | Normal                               |
| Cycle details pane position        | `D`                   | `cycle_details_position` | Normal                               |
| Open search                        | `/`                   | `open_search`            | Normal (History view only)           |
| Open/close help                    | `?`                   | `open_help`              | Normal, Help                         |
| Open settings                      | `x`                   | `open_settings`          | Normal, Settings                     |
| Switch folder                      | `F`                   | `switch_folder`          | Normal                               |
| Quit                               | `q`, `Ctrl+c`         | `quit`                   | Normal                               |
| Undo                               | `Ctrl+z`              | `undo`                   | Normal                               |
| Back / close                       | `Escape`, `q`         | `back`                   | Settings, Menu, Dialog, Help         |
| Confirm yes                        | `y`                   | `confirm_yes`            | Dialog                               |
| Confirm no                         | `n`                   | `confirm_no`             | Dialog                               |
| Reload config.toml                 | `R`                   | `reload_config`          | Settings                             |

Notes:

- On the main screen, `select_item` selects the folder under the cursor in the
  folder pane and toggles the details pane in the other panes. `open_search`
  starts a search only while the History view is shown; elsewhere it does
  nothing.
- In the Add Download dialog, `Tab` switches between the URL and Referrer
  fields. `Enter` adds the URL exactly as typed. `Shift+Enter` expands a
  `[start-end]` range into one download per number; it needs a terminal that
  reports the Shift modifier of Enter, and without one only `Enter` is
  available.
- In the Edit item (`e`) dialog, `Tab` and `Down` move to the next field
  (Save path, Referrer), `Shift+Tab` and `Up` to the previous one.
- In every text field, `Enter` confirms, `Escape` cancels, `Ctrl+u` clears the
  field and `Ctrl+v` pastes from the clipboard. These keys cannot be changed
  in `[keybindings]`. Pasting text into a text field inserts it.
- Pasting a URL adds it as a download only on the main screen, with no menu,
  dialog, preview, settings, or help open. A range such as `[1-10]` in the
  pasted URL is expanded. In any other state the paste is ignored.
- A few keys are fixed shortcuts inside one menu or tab and cannot be
  rebound: `f` (change folder), `c` (copy URL) and `o` (open folder) in the
  download context menu, `p` (stop all) and `c` (clear history) in the folder
  context menu, and `n` (new folder) on the Folders tab of Settings.
- In the Settings, Menu, Dialog and Help contexts, `Escape` acts as `back`
  when nothing else is bound to it there, so a configuration cannot lock you
  inside a dialog.
- On the Settings screen, `focus_next_pane` and `focus_prev_pane` switch tabs.
  On the Folders tab, `focus_right` opens the selected folder and `focus_left`
  leaves the folder editor. On the Scripts tab, `reload_config` reloads the
  scripts instead of `config.toml`.
- The help overlay scrolls with `move_up`, `move_down`, `page_up`, `page_down`,
  `move_to_top` and `move_to_bottom`. `back` or `open_help` closes it. It also
  shows the name of the control pipe of this config directory.
- The mouse wheel scrolls the focused pane, a left click selects a row, and a
  right click opens the context menu of a row.

## Customizing

Add a `[keybindings]` table to `config.toml`. `examples/config.example.toml`
has a commented copy of the defaults. Each action maps to an **array** of keys,
also when it has one key:

```toml
[keybindings]
move_down = ["j", "Down"]
quit = ["q"]
```

A single string (`quit = "q"`) is a type error: `config.toml` then fails to
load, and the TUI refuses to start until the line is fixed. The error message
names the line.

Rules:

- Only the actions you list are changed; all others keep their default keys.
- A listed action replaces all of its default keys instead of adding to them:
  `move_down = ["j"]` also removes the default `Down`. An empty array
  (`quit = []`) leaves the action unbound.
- An unknown action name is ignored and a warning is logged, so a
  `config.toml` written for another version still loads. This includes
  `refresh`, which older versions had.
- A key string that cannot be parsed binds nothing, and a warning is logged.
  If a key does not work, check its spelling against the list below.
- If two actions use the same key in the same context, only one keeps it and a
  conflict warning is logged. The action whose name sorts first alphabetically
  wins (names compared as `MoveDown`-style names, so `PauseAll` beats `Quit`).
  The defaults have no conflicts.
- Keybindings are read when the TUI starts, and again when you reload
  `config.toml` from the Settings screen.

A key is written as a string:

- A single character: `"a"`, `"j"`. An uppercase letter such as `"G"` is
  typed with Shift.
- A named key, not case-sensitive: `Enter` (or `Return`), `Space`, `Tab`,
  `BackTab`, `Escape` (or `Esc`), `Backspace`, `Up`, `Down`, `Left`, `Right`,
  `Home`, `End`, `PageUp`, `PageDown`, `Delete` (or `Del`), `Insert` (or
  `Ins`), `F1` to `F12`. `Shift+Tab` is accepted as an alias of `BackTab`.
- A key with modifiers: `Ctrl+` (or `Control+`), `Alt+` or `Shift+` in front,
  for example `"Ctrl+z"`. Modifiers can be combined (`"Ctrl+Alt+x"`). Which
  modifier combinations reach dwso depends on the terminal.
- A list of keys to bind several keys to one action: `["k", "Up"]`.

The log (`dwso logs`) shows the warnings for unknown actions, invalid keys and
conflicts.
