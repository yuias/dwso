# GUI mock

Static HTML pages that show how the dwso window should look, and the one file
that holds every colour and size of it. The window is drawn here first; the
program then mirrors these values. The mock shows only what the program does:
every control names the request it sends, or the part of the window that
handles it alone (see "Annotations").

The window is a classic download manager layout in a current style: menu bar and
toolbar, a folder tree on the left, the download list on the right, details and
log below, a status bar. It is meant for daily use: calm neutral surfaces, one
accent, and a status colour for each download state. The default density,
"comfortable", is roomy like the Windows 11 interface (12 px text, 30 px rows, menu
rows of 32 px). A second density, "compact", is dense (22 px rows, 24 px bars) with the
same title bar, menus, text size and colours; the log is read like a terminal and has 18 px lines in
both.

| File | Holds |
| --- | --- |
| `tokens.css` | every colour and size value, with the reason for it |
| `base.css` | the reset, the fonts, the frame of a page, the focus ring |
| `mock.js` | the state table and the code that applies a state from the URL hash |
| `parts.css` | every part in every state, and the layout of the gallery sheets |
| `window.css` | placement of the regions of the main window, no values |
| `index.html`, `gallery.html` | the index of every linked state, and every part in every state |
| `main.html` | the main window with its menus, dialogs and drop feedback |
| `settings.html` | the settings dialog over the main window, every tab, and its two states |

The pages open from the file system: no build step, no server, no network.
`gallery.html` holds the sprite, one `<symbol>` for each icon, and is the source of
every icon. A page cannot `<use>` a symbol from another file when it is opened from
the file system, so a window page copies the symbols it draws from that sprite.
Every token, state and intent is used by a page. `main.html` has its eight
regions and a part that draws each non-default value of `view`, `lower`, `drag`,
`notice`, `dialog`, `menu` and `density`; every value of `dialog` is one dialog
with a close button and a footer with the default button. `settings.html` follows
the program (see "The settings"). The pages use installed fonts, so a machine
without Segoe UI shows the system font.

## Tokens

`tokens.css` has four blocks and only `--name: value;` lines.

- `:root` holds sizes, type and numbers, with no colour. A size that follows the
  density has its value of the default density "comfortable" here.
- `:root[data-theme='dark']` and `:root[data-theme='light']` hold the colours.
  Both blocks have the same names.
- `:root[data-density='compact']` writes again the sizes that differ in the density
  "compact": the heights, paddings and gaps of rows, bars and dialogs, and the
  columns of the list. Every value is
  whole px and at most the one of `:root`, and a control still fits in the bar or
  pane that holds it, in both densities. The title bar, menus, text sizes, the
  lines of the log and colours are not in it.

Colours are `oklch(L C H)`, or `oklch(L C H / A)` for the translucent tokens
(`hover`, `press`, `scrim`, the shadows), and stay inside sRGB. Sizes are whole px.
A shadow is one layer, `<x>px <y>px <blur>px oklch(...)`, with no backdrop blur,
because the program cannot draw one.

Colour roles:

| Role | Tokens |
| --- | --- |
| Surfaces, darkest to the one on top | `frame`, `field` (list, log, fields), `surface` (tree, lower pane), `chrome` (menu bar, toolbar, summary line, status bar), `well` (dialog cards), `popup`, `control` (button face) |
| Lines | `line` (separators), `border` (popups, buttons), `input-border` (fields, selects, check boxes), `scrollbar`, `progress-track` |
| Text | `text`, `muted` (secondary text and placeholders), `faint` (disabled text only) |
| Accent | `accent`, `accent-text`, `on-accent` |
| Download status | `status-pending`, `status-downloading`, `status-paused`, `status-completed`, `status-error`, `status-deleted` |
| Log levels | `log-info`, `log-warn`, `log-error` |
| Messages | `error` (a rejected field, an error notice), `error-soft` (fill behind error text) |
| States | `hover`, `press`, `selected`, `drop-target`, `scrim` |
| Shadows | `shadow-popup`, `shadow-dialog` |

### States of a row

Hover is a translucent neutral overlay (`hover`, `press`). A selected row has an
opaque tinted fill (`selected`) and an edge bar of `--selection-bar` in the accent,
so it never looks like hover. A selected row draws no hover or press overlay.
The folder row under a drag is an opaque fill (`drop-target`) with a dashed accent
outline of `--focus-ring`; a drag over the list is a dashed accent outline around the
list. The dashes tell a drop target from the solid focus ring.

