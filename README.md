# dwso

dwso is a download manager for Windows with a window, a terminal UI, a
command-line interface, and a headless mode that runs downloads in the
background.

![The dwso window: the folder tree, the download list, and the details and log of the selected download](docs/images/main-window.png)

## Features

- A window with a folder tree, a download list, details and a log; links,
  text and link files that you drag or paste into it become downloads
- A separate queue for each download folder, with concurrency limits per
  application, per folder, and on the number of active folders
- Resuming interrupted downloads when the server supports range requests
- Retries with increasing delays, and a pause on hosts that fail repeatedly
- [JavaScript scripts](#scripts) that change requests and rename or move
  finished files
- [URL range expansion](docs/CLI.md#url-range-expansion): a URL containing
  `[1-10]` becomes ten downloads
- A [Chrome extension](#chrome-bridge) that sends links from the right-click
  menu to a running dwso
- [Configurable key bindings](docs/Keybindings.md) in the TUI, and fixed keys
  in the window
- An interface in [English and Japanese](#languages)

## Install

Download `dwso-<version>-<hash>.zip` from the Releases page and extract it.
Keep `dwso.exe`, `dwsow.exe` and `dwso-bridge.exe` in the same directory. The
archive also contains:

- `docs/`: guides
- `examples/`: `config.example.toml` and example scripts
- `locales/`: message files, templates for [message overrides](docs/i18n.md#overriding-messages)
- `chrome-extension/`: the Chrome extension for the [bridge](#chrome-bridge)

## Usage

### Window

```powershell
dwso
```

The tree on the left lists the download folders, each with its own queue, and
History. The list on the right shows the downloads of the selected folder.
The details and the log of the selected download are below it; either can be
hidden from the View menu. Press F1 for the keys, or see the
[Keybindings guide](docs/Keybindings.md#the-window).

**Adding downloads.** There are four ways:

- Drag links onto the window from a browser (a link, an image, a bookmark or
  the icon in the address bar), drag selected text, or drag `.url` and `.txt`
  files from Explorer. The folder row under the pointer receives them; on the
  list, the selected folder does. History is not a target.
- Paste with Ctrl+V or the Paste links button. dwso reads the URLs in the
  text of the clipboard; if it has none, it reads the links (`href`) of the
  clipboard's HTML. In History, pasted and dropped links go to the folder that
  was selected last.
- Press Ctrl+N and type one URL, with an optional referrer. Add takes the URL
  as typed; for a URL with a range, Add as range expands it.
- Run `dwso add` or use the [Chrome extension](#chrome-bridge).

A drop does not read HTML, so dragged text without a URL in it, such as a
selection of two link texts, adds nothing, while a paste finds their links.
From Explorer, dwso reads at most 64 files per drop, only `.url` and `.txt`
files of up to 1 MiB; other files and folders are skipped and counted. Every URL has to be `http`,
`https`, `ftp` or `ftps`. A range such as `[1-10]` in a dropped or pasted URL expands to one
download per number, and one drop or paste adds at most 1000 downloads. The status bar says
how many were added and to which folder, and how many were left out as
duplicates, as invalid ranges or as files that were skipped. Windows does not
allow a drag between a program that runs as administrator and one that does
not.

**Deleting.** Delete asks first, then moves the downloads to History. Undo
(Ctrl+Z, or Edit > Undo) restores the last ten deletes, newest first; a
download whose folder is gone returns to the `default` folder. History holds
up to 1000 downloads that finished, failed or were deleted, and is empty
again at the next start. Finished downloads are also in the log that
`dwso history` reads.

**Closing.** By default, closing the window ends dwso and stops the downloads
that are running. `on_close` in [`[gui]`](docs/Configuration.md#the-window)
can ask first while downloads run, or keep dwso running with an icon in the
notification area. The window remembers its size, panes and columns in
`gui-state.json`.

**Without a console window.** `dwsow.exe` starts dwso with the same arguments and
ends at once. Use it for shortcuts: no console window opens, also on Windows
before 11 24H2, and it does not keep a shell waiting.

**From a shell.** `dwso` does not return the prompt until dwso ends: when the
window closes or, with `on_close = "tray"`, when you quit it from the icon or the
File menu. Use `dwsow` to keep the prompt. Once the window is open, Ctrl+C or
closing the terminal no longer ends dwso. Only one dwso runs per config
directory, also while it sits in the notification area: starting another one
prints a message and exits with code 4, or shows the message in a box when
there is no terminal. A start that fails before the window opens, for example
because `config.toml` cannot be read, reports its reason the same way and
exits with code 1.

### TUI

```powershell
dwso --tui
```

Press `?` for the list of keys, or see the [Keybindings guide](docs/Keybindings.md).
Pasting a URL into the main screen adds it. The TUI needs a terminal that
supports ANSI escape sequences, such as Windows Terminal.

### Headless daemon

```powershell
dwso --headless
```

Stop it with Ctrl+C or `dwso daemon stop`. Started from a shortcut, it has no
console window on Windows 11 24H2 and later and can only be stopped with
`dwso daemon stop`; see the [command-line guide](docs/CLI.md#starting-the-three-modes).

A new download starts at once only if its folder has `auto_start_downloads`
set; otherwise it waits as Pending until you start it. When the daemon
launches, it starts the pending downloads of such folders. The window and the
TUI do not.

### Command line

```powershell
dwso add https://example.com/file.zip
dwso list --status pending,downloading
dwso start <id> --wait
dwso status <id>
```

`dwso --help` lists the commands. When the window, the TUI or the daemon is
running, commands that change downloads are sent to it. The [command-line guide](docs/CLI.md)
covers every command, how they work with a running instance, and exit codes.

## Configuration

### Where it lives

The config directory is the first of these that applies:

1. `--config DIR`, created if missing
2. the `DWSO_CONFIG_DIR` environment variable, if that directory exists
3. a `config` directory next to `dwso.exe`, if it exists (portable install)
4. `%USERPROFILE%\.config\dwso`, if it exists
5. `%APPDATA%\dwso`, if it exists

If none of them exists, dwso creates `%USERPROFILE%\.config\dwso`.

Settings and folders are in `config.toml`; `examples/config.example.toml`
lists every setting with its default. Change them in the window's Settings (Ctrl+,), in the TUI settings (`x`),
by editing the file, or with `dwso config set <key> <value>`. The
[configuration guide](docs/Configuration.md) covers the other files, when
changes apply, timeouts and proxies, and environment variables.

## Scripts

JavaScript hooks can change a request before it is sent, supply credentials,
rename or move a finished file, and react to errors and progress. See the
[Script guide](docs/Script.md); examples are in `examples/scripts/`.

## Languages

The interface is available in English and Japanese. Choose one with
`language = "en"` or `"ja"` under `[general]`. Single messages can be
replaced; see the [language guide](docs/i18n.md).

## Chrome bridge

The extension in `tools/chrome-extension` (`chrome-extension` in the release
archive) adds right-click menu entries that send URLs to a running dwso
through `dwso-bridge.exe`. Its [README](tools/chrome-extension/README.md) has
the setup steps; the [bridge reference](docs/Bridge.md) describes the
registration and the message protocol.

## Limitations

- Each file is downloaded over one connection.
- Only `http` and `https` URLs can be downloaded. `ftp` and `ftps` URLs are
  accepted when they are added and fail when the download starts.
- There is no bandwidth limit.
- A script runs with a V8 heap capped at 256 MiB.
- The window does not support screen readers.
- The control pipe, and with it the window, the TUI, the daemon and the
  bridge, is Windows-only. Other platforms are not built or tested.

## Build

Requirements: Windows with the MSVC toolchain, and a Rust toolchain that
supports edition 2024.

```powershell
cargo build --release
```

This builds `dwso.exe`, `dwsow.exe` and `dwso-bridge.exe`. The first build downloads a
prebuilt V8 library from GitHub, so it needs network access. If that download
fails, build V8 from source in an x64 Visual Studio developer shell, which is
much slower:

```powershell
Import-Module VSSetup
$vs = Get-VSSetupInstance | Select-Object -First 1
Enter-VsDevShell -VsInstallPath $vs.InstallationPath -DevCmdArguments '-arch=x64 -host_arch=x64'
$env:V8_FROM_SOURCE = '1'
cargo build --release
```

## Development

```powershell
cargo build
cargo test
cargo clippy --all-targets -- -D warnings
```

Tests never touch the real config directory or the environment of the test
process: they use a temporary config directory and unique pipe names, and
`paths::resolve` refuses a directory outside the temp directory inside a test
binary.

`tools/build-release.ps1` builds in release mode and writes
`dist/dwso-<version>-<git hash>.zip` with the contents listed under
[Install](#install). `-SkipBuild` packages the existing binaries, and
`-OutputDir` changes the output directory. The version is set once in the
workspace `Cargo.toml`; the script copies it into the extension's
`manifest.json` in the archive.

To publish a release, set the version in `Cargo.toml`, run `cargo build` to
update `Cargo.lock`, merge both, and push a tag with the same number, such as
`1.2.3`. The
[release workflow](.github/workflows/release.yml) then builds the archive and
attaches it to a new GitHub release. A tag such as `1.2.3-rc.1` publishes a
pre-release of version `1.2.3`.

The workspace has three crates under `crates/`. Paths below `src/` are in
`crates/dwso/`.

| Directory               | Role |
|-------------------------|------|
| `crates/dwso`, `crates/dwso-bridge` | The two programs (`dwso`, `dwso-bridge`) |
| `crates/dwsow`          | `dwsow`, which starts `dwso` without a console window |
| `crates/dwso-ipc`       | The `dwso-ipc` crate shared by both programs: control protocol, named pipe server and client, config directory, task model, file name rules |
| `src/cli`               | Command tree, routing, daemon, bridge install |
| `src/gui`               | The window: event loop, drawing, dialogs, fonts, drag and drop, notification area icon |
| `src/tui`, `src/app/keybindings.rs` | The terminal UI and its key bindings |
| `src/ui`                | The commands, the session and the controller that the window and the TUI call |
| `src/host.rs`           | Handles control requests for the engine; used by the window, the TUI and the daemon |
| `src/download`          | Queues, retries, circuit breaker, one download attempt, HTTP client |
| `src/file`              | Moving files, file metadata (file names are in `dwso-ipc`) |
| `src/script`            | Script engine; `vm.rs` is the only interface to the JavaScript runtime, `vm_deno.rs` implements it on deno_core |
| `src/app`               | Settings, `config.toml`, logging, start-up of the host |
| `src/ipc`               | Re-exports the pipe code from `dwso-ipc` |
| `src/util`, `locales`   | URL helpers, messages (`i18n.rs`; the message files are in the root `locales/`) |

## License

MIT. See `LICENSE`. The fonts that `dwso.exe` contains have their own
licenses; see [Font licenses](docs/Font-licenses.md).
