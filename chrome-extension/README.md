# Add to dwso: Chrome extension

Chrome's right-click menu gets entries that send a link, a page, an image, a video, audio or a selected URL to a
running dwso.

## Set up

1. Keep `dwso-bridge.exe` in the directory of `dwso.exe`.
2. Open `chrome://extensions`, turn on Developer mode, press "Load unpacked" and select this directory.
3. Copy the ID that Chrome shows for "Add to dwso".
4. Register that ID. Run this in the directory of `dwso.exe`:

   ```powershell
   .\dwso bridge install --extension-id <ID>
   ```

5. Start dwso, then right-click a link.

The ID belongs to the directory that the extension was loaded from. After loading it from another directory, or
moving dwso, run step 4 again. After updating these files, press Reload in `chrome://extensions`.

## What it sends

- Only the URL: no cookies and no referrer. Only `http`, `https`, `ftp` and `ftps` URLs are sent.
- The download goes to the folder that is selected in the window or the TUI, and with the daemon to `default`.
- A notification appears only when something fails. The extension does not start dwso.
- A dwso that `--config` gives another config directory is not found.

## The bridge

Chrome starts `dwso-bridge.exe` for each request. `bridge install` writes `%LOCALAPPDATA%\dwso\com.dwso.bridge.json`
and the registry value `HKCU\Software\Google\Chrome\NativeMessagingHosts\com.dwso.bridge`, which points to that file.
`--extension-id` can be given more than once, and `--bridge-path` names a `dwso-bridge.exe` in another place.

The host is `com.dwso.bridge`. A message is a length of 4 bytes, little endian, and that many bytes of UTF-8 JSON,
at most 4 MiB for a request.

| Request | Answer |
| --- | --- |
| `{"type":"add_url","url":"..."}` | `{"type":"ok","message":"URL queued: <url>"}` or `{"type":"error","message":"..."}` |
| `{"type":"ping"}` | `{"type":"pong"}` |

## Remove

Run `.\dwso bridge uninstall`, then remove the extension in `chrome://extensions`. `.\dwso bridge status` shows what
is registered.
