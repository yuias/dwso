# dwso

dwso is a download manager for Windows with a window, a terminal UI (TUI), commands, and a daemon without an interface.

![The window of dwso: folders, downloads, and the details and log of one download](docs/images/main-window.png)

## Features

- A queue for each download folder, with limits for all downloads, for each folder and for the folders that run at once
- Interrupted downloads are resumed when the server supports range requests
- Retries with growing delays, and a pause for a host that keeps failing
- JavaScript scripts that change requests, give a login, and rename or move finished files
- A URL with `[1-10]` in it becomes ten downloads
- A Chrome extension that sends links from the right-click menu to a running dwso
- Key bindings of the TUI that you can change
- English and Japanese

## Install and update

dwso needs Windows 11 25H2 or later on x64. Extract `dwso-<version>-<hash>.zip` into a directory and keep `dwso.exe`,
`dwsow.exe` and `dwso-bridge.exe` together. `chrome-extension/` is the browser extension, which has
[its own setup](chrome-extension/README.md).

To update:

1. End dwso: Quit, or `dwso daemon stop`.
2. Delete the files of the old version, **but not a `config` directory beside them**.
3. Extract the new archive to the same place.
4. If you use the extension, press Reload for it in `chrome://extensions`.

In another directory, load the extension from there and register its new ID with
`dwso bridge install --extension-id <ID>`.

## Window

`dwso` opens the window. `F1` lists its keys. Besides `dwso add` and the extension, there are three ways to add:

- Drag links, selected text, or `.url` and `.txt` files onto the window. The folder row under the pointer gets them,
  elsewhere the folder shown. One drop reads at most 64 files of up to 1 MiB each.
- Paste with `Ctrl+V` or "Paste links". dwso takes the URLs in the text of the clipboard or, if it has none, the links
  of its HTML. In History they go to the folder that was selected last.
- Press `Ctrl+N` for one URL, with a referrer if you like. "Add" takes the URL as typed, "Add as range" expands
  `[1-10]`.

A range in a dropped or pasted URL is expanded, and one drop or paste adds at most 1000 downloads.

Deleting moves a download to History, and Undo restores the last ten deletes. History holds up to 1000 finished and
deleted downloads and is empty after a restart; `dwso history` lists what was completed.

By default, closing the window ends dwso and stops the running downloads.
[`on_close`](docs/Configuration.md#the-window) can ask first, or keep dwso in the notification area.

A shell waits until `dwso` ends. `dwsow.exe` takes the same arguments and returns at once. One config directory has only
one dwso at a time: a second start says so and ends with exit code 4.

## TUI

`dwso --tui` starts it, and `?` lists its keys.

## Daemon

`dwso --headless` downloads without an interface until `Ctrl+C` or `dwso daemon stop`. Started from a shortcut it has no
console window, so only the command stops it.

## Command line

`dwso --help` lists the commands. [Command line](docs/CLI.md) says what they do beside a running dwso.

## Configuration

The config directory is the first of these:

1. `--config <directory>`, which is created if missing
2. `DWSO_CONFIG_DIR`, if that directory exists
3. `config` beside `dwso.exe`, if it exists (a portable installation)
4. `%USERPROFILE%\.config\dwso`, if it exists
5. `%APPDATA%\dwso`, if it exists

If there is none, dwso creates `%USERPROFILE%\.config\dwso`. Settings and folders are in its `config.toml`;
[`config.example.toml`](examples/config.example.toml) lists every setting.

## Documents

- [Command line](docs/CLI.md): commands, a running dwso, exit codes
- [Configuration](docs/Configuration.md): files, when changes apply, proxies, own wording
- [Keys](docs/Keybindings.md): the window and the TUI
- [Scripts](docs/Script.md): events, filters, examples

## Limitations

- Each file is downloaded over one connection.
- Only `http` and `https` can be downloaded. `ftp` and `ftps` URLs are accepted when added and fail when they start.
- There is no bandwidth limit.
- The window does not work with screen readers.

## Build

You need Visual Studio 2026 with the C++ tools and a Windows SDK, the PowerShell module `VSSetup`, clang 23, CMake 4.2
or later, Ninja and git; `lint.ps1` and `package.ps1` need PowerShell 7.

```powershell
git submodule update --init        # once, before the first build: the libraries, in externals/
tools/build.ps1 -Preset release    # also debug (the default) and asan; builds and tests
tools/build.ps1 -Programs          # also runs the tests that start programs, such as dwso.exe
tools/lint.ps1                     # clang-format and clang-tidy; needs a configured debug build
tools/package.ps1                  # makes the archive
```

The version is set in `project()` in `CMakeLists.txt`; `chrome-extension/manifest.json` repeats it.
Pushing a tag with that version, such as `1.2.3` or the candidate `1.2.3-rc.1`, builds the archive on GitHub and
publishes it as a release.

| Directory       | Content                                                                        |
| --------------- | ------------------------------------------------------------------------------ |
| `src/base`      | Errors, files, paths, text, time, threads                                      |
| `src/model`     | Settings, downloads, URLs, file names and the messages of the control pipe     |
| `src/contract`  | What a front end and the core say to each other, and the message texts         |
| `src/front`     | Rules that the window and the TUI share                                        |
| `src/log`       | Writing and reading the application log                                        |
| `src/engine`    | Queues, retries, HTTP and the files of downloads                               |
| `src/script`    | The JavaScript engine and the URL filters                                      |
| `src/session`   | What runs between a front end and the engine                                   |
| `src/ui`        | The window: layout, dialogs, settings, drawing                                 |
| `src/tui`       | The terminal UI                                                                |
| `src/cli`       | The command line, the daemon, the start of the front ends, bridge registration |
| `src/platform`  | Console, control pipe, registry, proxy settings, known folders                 |
| `src/shell`     | The window of Windows, Direct2D, clipboard, drag and drop, notification area   |

## Licence

MIT, see `LICENSE`. The licences of the libraries are in `THIRD-PARTY-NOTICES.txt` of the archive.
