# GUI mock

Static HTML pages that show how the dwso window should look, and the one file
that holds every colour and size of it. The window is drawn here first; the
program then mirrors these values. The mock shows only what the program does:
every control names the request it sends, or the part of the window that
handles it alone (see "Annotations").

The window is a classic download manager layout in a current style: menu bar and
toolbar, a folder tree on the left, the download list on the right, details and
log below, a status bar. It is dense (12 px text, 22 px rows) and is meant for
daily use: calm neutral surfaces, one accent, and a status colour for each
download state.

| File | Holds |
| --- | --- |
| `tokens.css` | every colour and size value, with the reason for it |
| `base.css` | the reset, the fonts, the frame of a page, the focus ring |
| `mock.js` | the state table and the code that applies a state from the URL hash |
| `parts.css` | every part in every state (not written yet) |
| `window.css` | placement of the regions of a page, no values (not written yet) |
| `index.html`, `gallery.html`, `main.html`, `settings.html` | the pages (not written yet) |

The pages open from the file system: no build step, no server, no network.
`crates/dwso/tests/gui_mock.rs` checks the files as text, with no browser and no
fonts. What no page uses yet is listed in the `PENDING_*` lists at the top of that
test. A listed item must be unused and an unlisted item must be used, so the lists
only shrink as pages are added.

## Tokens

`tokens.css` has three blocks and only `--name: value;` lines.

- `:root` holds sizes, type and numbers, with no colour.
- `:root[data-theme='dark']` and `:root[data-theme='light']` hold the colours.
  Both blocks have the same names.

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
The folder row under a drag is an opaque fill (`drop-target`) with an accent
outline of `--focus-ring`; a drag over the list is an accent outline around the
list.

### Contrast

The test checks these in both themes, against every surface the colour is drawn
on, including the hover, press and drop fills:

- Text (`text`, `muted`, `accent-text`, the status, log and error colours, and
  `on-accent` on `accent`): 4.5:1. `text`, `muted` and `accent-text` are checked
  on the hover and press fills too, except `muted` and `accent-text` on the
  pressed face of a button, which carries its label in `text`. The status, log
  and error colours are checked where they are drawn: the list, the panes,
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
conditions do not all hold. Styles may also follow the attributes of `<html>`, for
example `:root[data-drag='row'] .folder-row`.

| Page | Key | Values (the first is the default) |
| --- | --- | --- |
| every page | `theme` | `dark`, `light` |
| `main.html` | `view` | `folder`, `history`, `empty` |
| | `lower` | `shown`, `hidden` |
| | `drag` | `none`, `row`, `list` |
| | `dialog` | `none`, `add`, `add-range`, `preview`, `preview-loading`, `preview-failed`, `edit`, `edit-many`, `delete`, `delete-folder-tasks`, `close-ask`, `shortcuts`, `about` |
| | `menu` | `none`, `file`, `edit`, `view`, `run`, `help`, `row`, `folder`, `history` |
| | `notice` | `none`, `info`, `error` |
| `settings.html` | `tab` | `general`, `downloads`, `scripts`, `folders`, `appearance` |
| | `state` | `normal`, `error`, `delete-folder` |

`index.html` links every page in both themes and every non-default value of every
key, for example `href="main.html#theme=dark&dialog=add"`. The test requires one
such link for each, and requires that a link points to a page that exists.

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
  `scroll`, `view`, `copy` and `close`.

A control is every `<button>`, `<input>`, `<select>` and `<textarea>`, and every
element whose class is in `CONTROL_CLASSES` in the test (`menu-bar-item`,
`menu-item`, `folder-row`, `list-row`, `tab`, `splitter`). A new interactive class is
added there. The gallery (`<body data-page="gallery">`) shows samples and needs no
annotation; its controls do not count as the control of an intent.

The other direction is checked too: every intent has a control, or is in
`NO_CONTROL` in the test with the reason. `focus` is sent when the selection
changes, and `preview` by the Add dialog after Add, so neither has a control of its
own.
