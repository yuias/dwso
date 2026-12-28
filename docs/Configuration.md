# Configuration

The settings and folders are in `config.toml` in the [config directory](../README.md#configuration).
[`config.example.toml`](../examples/config.example.toml) lists every setting with its default.

## Files

| In the config directory        | Content                                        |
| ------------------------------ | ---------------------------------------------- |
| `config.toml`                  | Settings and folders                           |
| `queue.json`                   | Downloads that are not finished                |
| `gui-state.json`               | The layout of the window                       |
| `logs/app-YYYY-MM-DD.jsonl`    | Application log, one file for each local day   |
| `logs/completed-YYYYMMDD.jsonl` | One line for each completed download          |
| `scripts/*.js`                 | [Scripts](Script.md)                           |
| `locales/*.toml`               | Your [own wording](#own-wording)               |

Keys that are left out of `config.toml` keep their default. Unknown keys are ignored without a warning; `dwso config
show` prints what dwso has read.

## When changes apply

Change settings in the window (`Ctrl+,`), with `dwso config set`, or in the file. The TUI has no settings screen.

dwso writes the whole `config.toml` from what it has read. An edit that you make while a window, TUI or daemon runs is
therefore lost at its next save, unless dwso reads the file again first: with Reload config in the window's settings, or
with `R` in the TUI. A daemon reads it at its start only. A reload is refused while downloads are running or waiting. It
also reads the message files again and moves the downloads of a folder that is gone to the folder `default`.

A reload that fails changes nothing. If the file cannot be parsed or breaks a rule between settings, dwso also saves
nothing to it until a reload succeeds.

These take effect at the next start; all other settings apply when they are saved or reloaded:

- `download.retry_count`, `retry_delay_secs` and `claim_wait_ms`
- `[network]`
- `scripts.enabled`, `directory` and `timeout_secs`

A lowered limit stops no running download. The `user_agent` and `default_headers` of a folder are copied to a download
when it is put into the folder, so a later change does not replace what a download has got.

`general.theme` has no effect; the window has `gui.theme`.

## The window

The `[gui]` table concerns the window only.

| Key               | Values                                                   |
| ----------------- | -------------------------------------------------------- |
| `theme`           | `system` (as Windows), `light`, `dark`                   |
| `density`         | `comfortable`, `compact`                                 |
| `drawing`         | `software`, `gpu` (the graphics card)                    |
| `on_close`        | `exit`, `ask`, `tray`                                    |
| `font_family`     | A font family; empty for the message font of Windows     |
| `font_size`       | 8 to 32                                                  |
| `log_font_family` | A font family; empty for Consolas                        |
| `log_font_size`   | 8 to 32                                                  |

In the file, a value that is not one of these gives the default, and a size outside the range the nearest size; dwso
logs a warning and starts. `dwso config set` refuses both. If the graphics card cannot be used, the window says so.

- `exit`: closing the window ends dwso.
- `ask`: closing the window or choosing Quit asks first while downloads are running or waiting.
- `tray`: dwso has an icon in the notification area. Closing the window hides it and everything goes on; an open dialog
  is closed. A click on the icon opens the window, a right click shows a menu. Quit (also `Ctrl+Q`) ends dwso without a
  question. Where Windows cannot show the icon, closing behaves as `ask`.

`dwso daemon stop` and the end of the Windows session end the window whatever the setting is, without a question.

The window keeps its size (not its position), the widths of panes and columns, and whether the details and the log are
shown, in `gui-state.json`. Delete that file to get the default layout.

## Files that cannot be read

A `config.toml` that cannot be parsed or breaks a rule between settings, and a damaged `queue.json`, are not used. The
window and the TUI then report the file and end. The daemon and the commands go on with the default settings or an empty
queue instead, and refuse changes that need the broken file.

## Replacing the configuration

`dwso import config` and `dwso test reset-config` replace the whole `config.toml`, also a broken one. Downloads refer to
their folder by its key, which is why the folder `default` is kept unless you pass `--default-folder replace`. Nothing
is kept from a file that cannot be read.

## Network

Besides the two limits in `[network]`, an attempt ends when the server sends nothing for 300 s. Up to 10 redirects are
followed.

`config.toml` has no proxy setting. The environment variables `HTTP_PROXY` and `HTTPS_PROXY` come first, then the fixed
proxy of the Windows settings, also one for each protocol, then `ALL_PROXY`. `NO_PROXY` lists hosts that are reached
directly; without it, the exceptions of Windows count, `<local>` among them. A proxy setup script (PAC) is not read.

A SOCKS proxy of the Windows settings is not used, and where it is the only one there, downloads fail. For SOCKS, set
`HTTP_PROXY` and `HTTPS_PROXY` to a `socks5://` URL.

## Environment variables

| Variable                          | Effect                                                                     |
| --------------------------------- | -------------------------------------------------------------------------- |
| `DWSO_CONFIG_DIR`                 | The config directory, if the directory exists                              |
| `DWSO_PIPE`                       | A pipe name (`\\.\pipe\<name>`) instead of the one of the config directory |
| `DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE` | Lets a request to [the bridge](../chrome-extension/README.md) name a pipe  |

## Own wording

The window and the TUI are in English or Japanese (`general.language`). To change single texts, put `en.toml` or
`ja.toml` into `locales/` in the config directory. The files in `locales/` beside the program are copies of the built-in
texts, to take the lines from; dwso does not read them there.

```toml
dialog-add-download-invalid-url = "Enter an http or https URL"
```

- Each line is `id = "text"`, without `[tables]`. Keep the `{{.name}}` variables of the text.
- With `ja`, `ja.toml` counts; `en.toml` is used only for texts that have no Japanese one.
- A file that cannot be parsed is ignored as a whole, and the log says why (`ignoring locale override`).
- The files are read at the start and at a reload.
