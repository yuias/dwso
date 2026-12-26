# Scripts

Scripts are JavaScript files that hook into the download lifecycle. They can
change a request before it is sent (URL, headers, user agent), supply login
credentials, rename or move a finished file, and react to errors and progress.
Ready-made scripts are in `examples/scripts/`; copy one into
`<config-dir>/scripts/` to use it. `<config-dir>` is the configuration
directory described in the [README](../README.md#configuration).

## Quick start

1. Check `config.toml` (these are the defaults; a missing key keeps its
   default):

   ```toml
   [scripts]
   enabled = true
   directory = "scripts"   # relative to the config directory
   timeout_secs = 30       # 0 means no limit
   ```

2. Create `<config-dir>/scripts/twitter_referer.js`:

   ```javascript
   dwso.on('beforeRequest', function (e) {
       e.headers['Referer'] = 'https://twitter.com/';
       dwso.log('Added Referer for ' + e.url);
       return true;
   }, 'twimg.com');
   ```

3. Start dwso. Scripts are loaded at startup and run for every download. The
   last argument, `'twimg.com'`, limits the handler to matching URLs.

## Hooks

Register a handler with `dwso.on(eventName, callback, [filter])`. The callback
receives one event object. Change the fields marked "writable" and dwso uses
the new values. Changes to other fields are ignored.

| Hook              | Runs                                      | Waits for the handler |
| ----------------- | ----------------------------------------- | --------------------- |
| `beforeRequest`   | Before the HTTP request is sent           | yes                   |
| `headersReceived` | After the server answers, before the body | yes                   |
| `authRequired`    | When the server answers 401 or 407        | yes                   |
| `completed`       | After the file has been downloaded        | yes                   |
| `error`           | After a download failed for good          | no                    |
| `progress`        | While a download runs                     | no                    |

Fields shown as "may be null" are `null` when the value is unknown.

### beforeRequest

```javascript
{
    url,        // writable
    headers,    // writable, object of string values
    userAgent,  // writable, may be null
    downloadId  // read-only
}
```

- `headers` holds the headers stored on the download itself (for example
  those given with `--header`). It does not include the folder's default
  headers or the Referer computed from a referrer policy. A `Referer` header
  set by the script wins over the policy.
- `userAgent` is `null` unless the download has its own user agent. The
  application-wide and folder user agents are not shown, and `null` keeps them.
- The handler runs each time the download is started, including after a pause
  or an error. The values it leaves are stored on the download.

```javascript
dwso.on('beforeRequest', function (e) {
    e.url = e.url.replace('old-domain.com', 'new-domain.com');
    e.headers['Authorization'] = 'Bearer YOUR_TOKEN';
    return true;
}, 'old-domain.com');
```

### headersReceived

Read-only; the event cannot be changed.

```javascript
{
    url, status, headers,
    contentLength,  // may be null
    etag,           // may be null
    lastModified,   // may be null
    contentType     // may be null
}
```

`headers` holds a subset of the response headers (content, caching and rate
limit headers), with lowercase names.

```javascript
dwso.on('headersReceived', function (e) {
    dwso.log(e.url + ': ' + e.status + ' ' + e.contentType);
});
```

### authRequired

```javascript
{
    url,
    realm,     // may be null
    username,  // writable, always null on entry
    password   // writable, always null on entry
}
```

dwso never passes stored credentials to scripts. If a handler sets both
`username` and `password`, dwso sends them as an HTTP Basic `Authorization`
header and repeats the request. If the server rejects them, or if no handler
sets both fields, the download fails.

```javascript
dwso.on('authRequired', function (e) {
    e.username = 'user';
    e.password = 'secret';
    return true;
}, 'files.example.com');
```

### completed

```javascript
{
    url, filename,
    savePath,      // directory the file was saved to
    size,          // bytes
    duration,      // seconds since the download was started, may be null
    newFilename,   // writable, null on entry: set it to rename the file
    moveToPath     // writable, null on entry: set it to move the file
}
```

- `newFilename` is reduced to a bare file name (path separators and other
  unsafe characters are removed). If the name already exists in the folder,
  dwso makes it unique. A name that is empty after this changes nothing. It is
  ignored for a download whose file name was chosen by the user.
- `moveToPath` is a directory. dwso creates it if it is missing. A relative
  path is resolved against `savePath`; an absolute path is used as is. A path
  containing `..` is rejected.
- If a file with the same name already exists in the target directory, dwso
  does not overwrite it. The moved file gets a unique name, as with
  `newFilename`.
- Moving to another drive or volume works (dwso copies the file, then deletes
  the original, and keeps the modification time).
- The rename happens first, then the move. A failed rename or move is logged
  and the file stays where it is.

```javascript
dwso.on('completed', function (e) {
    if (/\.(jpg|png|gif)$/i.test(e.filename)) {
        e.moveToPath = 'images';                          // <savePath>/images
    } else if (/\.pdf$/i.test(e.filename)) {
        e.moveToPath = '\\\\server\\share\\documents';    // absolute (network) path
    }
    return true;
});
```

### error

Read-only. Runs once per download, after all retries are used up.

```javascript
{
    url,
    filename,    // may be null
    error,       // message
    retryCount,
    statusCode   // HTTP status, may be null
}
```

```javascript
dwso.on('error', function (e) {
    dwso.log('Failed: ' + e.url + ' (' + e.error + ')');
});
```

### progress

Read-only. Runs at most about twice per second for each download. Events wait
in the same queue as the other hooks, so a slow handler delays them.

```javascript
{
    url, filename,
    downloaded,   // bytes so far, including the part of a resumed file
    total,        // bytes, may be null
    speed,        // bytes downloaded divided by the seconds since this attempt started
    percentage    // 0-100, null when total is unknown
}
```

```javascript
dwso.on('progress', function (e) {
    if (e.percentage !== null) {
        dwso.log(e.filename + ': ' + e.percentage.toFixed(0) + '%');
    }
});
```

## API

### dwso.on(eventName, callback, [filter])

- `eventName`: one of `beforeRequest`, `headersReceived`, `authRequired`,
  `completed`, `error`, `progress`. The aliases `onBeforeRequest`,
  `onHeadersReceived`, `onAuthRequired`, `complete`, `onCompleted`,
  `errorOccurred`, `onErrorOccurred` and `onProgress` are also accepted.
- `callback`: a function that receives the event object.
- `filter` (optional string): the handler only runs for URLs that match.

`dwso.on` returns `true`, which is not useful. Call it at the top level of the
script file, while the file is loading. It throws if `callback` is not a
function. An unknown `eventName` is detected when the script finishes loading.
In both cases the script registers no handlers.

**Filters.** The filter is matched against the event's `url` and is not
anchored.

- A filter containing `*`, `^` or `$` is a regular expression. Write
  `'\\.jpg$'`, not `'*.jpg'`: `*` is not a glob wildcard.
- Any other filter is a plain substring match; `.` and other special
  characters are taken literally.
- An invalid regular expression makes the whole script fail to load.
- Pass a string. Other values (such as a `RegExp` object) are ignored and the
  handler runs for every URL.

The regular expression is compiled by Rust's
[`regex` crate](https://docs.rs/regex/latest/regex/#syntax), not by
JavaScript. This applies to the filter string only; regular expressions inside
your script (`/.../` and `new RegExp`) use JavaScript syntax. Matching runs in
time linear in the length of the URL, so a filter cannot hang dwso. The syntax
differs from JavaScript in these ways:

- There are no lookahead, lookbehind or backreferences.
- `\d`, `\w`, `\s` and `\b` match Unicode characters. Use `(?-u:\d)` for ASCII
  only.
- A pattern whose compiled form exceeds 1 MiB is rejected as an invalid filter.

### dwso.log(message) and console

`dwso.log` (one argument) and the `console` methods (any number of arguments,
joined with spaces) write to the application log (see
[Troubleshooting](#troubleshooting)) as `[Script] <message>`. `console.log`
and `console.info` add nothing to the message; `console.warn`, `console.error`
and `console.debug` prepend `[WARN]`, `[ERROR]` and `[DEBUG]`. All entries are
logged at INFO level.

Messages are buffered and written after a handler call. Up to 1000 messages
are kept between two writes; the rest are dropped. A message written while a
script file loads is written after the next handler call.

The scripts run in a plain JavaScript engine without a browser or Node.js
environment: there is no `fetch`, `require`, `setTimeout` or `URL`. Write
handlers as ordinary synchronous functions.

### Return values

A handler may return nothing. Only an explicit `false` has an effect: later
handlers for the same event are skipped. The download itself continues, and
changes the handler made to the event are still applied.

A handler that throws, or runs longer than `timeout_secs`, is logged and
skipped, and its changes to the event are discarded. The remaining handlers
still run.

## Loading and reloading

### Loading order

dwso loads the `.js` files directly inside the scripts directory, sorted by
file name. Subdirectories and symbolic links are skipped, and a file larger
than 1 MiB is rejected. Each file is run once at startup, and its `dwso.on`
calls register the handlers. If the directory does not exist, dwso creates it.

Because the order follows the file names, use numeric prefixes to control it:
`01_headers.js` runs before `02_rename.js`.

For each event, handlers run in this order:

1. Scripts in file-name order.
2. Within a script, handlers in the order of their `dwso.on` calls.
3. Handlers stop at the first one that returns `false`.

A script that throws while loading, that uses an unknown event name or an
invalid filter, or that is still running after `timeout_secs`, registers no
handlers. The other scripts still load, and the error is logged.

### Reloading

To pick up edits to scripts without restarting:

- **While dwso runs** (the window, the TUI, or the daemon started with
  `dwso --headless`):
  run `dwso script reload` from another terminal. The command is sent to the
  running instance for the same config directory. Without a running instance
  the command only prints a notice.
- **Window:** open Settings (Ctrl+,), switch to the Scripts tab and choose Reload
  scripts.
- **TUI:** open Settings (`x`), switch to the Scripts tab and press the
  reload key (`R` by default, see
  [Keybindings](Keybindings.md#default-bindings)). On the other Settings tabs
  the same key reloads `config.toml` instead.

A reload runs every script again. It does not re-read `enabled`, `directory`
or `timeout_secs`; those take effect at the next start.

## Configuration

See `examples/config.example.toml` for the full syntax.

| Setting                  | Default   | Notes                                                             |
| ------------------------ | --------- | ----------------------------------------------------------------- |
| `[scripts] enabled`      | `true`    | `false` turns scripting off. Takes effect at the next start.      |
| `[scripts] directory`    | `scripts` | A relative path is relative to the config directory.              |
| `[scripts] timeout_secs` | `30`      | Seconds. Applies to each handler call and to loading each script. |

`timeout_secs` must not be negative. A value of 0 means no limit, as for the
`[network]` timeouts. Without a limit, a script that never returns, such as an
endless loop, holds up every download that waits on a script.

### Disabling single scripts

List a file name under `[scripts.files]` to switch that script off:

```toml
[scripts.files]
"pixiv.js" = false
```

A script that is not listed is enabled. A folder can override this for its own
downloads with a `script_files` table inside its `[folders.<id>]` table. These
maps are read each time a hook runs, so changes do not need a reload.

The same switches are available in the Settings > Scripts tab (select a script
and press `Enter` or `Space`), in the folder settings editor, and with
`dwso script list`, `dwso script enable <file>` and `dwso script disable
<file>`. When dwso is running, these commands change the running instance; the
change applies from the next hook call.

A folder may set `scripts_enabled = false` to turn off every hook for
downloads in that folder. dwso reads it when each download starts, so no reload
is needed. `scripts_enabled = true` cannot turn scripting on when
`[scripts] enabled` is `false`, and such a configuration is rejected when it is
saved. A download in a folder with scripting off that gets HTTP 401 or 407
fails, because no `authRequired` handler can run. To switch off single scripts
instead, use `script_files`.

## Example scripts

### Custom user agent per domain

```javascript
const agents = {
    'example.com': 'MyCustomBot/1.0',
    'test.org': 'TestClient/2.0'
};

dwso.on('beforeRequest', function (e) {
    for (const domain in agents) {
        if (e.url.includes(domain)) {
            e.userAgent = agents[domain];
            break;
        }
    }
    return true;
});
```

### Scripts in `examples/scripts/`

- `pixiv.js`: sets the Referer and User-Agent for Pixiv image downloads.
- `filename_cleanup.js`: after a download, decodes URL-encoded names, collapses
  repeated spaces and removes a trailing "(...)" part.
- `error_notifier.js`: logs the URL, error and retry count of failed downloads.
- `progress_logger.js`: logs one line (with speed) when a download crosses 25,
  50 or 75 percent, and a final line when it completes. Updates are throttled,
  so it tracks the highest milestone crossed rather than waiting for an exact
  value.

## Troubleshooting

**Where the log is.** dwso writes JSON lines to
`<config-dir>/logs/app-YYYY-MM-DD.jsonl`, one file per day (UTC date), at INFO
level (`-v` or `--verbose` lowers it to TRACE). Show it with `dwso logs`, or
follow it with `dwso logs -f`. Script messages start with `[Script] `, and the
`script` field names the script file.

**A script does nothing.**

- `[scripts] enabled` must be `true`, and dwso must have been restarted after
  you changed it.
- The file must end in `.js` and sit directly in the scripts directory.
- Run `dwso script list` to see which scripts dwso finds and whether they are
  enabled.
- Look in the log for `Failed to load script`. The cause is usually a syntax
  error, an unknown event name, an invalid filter, or a script that ran longer
  than `timeout_secs`.
- Check the filter. It is matched against the event's URL, not the file name.
- An earlier handler may have returned `false`.
- The download's folder may set `scripts_enabled = false`.

**A handler runs but has no effect.** Look in the log for `Script execution
error`. Its text says whether the handler threw, exceeded the time limit, or
exceeded the heap limit. In each case its changes were discarded.

**Edits are not picked up.** Reload the scripts, see [Reloading](#reloading).

**Try a script without a download.** `dwso script test <file>.js --event
beforeRequest --url <url>` runs the script's `beforeRequest` handlers against a
test URL and prints the resulting URL and headers. Other events are not
supported by this command.

**Keep handlers short.** One thread runs every handler, one at a time, and the
hooks marked "yes" in the table above hold up the download until the handler
returns. Use a filter so a handler only runs for the URLs it needs.

## Limits and security

- Scripts run in an embedded V8 engine ([deno_core](https://github.com/denoland/deno_core))
  that supports modern syntax (`let`, `const`, arrow functions, template
  strings, classes). dwso adds the `dwso` object and `console` and no
  file-system or network API. The engine's own `Deno` object is an internal
  detail and not supported.
- A handler call, and the loading of a script, is stopped after `timeout_secs`
  seconds, unless it is 0. This also ends an endless loop.
- The V8 heap of the script engine is capped at 256 MiB. A call that exceeds
  the cap is stopped and treated like a timeout: it is logged and its changes
  are discarded.
- Scripts can still change request URLs, headers and user agents, provide
  login credentials, and rename and move finished files. They also see the
  request headers stored on every download. Only install scripts you trust.
