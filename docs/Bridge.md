# Chrome bridge

`dwso-bridge.exe` is a Chrome Native Messaging host that passes URLs from a
browser extension to a running dwso (the window, the TUI or the daemon). The setup steps
for the bundled extension are in its
[README](../tools/chrome-extension/README.md) (`chrome-extension/README.md` in
the release archive).

## Registration

`dwso bridge install --extension-id <EXTENSION_ID>` writes
`%LOCALAPPDATA%\dwso\com.dwso.bridge.json` and the registry value
`HKCU\Software\Google\Chrome\NativeMessagingHosts\com.dwso.bridge` that points
to it. `--extension-id` can be repeated, and `--bridge-path` selects a
`dwso-bridge.exe` other than the one next to `dwso.exe`.
`dwso bridge uninstall` removes both.

## Protocol

The host name is `com.dwso.bridge`. Messages use Chrome's framing: a 4-byte
little-endian length followed by UTF-8 JSON, at most 4 MiB per request.

| Request | Response |
|---------|----------|
| `{"type":"add_url","url":"..."}` | `{"type":"ok","message":"URL queued: <url>"}`, or `{"type":"error","message":...}` such as `URL not queued: <reason>` |
| `{"type":"ping"}` | `{"type":"pong"}` |

The host looks for dwso in the config directory that `dwso` uses without
`--config`, so a dwso started with `--config` is not found. When no dwso is
running it answers `{"type":"error","message":"dwso is not running"}`; it does
not start dwso. The `pipe` field of a request is ignored unless
`DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE` is set. Each exchange with dwso times out
after 30 seconds.