### Contrast

These hold in both themes, against every surface the colour is drawn
on, including the hover, press and drop fills:

- Text (`text`, `muted`, `accent-text`, the status, log and error colours, and
  `on-accent` on `accent`): 4.5:1. For `text`, `muted` and `accent-text` this
  includes the hover and press fills, except `muted` and `accent-text` on the
  pressed face of a button, which carries its label in `text`. The status, log
  and error colours count where they are drawn: the list, the panes,
  menus, dialog cards and selected rows, not buttons or folder rows.
- Graphics (the accent, `input-border`, `scrollbar`, the progress fill against
  `progress-track`): 3:1.
- `faint` is for disabled text only. It is held at 3:1 and is never used for
  anything that must be read; placeholders use `muted`.
- Status colours are 0.08 apart in OKLab from each other, and so are the log
  levels. A status also has its own icon shape, so colour is not the only cue.
- `selected` differs from the hover fill and from the plain row, and the hover
  and press fills differ from the plain surface.

## Fonts

The interface font is `Segoe UI` with `Yu Gothic UI` for Japanese; the log is
`Consolas` with `MS Gothic`. `base.css` reads them through `local()` names, so
the pages use the installed fonts and no font file is committed. A page on a
machine without them falls back to the system font.

## States in the URL hash

`mock.js` reads the hash, for example `main.html#theme=light&dialog=add`, and sets
one `data-<key>` attribute on `<html>` for each key of its table. The table is the
`STATES` object in `mock.js`: valid JSON, one key per line, with the first value of
a key as its default. A key or value that is not listed falls back to the default.
Pressing `T` on any page switches the theme.

A part of a page that belongs to some states carries
`data-when-<key>="<value> [<value> ...]"`; a part that every other state shows
carries `data-unless-<key>="<value> ..."`. `mock.js` sets `hidden` on a part whose
conditions do not all hold. A row that is selected only in some states carries
`data-select-<key>="<value> ..."`, and `mock.js` sets `aria-selected` on it then
(the dialogs for several items show three selected rows). Styles may also follow the attributes of `<html>`, for
example `:root[data-drag='row'] .folder-row`.

| Page | Key | Values (the first is the default) |
| --- | --- | --- |
| every page | `theme` | `dark`, `light` |
| every page | `density` | `comfortable`, `compact` |
| `main.html` | `view` | `folder`, `history`, `empty` |
| | `lower` | `shown`, `details`, `log`, `hidden` |
| | `drag` | `none`, `row`, `list` |
| | `dialog` | `none`, `add`, `add-range`, `preview`, `preview-loading`, `preview-failed`, `edit`, `edit-many`, `delete`, `delete-folder-tasks`, `close-ask`, `shortcuts`, `about` |
| | `menu` | `none`, `file`, `edit`, `view`, `run`, `help`, `row`, `folder`, `history` |
| | `notice` | `none`, `info`, `error` |
| `settings.html` | `tab` | `general`, `downloads`, `scripts`, `folders`, `appearance` |
| | `state` | `normal`, `error`, `delete-folder` |

`index.html` links every page in both themes, every non-default value of every
key of the page, for example `href="main.html#theme=dark&dialog=add"`, and the
default state of every page with `density=compact`. There is one such link for
each, every link points to a page that exists, and none combines
`density=compact` with another non-default state.

## Rendering

`tools/render_mock.ps1` renders every link of `index.html` with a headless Microsoft
Edge or Google Chrome, at 1120 by 700 and a scale of 2, into
`build/look/mock/<page>__<state>.png`, for example `main__theme-dark_view-history.png`;
`-Only <regular expression>` renders some of them. The browser gets a profile of its own
below `build/look`, which the script removes, and reaches no host.

`tools/compare_look.ps1` runs it, builds `dwso_ui_trial`, lets that draw the states of
the main window that the program has, from the sample data of `main.html`
(`dwso_ui_trial --shots <directory> [--dpi <dpi>]`), and writes
`build/look/compare.html`. The page opens from the file system, shows the two pictures
of each state side by side and names the states that the program has no picture of.
Text, weight, antialiasing, icons and shadows are judged there by eye; no program
compares the pictures. Both scripts need PowerShell 7.

## The main window

