# dwso

dwso is a download manager for Windows with a terminal UI, a command-line
interface, and a headless mode that runs downloads in the background.

## Features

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
- [Configurable key bindings](docs/Keybindings.md)
- An interface in [English and Japanese](#languages)

## Install

Download `dwso-<version>-<hash>.zip` from the Releases page and extract it.
Keep `dwso.exe` and `dwso-bridge.exe` in the same directory. The archive also
contains:

- `docs/`: guides
- `examples/`: `config.example.toml` and example scripts
- `locales/`: message files, templates for [message overrides](docs/i18n.md#overriding-messages)
- `chrome-extension/`: the Chrome extension for the [bridge](#chrome-bridge)

## Usage

### TUI

```powershell
dwso
```

Press `?` for the list of keys, or see the [Keybindings guide](docs/Keybindings.md).
Pasting a URL into the main screen adds it. The TUI needs a terminal that
supports ANSI escape sequences, such as Windows Terminal.

### Headless daemon

```powershell
dwso --headless
```

Stop it with Ctrl+C or `dwso daemon stop`.

A new download starts at once only if its folder has `auto_start_downloads`
set; otherwise it waits as Pending until you start it. When the daemon
launches, it starts the pending downloads of such folders. The TUI does not.

### Command line

```powershell
dwso add https://example.com/file.zip
dwso list --status pending,downloading
dwso start <id> --wait
dwso status <id>
```

`dwso --help` lists the commands. When a TUI or daemon is running, commands
that change downloads are sent to it. The [command-line guide](docs/CLI.md)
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
lists every setting with its default. Change them in the TUI settings (`x`),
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
- The control pipe, and with it the TUI, the daemon and the bridge, is
  Windows-only. Other platforms are not built or tested.

## Build

Requirements: Windows with the MSVC toolchain, and a Rust toolchain that
supports edition 2024.

```powershell
cargo build --release
```

This builds `dwso.exe` and `dwso-bridge.exe`. The first build downloads a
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

The workspace has three crates under `crates/`. Paths below `src/` are in
`crates/dwso/`.

| Directory               | Role |
|-------------------------|------|
| `crates/dwso`, `crates/dwso-bridge` | The two programs (`dwso`, `dwso-bridge`) |
| `crates/dwso-ipc`       | The `dwso-ipc` crate shared by both programs: control protocol, named pipe server and client, config directory, task model, file name rules |
| `src/cli`               | Command tree, routing, daemon, bridge install |
| `src/tui`, `src/ui`, `src/app/keybindings.rs` | The terminal UI, the commands it calls, key bindings |
| `src/host.rs`           | Handles control requests for the engine; used by the TUI and the daemon |
| `src/download`          | Queues, retries, circuit breaker, one download attempt, HTTP client |
| `src/file`              | Moving files, file metadata (file names are in `dwso-ipc`) |
| `src/script`            | Script engine; `vm.rs` is the only interface to the JavaScript runtime, `vm_deno.rs` implements it on deno_core |
| `src/app`               | Settings, `config.toml`, logging, start-up of the TUI host |
| `src/ipc`               | Re-exports the pipe code from `dwso-ipc` |
| `src/util`, `locales`   | URL helpers, messages (`i18n.rs`; the message files are in the root `locales/`) |

## License

MIT. See `LICENSE`.
