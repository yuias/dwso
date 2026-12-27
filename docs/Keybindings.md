# Keys

The keys of the window are fixed. Those of the TUI are set under `[keybindings]` in `config.toml`.

## Window

`F1` lists the keys.

| Key        | Command            | Key      | Command    |
| ---------- | ------------------ | -------- | ---------- |
| `Ctrl+N`   | Add download       | `Delete` | Delete     |
| `Ctrl+V`   | Paste links        | `Ctrl+Z` | Undo       |
| `Space`    | Start or pause     | `F2`     | Edit       |
| `Alt+Up`   | Move up            | `Ctrl+C` | Copy URL   |
| `Alt+Down` | Move down          | `Ctrl+A` | Select all |
| `Esc`      | Clear selection    | `Ctrl+,` | Settings   |
| `F1`       | Keyboard shortcuts | `Ctrl+Q` | Quit       |

- `F10` or a tap on `Alt` opens the menu bar. The menu key or `Shift+F10` opens the menu of the pane that has the keys.
- `Tab` and `Shift+Tab` move between the tree, the search of History, the list, and the details and the log.
- Arrows, `Home`, `End`, `Page Up` and `Page Down` move in the tree and the list, with `Shift` extending the selection
  in the list, and scroll the details and the log. `Ctrl`+click and `Shift`+click select several rows.
- A text field that has the keys takes them first, so `Ctrl+V` and `Ctrl+C` act on its text there.
- [`on_close`](Configuration.md#the-window) decides whether `Ctrl+Q` asks before it quits.

## TUI

`?` lists the keys in use. "Also in" names where else than on the main screen a key works: in a context menu, in a
dialog without text fields (the folder pickers and the questions before a delete) or in the help.

| Keys           | Name in `[keybindings]`  | Action                             | Also in            |
| -------------- | ------------------------ | ---------------------------------- | ------------------ |
| `k`, `Up`      | `move_up`                | Move up                            | menu, dialog, help |
| `j`, `Down`    | `move_down`              | Move down                          | menu, dialog, help |
| `g`, `Home`    | `move_to_top`            | To the first                       | dialog, help       |
| `G`, `End`     | `move_to_bottom`         | To the last                        | dialog, help       |
| `Ctrl+u`       | `page_up`                | Page up                            | dialog, help       |
| `Ctrl+d`       | `page_down`              | Page down                          | dialog, help       |
| `Tab`          | `focus_next_pane`        | Next pane                          |                    |
| `BackTab`      | `focus_prev_pane`        | Previous pane                      |                    |
| `h`, `Left`    | `focus_left`             | To the folders                     |                    |
| `l`, `Right`   | `focus_right`            | To the list, then the details      |                    |
| `Enter`        | `select_item`            | Choose; show or hide the details   | menu, dialog       |
| `Space`        | `toggle_selection`       | Mark the row                       |                    |
| `V`            | `select_all`             | Mark all rows                      |                    |
| `Escape`       | `deselect_all`           | Remove marks, clear the search     |                    |
| `a`            | `add_download`           | Add a download                     |                    |
| `d`            | `delete_download`        | Delete                             | menu               |
| `s`            | `toggle_download`        | Start or pause; in the tree, start | menu               |
| `r`            | `retry_download`         | Retry                              | menu               |
| `S`            | `resume_all`             | Resume all                         |                    |
| `P`            | `pause_all`              | Pause all                          |                    |
| `m`            | `open_context_menu`      | Menu of the row or folder          |                    |
| `e`            | `edit_item`              | Edit                               | menu               |
| `i`            | `toggle_details`         | Show or hide the details           |                    |
| `D`            | `cycle_details_position` | Details below, beside, hidden      |                    |
| `/`            | `open_search`            | Search, in History only            |                    |
| `?`            | `open_help`              | Help                               | help               |
| `F`            | `switch_folder`          | Show another folder                |                    |
| `q`, `Ctrl+c`  | `quit`                   | Quit                               |                    |
| `Ctrl+z`       | `undo`                   | Undo the last delete               |                    |
| `R`            | `reload_config`          | Reload `config.toml`               |                    |
| `Escape`, `q`  | `back`                   | Close (not on the main screen)     | menu, dialog, help |
| `y`            | `confirm_yes`            | Yes (not on the main screen)       | dialog             |
| `n`            | `confirm_no`             | No (not on the main screen)        | dialog             |

A command acts on the marked rows if the cursor is on one of them, else on the row under the cursor. Marks end when
another folder is shown. Details are shown beside the list only in a terminal of 100 columns or more.

These keys are fixed:

- In a context menu: `f` change folder, `c` copy URL or clear History, `o` open folder, `p` stop all. A key bound to an
  action in menus comes first.
- In a dialog with fields: `Tab`, `Shift+Tab`, `Up` and `Down` move, `Enter` presses the button that has the keys, else
  the default one, and `Escape` cancels. With a range in the URL, the default of Add is "Add as range".
- In a text field: `Ctrl+u` clears, `Ctrl+v` or a right click pastes.
- In the search: `Enter` keeps what was typed, `Escape` clears it.

Text that is pasted on the main screen adds every URL in it to the folder shown. A click moves the cursor, a right click
opens the menu, and the wheel scrolls the pane under the pointer.

## Changing the keys of the TUI

```toml
[keybindings]
move_down = ["j", "Down"]
quit = ["q"]
```

- An action that is listed gets these keys in place of all its own; `[]` leaves it without a key. The value must be an
  array, or `config.toml` cannot be read.
- A key is one character, where case counts (`"G"`), or a name: `Enter`, `Return`, `Space`, `Tab`, `BackTab`, `Escape`,
  `Esc`, `Backspace`, `Up`, `Down`, `Left`, `Right`, `Home`, `End`, `PageUp`, `PageDown`, `Delete`, `Del`, `Insert`,
  `Ins`, `F1` to `F12`. `Ctrl+` (or `Control+`), `Alt+` and `Shift+` go in front.
- If two actions have one key in the same place, the one whose name comes first in the alphabet keeps it (`pause_all`
  before `quit`). `reload_config` takes on the main screen only a key that is free there.
- In a menu, a dialog and the help, `Escape` closes if nothing else is bound to it there.
- Unknown actions, unknown keys and conflicts are reported in the log (`dwso logs`) and otherwise ignored.

A terminal does not send every combination. dwso logs a warning for a binding of these: `Shift+` with a character (write
the character itself, `"G"`), `Ctrl+i` and `Ctrl+m` (they arrive as `Tab` and `Enter`), `Ctrl` with a digit, a sign or a
capital letter, `Enter` or `Backspace` with a modifier, and `Space` with `Alt` or `Shift`.