`main.html` draws the window at its default size: the title bar with the menus in it and the toolbar on top,
the folder tree on the left over the full height, then the summary line, the
list and, below a splitter, the details and the log side by side, and the status
bar. It is one page whose states switch parts with `data-when-*` and
`data-unless-*`: the `view` (folder, History, empty) changes the tree selection,
toolbar, summary line, list, details, log and status bar together; `drag` shows the
drop target (a folder row, or the list) and names the folder in the status bar;
`notice` shows a message in the status bar.

The program draws the title bar itself: the icon, the menus, a part that moves the
window, and the three buttons, which Windows still treats as its own.
The page shows a window in use. In one that is not, and under a dialog, the menus
have the colour `faint`; a dialog and its scrim stay below the bar. A maximised
window shows `restore` in place of `maximise`.

`lower` names the pane or panes of the lower area that stay: `shown` is details and
log side by side, `details` and `log` one pane over the full width, `hidden` neither,
and then the list takes the height. Each pane has its own close button, and the
View menu has one checked item for each.

`menu` opens one of the menus: five of the menu bar (each is anchored to its bar
item, which shows the open state) and three context menus at the pointer (the
row, a folder and History). The menus hold only what the content table lists, each
with its key from the Keyboard section; an item that cannot apply to the selection is
drawn disabled (the selected row is the last one, so Move down and Move to bottom
are). The row menu shows the submenu of Change folder open.

`dialog` shows one dialog over a scrim. A dialog is one surface: a title with a
close button, fields on one left edge with the label above, and the actions at the
bottom right. A long URL is cut with an ellipsis. Where data is lost for good
(deleting a folder in the settings, quitting while downloads run) the default button,
drawn as the primary one, is Cancel; deleting selected items or all items of a folder
can be undone, so Delete is the default there.

The sample data is what the program would show, so a number can be checked:

- Three folders in the order of their names (a plain string order, so `default`
  comes last). One folder downloads at a time, so all rows with
  the status Downloading are in it. The tree shows the number of queued items.
- A folder list holds queued items only: Pending, Downloading, Paused and Error.
  Finished items leave it. The History view holds what the program stores there,
  Completed and Deleted items of this session, in the order they were added.
- Elapsed has a value for Downloading and Completed items. Remaining and speed
  have one for Downloading items only, and speed is the average since the start.
  Every other cell shows a dash. A
  download that was never started has no size and so no percentage.
- Sizes and speeds are in binary units (`412.70 MB`, `1.7 MB/s`), and elapsed and
  remaining time are written `h:mm:ss` (`0:15:44`) everywhere in the window, not in
  forms such as `15m 44s`. A row is consistent: speed is downloaded divided by elapsed,
  remaining is what is left divided by that speed. The speed in the status bar is
  the sum of the rows, and its limit is the number in the toolbar.
- Log lines and error texts are the ones the program writes, the advice for an
  error included. Response headers are never logged. Masked header values
  read `<redacted>`.
- The log fills whole rows: the box of its lines is a whole number of rows high, and
  a log that fills it hangs from the bottom of the pane with what is left, less than a
  row, above it. A shorter log starts under the title. The sample shows the last 12 of
  its 14 lines in the default density and the last 9 in the compact one, and its scrollbar
  thumb is that share, in the height of the box of the lines. The error text of the details wraps in a box that grows with it, and the pane
  scrolls when it is too low.
- The summary line, the tree and the status bar agree with the rows. The undo count
  is the number of deletions that can be undone; deleting several items at once
  counts as one.

## The settings

`settings.html` draws the settings dialog over the main window in its default
state (the window behind it is a copy of the one of `main.html` without menus). The
dialog has one size on every tab, so the Folders tab, the tallest, fits in both
densities. A form row is a label column and a control column; the label column has
one width, so the controls of a tab share a left edge, and the labels are the
program's own texts. A control fits the type of its field: a check box, a number
box, a text field or a select. Cancel and OK are at the bottom right, Reload config
at the bottom left.

| Tab | Holds |
| --- | --- |
| General | language, skip download preview, and what the window does on close |
| Downloads | default directory, the three limits, retry count, user agent, referrer policy |
| Scripts | the switch, the script files with their state, Reload scripts |
| Folders | the folder list with New and Delete, and the editor of the selected folder |
| Appearance | theme, density, and the font and size of the interface and of the log |

`on_close` is on General: it is what the application does when its window is closed,
which belongs with language and the preview, and not to how the window looks. Where
the window looks is on Appearance.

