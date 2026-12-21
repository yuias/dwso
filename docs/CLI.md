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
| `daemon ping/status/stop`                          | Talk to a running TUI or daemon                |
| `test generate-tasks/reset-queue/reset-config`     | Test utilities                                 |

`folder delete` removes the folder's downloads from the queue as well and prints
how many; files already saved stay on disk. The command line has no undo.

Global flags:

- `--config DIR`: use another config directory
- `--headless`: run the daemon (only without a subcommand)
- `-v/--verbose`: trace-level log; header and referrer values stay hidden
- `-V/--version`

Command output is English in both interface languages.

## Starting downloads

A new download starts at once only if its folder has `auto_start_downloads`
set. Otherwise it waits with the status Pending until you start it.

The headless daemon starts the pending downloads of such folders when it
launches, again every 30 seconds and whenever a download finishes. It also
resumes downloads that a previous process left running in them. The TUI does
not start pending downloads when it launches. Both save the queue every 30
seconds.

## URL range expansion

A URL containing a numeric range `[start-end]` becomes one download per
number:

```powershell
dwso add "https://example.com/img[9-11].jpg"
# -> img9.jpg, img10.jpg, img11.jpg

dwso add "https://example.com/img[009-011].jpg"
# -> img009.jpg, img010.jpg, img011.jpg (a leading zero keeps the width)
```

This applies to `dwso add`, each line of `dwso batch-add`, and a URL pasted
into the TUI main screen. In the TUI Add Download dialog, `Shift+Enter`
expands the range and `Enter` adds the URL as typed; `Shift+Enter` needs a
terminal that reports the Shift modifier of Enter.

- Only the first `[start-end]` in a URL is expanded.
- A range whose end is below its start, or that would produce more than 1000
  URLs, adds nothing and is reported as skipped.
- When the brackets are part of the real URL, pass `--no-expand`:

```powershell
dwso add --no-expand "https://example.com/archive[1-2].zip"
dwso batch-add --no-expand urls.txt
```

## Running instance

Only one TUI or daemon runs per config directory. It serves a named pipe
derived from the directory (`\\.\pipe\dwso-<hash>`, or `DWSO_PIPE`); a second
one exits with code 4.

Other commands behave according to their kind:

- **Sent to the running instance**, or run on their own without one: `add`,
  `list`, `status`, `start`, `pause`, `remove`, `start-all`, `pause-all`,
  `wait`, `modify`, `priority`, `move`, `config set`,
  `script reload/enable/disable`. This way a command never writes the queue
  file under a running TUI.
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
