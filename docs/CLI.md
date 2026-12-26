# Command line

`dwso --help` lists the commands and `dwso <command> --help` the flags of one.

## Commands

| Command                                            | Purpose                                        |
|----------------------------------------------------|------------------------------------------------|
| `add`, `batch-add`                                 | Add one URL, or the URLs in a file             |
| `list`, `status`, `history`, `stats`               | Show downloads and completed downloads         |
| `start`, `pause`, `remove`, `start-all`, `pause-all` | Control downloads                            |
| `wait`                                             | Wait for a download; the exit code tells how it ended |
| `modify`, `priority`, `move`                       | Change headers and referrer, priority, order or folder |
| `clear`                                            | Remove downloads by status                     |
| `folder list/show/create/config/delete`            | Manage folders                                 |
| `config get/set/show`                              | Read and change `config.toml` settings         |
| `script list/enable/disable/test/reload`           | Manage [scripts](Script.md)                    |
| `logs`, `debug`                                    | Read the log (`-n`, `-f`, `--level`); diagnostics |
| `export`, `import`                                 | Copy the queue or the configuration to and from a file |
| `bridge install/uninstall/status`                  | Register the [Chrome bridge](Bridge.md)        |
| `daemon ping/status/stop`                          | Talk to a running window, TUI or daemon        |
| `test generate-tasks/reset-queue/reset-config`     | Test utilities                                 |

`folder delete` removes the folder's downloads from the queue as well and prints
how many; files already saved stay on disk. The command line has no undo.

Global flags:

- `--config DIR`: use another config directory
- `--tui`: open the terminal UI instead of the window (only without a
  subcommand; not with `--headless`)
- `--headless`: run the daemon (only without a subcommand)
- `-v/--verbose`: trace-level log; header and referrer values stay hidden
- `-V/--version`

Command output is English in both interface languages.

## Starting the three modes

Without a subcommand, dwso runs as one of three programs for the config
directory:

| Command           | Program |
|-------------------|---------|
| `dwso`            | The window |
| `dwso --tui`      | The terminal UI |
| `dwso --headless` | The daemon, which runs downloads without an interface |

`--tui` together with `--headless` is a usage error (exit code 2). A subcommand
ignores both flags. Each of the three keeps the shell waiting until it ends.

The window and the TUI report a start that fails, such as a `config.toml` that
cannot be parsed (exit code 1) or another dwso that already runs (exit code 4),
on stderr. When they are started without a console, for example from a
shortcut, they show the message in a message box instead. The daemon always
writes to stderr, because a box would stop an unattended start; started without
a console, its message is not shown.

The program file asks Windows not to give it a console of its own. Started from
a shortcut or Explorer, the window and the daemon then have no console window on
Windows 11 24H2 and later. Stop a daemon that was started that way with
`dwso daemon stop`. On older Windows the request is ignored and a console window
opens. For the window it closes as soon as the window exists; for the daemon it
stays open while the daemon runs. `dwsow.exe` starts dwso with the same arguments
and without a console on every version of Windows. The window also detaches from the console of
the shell that started it, so Ctrl+C or closing that terminal does not end it.

## Starting downloads

A new download starts at once only if its folder has `auto_start_downloads`
set. Otherwise it waits with the status Pending until you start it.

The headless daemon starts the pending downloads of such folders when it
launches, again every 30 seconds and whenever a download finishes. It also
resumes downloads that a previous process left running in them. The window and
the TUI do not start pending downloads when they launch. The daemon saves the
queue every 30 seconds; the window saves it after each action you take, when a
download completes and when it ends.

## URL range expansion

A URL containing a numeric range `[start-end]` becomes one download per
number:

```powershell
dwso add "https://example.com/img[9-11].jpg"
# -> img9.jpg, img10.jpg, img11.jpg

dwso add "https://example.com/img[009-011].jpg"
# -> img009.jpg, img010.jpg, img011.jpg (a leading zero keeps the width)
```

This applies to `dwso add`, each line of `dwso batch-add`, a URL pasted into the
TUI main screen, and links that are dropped or pasted into the window. In the
TUI Add Download dialog, `Shift+Enter` expands the range and `Enter` adds the
URL as typed; `Shift+Enter` needs a terminal that reports the Shift modifier of
Enter. In the window's Add dialog, Add takes the URL as typed and Add as range
expands it.

- Only the first `[start-end]` in a URL is expanded.
- A range whose end is below its start, or that would produce more than 1000
  URLs, adds nothing and is reported as skipped.
- When the brackets are part of the real URL, pass `--no-expand`:

```powershell
dwso add --no-expand "https://example.com/archive[1-2].zip"
dwso batch-add --no-expand urls.txt
```

## Running instance

Only one window, TUI or daemon runs per config directory. It serves a named pipe
derived from the directory (`\\.\pipe\dwso-<hash>`, or `DWSO_PIPE`); a second
one prints a message and exits with code 4. This holds while the window is
hidden in the notification area. `dwso daemon stop` ends a window too, whatever
`on_close` says.

Other commands behave according to their kind:

- **Sent to the running instance**, or run on their own without one: `add`,
  `list`, `status`, `start`, `pause`, `remove`, `start-all`, `pause-all`,
  `wait`, `modify`, `priority`, `move`, `config set`,
  `script reload/enable/disable`. This way a command never writes the queue
  file under a running window or TUI.
- **Always run on their own** (read-only): `config get/show`, `logs`,
  `history`, `stats`, `debug`, `script list/test`, `folder list/show`,
  `export`, `bridge`.
- **Refused with code 4 while an instance runs**, because they would race its
  writes: `folder create/config/delete`, `clear`, `batch-add`, `import`,
  `test`.
- **Need a running instance**: `daemon ping/status/stop` and
  `add --immediate`.

Without a running instance, downloads stop when the command exits. So a
standalone `start` needs `--wait`, and a standalone `start-all` exits with
code 5. A standalone `wait` reports a download that is already final
(completed, failed, paused, or unknown) and otherwise exits with code 5 at
once; `--timeout` only applies while an instance runs.

If the pipe exists but its owner is not a usable dwso instance, commands exit
with code 5 instead of running on their own.

## Exit codes

A command returns the same code whether a running instance handled it or it
ran on its own.

| Code | Meaning |
|------|---------|
| 0    | Success |
| 1    | Error (the message is printed on stderr) |
| 2    | Not found (unknown download or folder, or a download removed during `wait`), or a usage error such as an unknown flag |
| 3    | Invalid input (bad URL, bad value) |
| 4    | Another dwso is running for this config directory, or the command is refused while one runs |
| 5    | A running instance is needed but absent or unreachable |
| 6    | `wait`/`start --wait`: the download failed |
| 7    | `wait`/`start --wait`: the download is paused |
| 8    | `wait --timeout` elapsed (with a running instance), or `daemon stop` did not finish |
