# dwso

dwso is a download manager for Windows. It has a terminal UI, a command-line
interface, and a headless mode that runs downloads in the background. Each
download folder has its own queue, and downloads are limited per application,
per folder, and by the number of folders active at once. Interrupted downloads
resume when the server supports range requests, failed downloads are retried
with increasing delays, and repeated failures of one host pause further
attempts to it. JavaScript scripts can change requests and rename or move
finished files. A URL containing `[1-10]` is expanded into ten downloads. Key
bindings can be changed, and the interface is available in English and
Japanese.

## Install

Download `dwso-<version>-<hash>.zip` from the Releases page and extract it. It
contains:

- `dwso.exe` and `dwso-bridge.exe` (keep them in one directory)
- `docs/`: keybindings, scripting and language guides
- `examples/`: `config.example.toml` and example scripts
- `locales/`: message files, templates for [message overrides](docs/i18n.md#overriding-messages)
- `chrome-extension/`: the Chrome extension for the [bridge](#chrome-bridge)

The archive has no `config` directory. If you create one next to `dwso.exe`,
dwso uses it as its config directory (portable install).

## Build

Requirements: Windows with the MSVC toolchain, and a Rust toolchain that
supports edition 2024.

```powershell
cargo build --release --workspace
target\release\dwso.exe --version
```

This builds `dwso.exe` and `dwso-bridge.exe`. The first build downloads a
prebuilt V8 static library (rusty_v8) from GitHub releases through the build
script of the `v8` crate, so it needs network access. `.cargo/config.toml`
sets `AWS_LC_SYS_PREBUILT_NASM` so that building the TLS library does not
need NASM.

If the prebuilt library cannot be downloaded, V8 can be built from source:
open an x64 Visual Studio developer shell, which provides clang, the MSVC
libraries and the Windows SDK, and set `V8_FROM_SOURCE=1`:

```powershell
Import-Module VSSetup
$vs = Get-VSSetupInstance | Select-Object -First 1
Enter-VsDevShell -VsInstallPath $vs.InstallationPath -DevCmdArguments '-arch=x64 -host_arch=x64'
$env:V8_FROM_SOURCE = '1'
cargo build --release --workspace
```

This takes much longer than the default build and is only a fallback.

`tools/build-release.ps1` builds in release mode and writes
`dist/dwso-<version>-<git hash>.zip` with the contents listed under
[Install](#install). `-SkipBuild` packages the binaries that already exist, and
`-OutputDir` changes the directory of the archive (default `dist`). The
extension's `manifest.json` in the archive gets the same version as the
programs, which is set once in the workspace `Cargo.toml`.

## Usage

### TUI

```powershell
dwso
```

Press `?` for the list of keys. `a` adds a download, `s` starts or pauses the
selected one, `x` opens the settings, `q` quits. Pasting a URL into the main
screen adds it. The [Keybindings guide](docs/Keybindings.md) lists every key
and explains how to change them. The TUI needs a terminal that supports ANSI
escape sequences, such as Windows Terminal.

A new download starts at once only if its folder has `auto_start_downloads`
set. Otherwise it waits with the status Pending until you start it. The TUI
does not start pending downloads by itself when it launches; the daemon does.

In the Add Download dialog, `Enter` adds the URL as typed and `Shift+Enter`
expands a `[start-end]` range. `Shift+Enter` needs a terminal that reports the
Shift modifier of Enter.

### Headless daemon

```powershell
dwso --headless
```

The daemon runs without a UI. It starts the pending downloads of folders with
`auto_start_downloads`, checks again every 30 seconds and whenever a download
finishes, resumes downloads that a previous process left running in such
folders, and saves the queue every 30 seconds. Stop it with Ctrl+C or
`dwso daemon stop`.

### Command line

```powershell
dwso add https://example.com/file.zip
dwso list --status pending,downloading
dwso start <id> --wait
dwso status <id>
```

`dwso --help` lists the commands and `dwso <command> --help` the flags of one.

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
| `script list/enable/disable/test/reload`           | Manage [scripts](docs/Script.md)               |
| `logs`, `debug`                                    | Read the log (`-n`, `-f`, `--level`); diagnostics |
| `export`, `import`                                 | Copy the queue or the configuration to and from a file |
| `bridge install/uninstall/status`                  | Register the Chrome bridge                     |
| `daemon ping/status/stop`                          | Talk to a running TUI or daemon                |
| `test generate-tasks/reset-queue/reset-config`     | Test utilities                                 |

Global flags: `--config DIR` (use another config directory), `--headless`
(only without a subcommand), `-v/--verbose` (trace-level log, with the command
line logged and header and referrer values hidden), `-V/--version`. The
command output is English in both interface languages.

### URL range expansion

A URL containing a numeric range `[start-end]` is expanded into one download
per number when it is added (`dwso add`, each line of `dwso batch-add`,
`Shift+Enter` in the TUI add dialog, and a URL pasted into the TUI main
screen):

```powershell
dwso add "https://example.com/img[9-11].jpg"
# -> img9.jpg, img10.jpg, img11.jpg

dwso add "https://example.com/img[009-011].jpg"
# -> img009.jpg, img010.jpg, img011.jpg (a leading zero keeps the width)
```

- Only the first `[start-end]` in a URL is expanded.
- A range whose end is below its start, or that would produce more than 1000
  URLs, adds nothing, and the add is reported as skipped.
- When the brackets are part of the real URL, pass `--no-expand` to `add` or
  `batch-add` to take each URL literally:

```powershell
dwso add --no-expand "https://example.com/archive[1-2].zip"
dwso batch-add --no-expand urls.txt
```

### One instance per config directory

The TUI and the daemon each serve a named pipe whose name is derived from the
config directory (`\\.\pipe\dwso-<hash>`). Only one of them can run per config
directory; a second one exits with code 4 and the message `dwso is already
running (pid N) for this config directory`. Set `DWSO_PIPE` to a pipe name of
the form `\\.\pipe\<name>` to use another pipe, for example in tests. A value
of another form is an error, not ignored.

Every other command first checks for a running instance:

- Commands that work on downloads (`add`, `list`, `status`, `start`, `pause`,
  `remove`, `start-all`, `pause-all`, `wait`, `modify`, `priority`, `move`,
  `config set`, `script reload/enable/disable`) are sent to the running
  instance, so a CLI never writes the queue file under a running TUI. Without
  an instance they run on their own. A standalone `start` needs `--wait` and
  a standalone `start-all` is not possible, because the downloads would stop
  when the command exits; both exit with code 5. A standalone `wait` reports
  a download that is already final (completed, failed, paused, or unknown)
  and otherwise exits with code 5 at once, because nothing can change the
  download without a running instance; `--timeout` only applies while one
  runs. `add --immediate` needs a running instance.
- Read-only commands (`config get/show`, `logs`, `history`, `stats`, `debug`,
  `script list/test`, `folder list/show`, `export`, `bridge`) always run on
  their own.
- Commands that would race the running instance's own writes are refused with
  exit code 4 while it runs: `folder create/config/delete`, `clear`,
  `batch-add`, `import`, `test`. Stop the instance first.
- `daemon ping/status/stop` need a running instance and exit with code 5
  without one. If the pipe exists but its owner is not a usable dwso instance,
  the command exits with code 5 and does not fall back to running on its own.

### Exit codes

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

A command returns the same code whether a running instance handled it or it ran
on its own.

## Configuration

### Where it lives

The config directory is the first of these that applies:

1. `--config DIR`, created if missing
2. the `DWSO_CONFIG_DIR` environment variable, if that directory exists
3. a `config` directory next to `dwso.exe`, if it exists (portable install)
4. `%USERPROFILE%\.config\dwso`, if it exists
5. `%APPDATA%\dwso`, if it exists

If none of them exists, dwso creates `%USERPROFILE%\.config\dwso`.

| File in the config directory        | Content |
|-------------------------------------|---------|
| `config.toml`                       | Settings and folders (`examples/config.example.toml`) |
| `queue.json`                        | Downloads that are not finished |
| `logs/app-YYYY-MM-DD.jsonl`         | Application log, one file per UTC day |
| `logs/completed-YYYYMMDD.jsonl`     | One line per completed or failed download |
| `scripts/*.js`                      | [Scripts](docs/Script.md) |
| `locales/<lang>.toml`               | [Message overrides](docs/i18n.md) |

`examples/config.example.toml` lists every setting with its default and a
comment. Keys that are left out keep their default. Unknown keys are ignored
without a warning; `dwso config show` prints the configuration as dwso read
it. `dwso config set <key> <value>` changes the common settings from the
command line. Most settings are read at startup; the TUI marks the ones that
need a restart, and `R` on a Settings tab reloads `config.toml` while no
download is active (on the Scripts tab it reloads the scripts). The language is
the exception: it applies at once, also when it is changed on the Settings
screen.

### Files that cannot be read

If `config.toml` or `queue.json` cannot be parsed, the error is printed with
the file and, for `config.toml`, the line. The TUI then refuses to start
(exit code 1), so you never work on defaults without noticing. The daemon and
the read-only commands keep running with the defaults and an empty queue, but
they refuse every change that would save the broken file, so it is never
overwritten. Fix the file and start again. `dwso import config` and `dwso test
reset-config` replace `config.toml` on purpose, also when it is broken.

### Replacing the configuration and the default folder

Queued downloads refer to their folder by its key, and the folder named
`default` cannot be deleted for that reason. `dwso import config --input FILE`
and `dwso test reset-config` replace the whole file, so they take
`--default-folder keep|replace` (default `keep`):

- `keep`: the current `default` folder (its key and settings) is carried into
  the new configuration. A folder named `default` under another key in the new
  content is dropped. If the new content has the same key, the current settings
  are used. The command prints `Default folder: kept <key>`.
- `replace`: the new content is written as is. If it has no folder named
  `default`, the next start creates one under a new key and the queued
  downloads of the old one lose their folder. The command prints
  `Default folder: replaced`.

When the current `config.toml` does not load there is no default folder to
keep, so `keep` behaves like `replace` and says so. Any other value is invalid
input (exit code 3), and nothing is changed. The merged result is validated
before it is written; for example, a kept folder with `scripts_enabled = true`
is refused when the new content turns scripts off (use `replace`). Both
commands are refused while a TUI or daemon runs for the config directory.

### Timeouts, proxies and redirects

- `[network] connect_timeout_secs` (default 30) limits connecting to the
  server. 0 means no limit.
- `[network] request_timeout_secs` (default 300) limits one request from
  connecting to the last byte of the body. A transfer that takes longer is cut
  off after that time. dwso treats this like any other failed attempt: it
  retries up to `retry_count` times and resumes from the partial file when the
  server supports range requests, and otherwise marks the download as failed.
  For large files, raise the value above the time the transfer needs, or set 0
  for no limit.
- `[scripts] timeout_secs` (default 30) limits each script load and each
  handler call. 0 means no limit. See the [Script guide](docs/Script.md).
- Proxies are taken from the `HTTP_PROXY`, `HTTPS_PROXY`, `ALL_PROXY` and
  `NO_PROXY` environment variables. There is no proxy setting in
  `config.toml`.
- Up to 10 redirects are followed.

### Environment variables

| Variable | Effect |
|----------|--------|
| `DWSO_CONFIG_DIR` | Config directory, if it exists (see [Where it lives](#where-it-lives)) |
| `DWSO_PIPE` | Control pipe name of the form `\\.\pipe\<name>` instead of the one derived from the config directory |
| `DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE` | Lets a bridge request choose the pipe; see [Chrome bridge](#chrome-bridge) |

## Scripts

JavaScript hooks can change a request before it is sent, supply credentials,
rename or move a finished file, and react to errors and progress. See the
[Script guide](docs/Script.md); examples are in `examples/scripts/`.

## Languages

The interface is available in English and Japanese, both built into the
program. Choose one with `language = "en"` or `"ja"` under `[general]`.
Single messages can be replaced with a file in the config directory. See the
[language guide](docs/i18n.md).

## Chrome bridge

`dwso-bridge.exe` is a Chrome Native Messaging host. A browser extension can
use it to hand URLs to a running dwso (the TUI or the daemon). The extension in
`tools/chrome-extension` (`chrome-extension` in the release archive) adds
right-click menu entries for it; its README has the setup steps.

1. Put `dwso-bridge.exe` next to `dwso.exe` (a release build does this).
2. Register the host. `--extension-id` is required and can be repeated; use the
   ID that Chrome shows for your extension in `chrome://extensions`:

   ```powershell
   dwso bridge install --extension-id <EXTENSION_ID>
   dwso bridge status
   ```

   This writes `%LOCALAPPDATA%\dwso\com.dwso.bridge.json` and the registry
   value `HKCU\Software\Google\Chrome\NativeMessagingHosts\com.dwso.bridge`
   that points to it. `--bridge-path` selects a different `dwso-bridge.exe`.
3. Run `dwso bridge uninstall` to remove both. The extension itself has to be
   removed in Chrome.

The host name is `com.dwso.bridge`. Messages use Chrome's framing: a 4-byte
little-endian length followed by UTF-8 JSON, at most 4 MiB per request. The
host answers `{"type":"add_url","url":"..."}` with
`{"type":"ok","message":"URL queued: <url>"}` or
`{"type":"error","message":...}` (for example `URL not queued: <reason>` when
the URL was skipped), and `{"type":"ping"}` with `{"type":"pong"}`. It looks
for dwso in the config directory that `dwso` uses without `--config`; a dwso
started with `--config` is not found. When no dwso is running it answers
`{"type":"error","message":"dwso is not running"}`; it does not start dwso.
The `pipe` field of a request is ignored unless the environment variable
`DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE` is set. Each exchange with dwso times out
after 30 seconds.

## Limitations

- Each file is downloaded over one connection.
- Only `http` and `https` URLs can be downloaded. `ftp` and `ftps` URLs are
  accepted when they are added and fail when the download starts.
- There is no bandwidth limit.
- A script runs with a V8 heap capped at 256 MiB.
- The control pipe, and with it the TUI, the daemon and the bridge, is
  Windows-only. Other platforms are not built or tested.

## Development

```powershell
cargo build --workspace
cargo test --workspace
cargo clippy --workspace --all-targets -- -D warnings
```

Tests never use the real config directory: they build a `ConfigDir` in a
temporary directory, and `paths::resolve` refuses to return a directory
outside the temp directory inside a test binary. Tests use unique pipe names
and do not change environment variables of the test process.

The code is organized as follows:

| Directory               | Role |
|-------------------------|------|
| `src/main.rs`, `bridge/` | The two programs (`dwso`, `dwso-bridge`) |
| `ipc/`                  | The `dwso-ipc` crate shared by both programs: control protocol, named pipe server and client, config directory, task model, file name rules |
| `src/cli`               | Command tree, routing, daemon, bridge install |
| `src/tui`, `src/ui`, `src/app/keybindings.rs` | The terminal UI, the commands it calls, key bindings |
| `src/host.rs`           | Handles control requests for the engine; used by the TUI and the daemon |
| `src/download`          | Queues, retries, circuit breaker, one download attempt, HTTP client |
| `src/file`              | Moving files, file metadata (file names are in `ipc/`) |
| `src/script`            | Script engine; `vm.rs` is the only interface to the JavaScript runtime, `vm_deno.rs` implements it on deno_core |
| `src/app`               | Settings, `config.toml`, logging |
| `src/ipc`               | Re-exports the pipe code from `dwso-ipc` |
| `src/util`, `locales`   | URL helpers, messages (`i18n.rs`) |

## License

MIT. See `LICENSE`.
