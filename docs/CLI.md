# Command line

`dwso --help` lists the commands, and `dwso <command> --help` the options of one. Output is in English, also when the
interface is Japanese.

Where a command asks for a folder, its name and its key in `config.toml` both work. `folder create` takes the name of
the new folder. An option value or argument cannot begin with `-` (a negative number excepted), also after `=`, and
`--` is not known; write a file name of that kind as `./-name`.

## Commands beside a running dwso

A window, TUI or daemon of the same config directory changes what a command does.

| Commands                                                           | With a running dwso | Without one      |
| ------------------------------------------------------------------ | ------------------- | ---------------- |
| `add`, `list`, `status`, `start`, `pause`, `remove`, `start-all`,  | Sent to it          | Run on their own |
| `pause-all`, `wait`, `modify`, `priority`, `move`, `config set`,   |                     |                  |
| `script enable`, `script disable`, `script reload`                 |                     |                  |
| `config get`, `config show`, `folder list`, `folder show`, `logs`, | Read the files      | The same         |
| `export`, `history`, `stats`, `debug`, `script list`,              |                     |                  |
| `script test`, `bridge`, `help`                                    |                     |                  |
| `batch-add`, `clear`, `import`, `test`, `folder create`,           | Refused (exit 4)    | Run on their own |
| `folder config`, `folder delete`                                   |                     |                  |
| `daemon ping`, `daemon status`, `daemon stop`                      | Sent to it          | Exit 5           |

Without a running dwso, a command ends when its work is done, so only `start --wait` downloads:

- `add` only queues, also in a folder that starts its downloads.
- `wait` answers for a download that has failed or is paused. A completed one has left the queue and is reported as
  removed (exit code 2).
- `script reload` has nothing to do.

Commands that change files and run on their own wait up to 10 s for each other, then end with exit code 4; a start of
the window, TUI or daemon waits the same way. A `start --wait` that runs on its own holds the others off until its
download ends.

## Which downloads start by themselves

A new download starts at once if its folder has `auto_start_downloads` set, or with `add --immediate`. The daemon also
starts the Pending downloads of such folders when it starts, when a download ends and every 30 s, and it resumes those
that were interrupted in them. The window and the TUI start nothing when they are opened.

After five downloads from one host have failed in a row, dwso refuses to start another from it for 60 s
(`Circuit breaker open`).

## URL ranges

`add` and `batch-add` turn the first `[start-end]` of a URL into one download for each number; a leading zero keeps the
width. A range that ends below its start or gives more than 1000 URLs adds nothing. Use `--no-expand` for brackets that
belong to the URL.

```powershell
dwso add "https://example.com/img[009-011].jpg"   # img009.jpg, img010.jpg, img011.jpg
```

## Notes on single commands

- `remove` leaves the downloaded file on disk.
- `priority` stores its number, but nothing uses it. Change the order with `move`.
- `logs` reads only the newest log file.
- `history` lists completed downloads; `--today` means the local day.
- Header values that look like credentials are shown as `<redacted>`, except with `status --show-secrets`. Exported
  files contain them.
- `debug validate-config` and `debug check-queue` end with exit code 1 when they find a problem.

## Exit codes

A command returns the same code whether a running dwso answered it or it ran on its own.

| Code | Meaning                                                                                    |
| ---- | ------------------------------------------------------------------------------------------ |
| 0    | Success                                                                                    |
| 1    | Error; the message is on stderr                                                            |
| 2    | Not found (also a download removed during `wait`), or a wrong command line                 |
| 3    | Invalid input, such as a bad URL or value                                                  |
| 4    | Another dwso runs or is working on this config directory, or the command is refused for it |
| 5    | A running dwso is needed and absent, or cannot be reached                                  |
| 6    | `wait`, `start --wait`: the download failed                                                |
| 7    | `wait`, `start --wait`: the download is paused                                             |
| 8    | `wait --timeout` ran out, or `daemon stop` did not finish in time                          |