A field that needs a restart carries a `*` after its label. The tab says it once, at
the bottom (`* Restart required`); a tab without such a field has no line. The
fields are those whose change needs a restart.

The Folders tab shows a folder's own values and the application's. A field that the
folder may take from the application (max concurrent, user agent, referrer policy)
shows the value it has, muted, with `Inherited` at the right edge; once the folder
sets its own value, the same place holds an `Inherit` button that goes back. Scripts
is a select of `Inherited`, `Enabled` and `Disabled`. Only `Enabled` shows the script
files, in a list of check boxes that scrolls after three rows: an inherited folder
takes every file as the application has it. The default folder has a locked name and a locked Delete
button. The headers of a folder are listed and cannot be edited. New and Delete act
at once and not through OK, as the commands behind them do.

`state=error` is the first command of the draft that the program refuses, shown at
its field with the program's text, and the tab that holds the field is marked.
`state=delete-folder` asks before the folder is removed from the settings. The
command deletes the folder's downloads first (as one batch that moves to History and
that Undo restores to `default`) and then the entry of `config.toml`; files already
saved stay on disk, and the dialog says that. Cancel is the default button, because
Undo does not bring the folder itself back.

A row carries the name of its field (`data-field`, `data-folder-field`, and
`data-gui-field` for a `[gui]` key). The control and label of each field, the
restart marks, the tab of each application field (the one that the text interface
shows it on) and the texts of the error and of the confirmation are those of the
program.

## Showing a state in the gallery

A part draws its state from the real pseudo-class (`:hover`, `:active`,
`:focus-visible`) and from `data-force="hover|press|focus"` in the same selector
list, so the gallery shows a state without a pointer and the two cannot differ.
Selected is `aria-selected="true"`, an open menu or select is `aria-expanded="true"`,
a checked box is `aria-checked="true"`, disabled is `disabled` or
`aria-disabled="true"`, a rejected field is `aria-invalid="true"`, and a drag target
is `data-drop`. A status is `data-status="<name>"` on the row or the icon.

Hover and press are the translucent tokens laid over the part's own fill (a gradient
layer over its background colour, or a plain background on a part that has none).
Where two states would look alike on a fill, the press state also changes the border
colour; the primary button, whose fill is the accent, shows hover and press as an
inner ring of the ink colour (one line, then two) and moves its focus ring outside.

## The literal rule

Only `tokens.css` holds a value.

- Any other stylesheet has no colour (`#hex`, `rgb(`, `hsl(`, `oklch(`, `oklab(`,
  `lab(`, `lch(`, `color(`) and no `<n>px` value. Sizes are `var()` or `calc()` over
  `var()`.
- A page writes px only inside a `style` attribute, and only for content geometry:
  `left`, `top`, `right`, `bottom`, `width`, `height`, and local variables named
  `--x-*`. A page has no colour literal either; icons use `currentColor`.
- Every `var()` names a token or a local `--x-*` variable, and every token is read by
  some stylesheet, page or script.
- Links, fonts and scripts are relative files: no CDN, no web font, no module script,
  no `fetch`.

## Annotations

Every control of a page (`main.html`, `settings.html`) says what it does:

- `data-intent="<name> [<name> ...]"` names the request or requests the control sends
  to the core, in `snake_case`, as the variants of `Intent` are named: for example
  `toggle`, `delete_folder_tasks`, `set_max_concurrent`. A control may send different
  ones by state.
- `data-ui="<role>"` marks behaviour that stays in the window. The roles are
  `menu`, `dialog`, `tab`, `field`, `check`, `choice`, `selection`, `splitter`,
  `scroll`, `view`, `copy`, `close` and `window` (a button of the title bar).

A control is every `<button>`, `<input>`, `<select>` and `<textarea>`, and every
element of the classes `menu-bar-item`, `menu-item`, `folder-row`, `list-row`,
`tab`, `splitter`, `check` and `column-edge`. The check box is a `check` element with
`role="checkbox"` and not a native input, so that the box and its mark follow the
tokens; the same holds for the select (a `button`) and the number box (an `input`). The gallery (`<body data-page="gallery">`) shows samples and needs no
annotation; its controls do not count as the control of an intent.

The other way round, every intent has a control, except `focus`, which is sent
when the selection changes. The Add button of the Add dialog sends
`add`, or `preview` first when the preview setting is on, so it names both.
