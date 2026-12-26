# Configuration

The [README](../README.md#where-it-lives) explains how the config directory is
found.

## Files

| File in the config directory        | Content |
|-------------------------------------|---------|
| `config.toml`                       | Settings and folders |
| `queue.json`                        | Downloads that are not finished |
| `gui-state.json`                    | What the window remembers, see [The window](#the-window) |
| `logs/app-YYYY-MM-DD.jsonl`         | Application log, one file per UTC day |
| `logs/completed-YYYYMMDD.jsonl`     | One line per completed or failed download |
| `scripts/*.js`                      | [Scripts](Script.md) |
| `locales/<lang>.toml`               | [Message overrides](i18n.md) |

## Changing settings

`examples/config.example.toml` lists every setting with its default. Keys that
are left out keep their default, and unknown keys are ignored without a
warning. `dwso config show` prints the configuration as dwso read it.

Most settings are read at startup; the TUI marks the ones that need a restart,
and the window names them after you save. The download limits apply while dwso runs when they are changed in the
window, in the TUI or, for the application-wide ones, with `dwso config set`. A
lowered limit stops no running download; no new one starts until fewer run than
the limit allows. `R` on a TUI Settings tab, and Reload config in the window's
Settings (available while the settings have no unsaved changes), reload
`config.toml` while no download is active. The language applies at once.

## The window

The `[gui]` table sets the look of the window and what closing it does. The TUI
ignores it. `general.theme` is a setting of the TUI only: the window never reads
it and takes its theme from `gui.theme`, and the TUI has one palette, which every
value of `general.theme` gives.

| Key | Values | Default |
|-----|--------|---------|
| `theme` | `system` (follow Windows), `light`, `dark` | `system` |
| `density` | `comfortable` (roomy rows and bars), `compact` (denser; the title bar and the menus stay the same) | `comfortable` |
| `on_close` | `exit`, `ask` (asks while downloads run), `tray` (keeps running with an icon) | `exit` |
| `font_family` | A font family; empty is the Windows message font | empty |
| `font_size` | Size of normal text in logical pixels at 100 % scaling, 8 to 32 | 13 |
| `log_font_family` | A font family; empty is Consolas | empty |
| `log_font_size` | Size of the text in the log, 8 to 32 | 12 |

The window applies a change at once, after OK in Settings, after a reload of
the file and after `dwso config set gui.<key> <value>`. A value in the file that
is not one of the choices gives the default, and a size outside the range gives
the nearest size; both are logged as warnings and neither stops dwso from
starting. `dwso config set` refuses such values.

With `on_close = "ask"`, closing the window or choosing File > Quit asks first
while a download is in flight, and quits at once when none is. With
`on_close = "tray"`, dwso keeps an icon in the notification area for as long as
it runs. Closing the window hides it; the downloads, the control pipe and the
browser extension go on. A click on the icon opens the window again, and a
right click shows Open dwso, Resume all, Pause all and Quit. File > Quit and
Ctrl+Q quit even then. If Windows has no place for the icon, closing the window
behaves as `ask` does, so that dwso is never left running out of reach. Starting
dwso again while it sits in the notification area reports that it is already
running and exits with code 4. A request to quit through the control pipe, and
Windows ending the session, quit under every setting without asking.

The window remembers its size (but not its position), whether it was maximised,
the sizes of the panes and columns, and which of the details and the log are
shown. It writes them to `gui-state.json` when it ends normally, and reads them
at the next start. A file that cannot be read gives the defaults and a warning in
the log, and a size that is too large for the screen gives a smaller window.
Delete the file to get the default layout. The file is not part of
`config.toml`, and the TUI ignores it.

A dwso that predates this table does not keep it: it drops `[gui]` the next time
it saves `config.toml`.

## Files that cannot be read

If `config.toml` or `queue.json` cannot be parsed, dwso prints the error with
the file and, for `config.toml`, the line. The window and the TUI then exit with
code 1, so you never work on defaults without noticing; the window shows the
message in a message box when it was started without a console. The daemon and the read-only
commands run with the defaults and an empty queue, but refuse every change
that would save over the broken file. `dwso import config` and
`dwso test reset-config` replace `config.toml` even when it is broken.

## Replacing the configuration

`dwso import config --input FILE` and `dwso test reset-config` replace the
whole `config.toml`. Both are refused while a window, TUI or daemon runs.

Queued downloads refer to their folder by its key, so the folder named
`default` must survive the replacement. `--default-folder` controls this:

- `keep` (default): the current `default` folder, key and settings, is carried
  into the new configuration, replacing any `default` folder or same-key
  folder in the new content. The command prints `Default folder: kept <key>`.
- `replace`: the new content is written as is. If it has no `default` folder,
  the next start creates one under a new key, and queued downloads of the old
  one lose their folder. The command prints `Default folder: replaced`.

When the current `config.toml` does not load, there is nothing to keep and
`keep` behaves like `replace`, which the command reports. The merged result is
validated before it is written; for example, keeping a folder with
`scripts_enabled = true` fails when the new content turns scripts off.

## Timeouts, proxies and redirects

- `[network] connect_timeout_secs` (default 30) limits connecting to the
  server.
- `[network] request_timeout_secs` (default 300) limits one request, from
  connecting to the last byte. A transfer cut off by it counts as a failed
  attempt, so raise it for large files.
- `[scripts] timeout_secs` (default 30) limits each script load and each
  handler call.
- 0 means no limit for each of these.
- Proxies come from the `HTTP_PROXY`, `HTTPS_PROXY`, `ALL_PROXY` and
  `NO_PROXY` environment variables; `config.toml` has no proxy setting.
- Up to 10 redirects are followed.

## Environment variables

| Variable | Effect |
|----------|--------|
| `DWSO_CONFIG_DIR` | Config directory, if it exists |
| `DWSO_PIPE` | Control pipe name of the form `\\.\pipe\<name>` instead of the one derived from the config directory; any other form is an error |
| `DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE` | Lets a bridge request choose the pipe; see the [bridge reference](Bridge.md) |
