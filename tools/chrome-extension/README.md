# Add to dwso: Chrome extension

Adds "Add ... to dwso" entries to Chrome's right-click menu for links, pages,
images, video, audio and selected URLs. The URL goes to a running dwso (the
window, the TUI or the daemon).

```
Chrome extension --(Native Messaging)--> dwso-bridge.exe --(control pipe)--> dwso
```

The extension calls the native host `com.dwso.bridge` once per click with
`chrome.runtime.sendNativeMessage`, so `dwso-bridge.exe` runs only while a
request is handled. Only `http`, `https`, `ftp` and `ftps` URLs are sent. When
the window or the TUI is running, URLs go to the folder selected there; the
headless daemon puts them in the `default` folder. A
successful add is silent; errors, including "dwso is not running" and a missing
native host, are shown as a notification.

## Install

1. Put `dwso-bridge.exe` next to `dwso.exe` (`cargo build --release`
   builds both into `target/release/`; the release archive has them side by
   side).
2. Open `chrome://extensions`, turn on Developer mode, choose "Load unpacked"
   and select this directory (`tools/chrome-extension` in the repository,
   `chrome-extension` in the release archive).
3. Copy the extension ID that Chrome shows for "Add to dwso".
4. Register the native host for that ID:

   ```powershell
   dwso bridge install --extension-id <EXTENSION_ID>
   dwso bridge status
   ```

   `dwso bridge status` prints the host manifest, which must list
   `chrome-extension://<EXTENSION_ID>/` under `allowed_origins`, and the
   registry value that points to it.
5. Start dwso, then right-click a link or page and choose "Add link to dwso" or
   "Add this page to dwso".

The ID of an unpacked extension depends on the directory it was loaded from. If
you load it from another path, run `dwso bridge install` again with the new ID.

## Uninstall

```powershell
dwso bridge uninstall
```

This removes the registry value and the host manifest. Then remove the
extension in `chrome://extensions`.

## Notes

- The `version` in `manifest.json` is the same as the workspace version in
  the root `Cargo.toml`. `tools/build-release.ps1` sets it in the copy it puts
  in the release archive; the file in the repository is kept in sync by hand.
- The extension has no icons; notifications use an inline transparent image.
