# Scripts

Scripts are JavaScript files that change a request before it is sent, supply a login, rename or move a finished file,
and react to errors and progress. They are the `.js` files in the `scripts` directory below the
[config directory](../README.md#configuration); `config.toml` can name another directory (`[scripts]`, see the
[example file](../examples/config.example.toml)).

## Quick start

Save this as `scripts/twitter_referer.js` in the config directory:

```javascript
dwso.on('beforeRequest', function (e) {
    e.headers['Referer'] = 'https://twitter.com/';
    dwso.log('Added Referer for ' + e.url);
    return true;
}, 'twimg.com');
```

Then start dwso, or run `dwso script reload` if it runs. The last argument limits the handler to URLs with `twimg.com`.

## Events

`dwso.on(eventName, callback, [filter])` registers a handler. The handler gets one object. Change a field marked
"writable" and dwso uses the new value; changes to other fields are ignored. A field that is not known is `null`.

| Event             | Runs                                                          | Download waits |
| ----------------- | ------------------------------------------------------------- | -------------- |
| `beforeRequest`   | When the download gets its slot: once per start, not on retry | yes            |
| `authRequired`    | When the server answers 401 or 407, in every attempt          | yes            |
| `headersReceived` | When the server has answered, before the body, every attempt  | yes            |
| `completed`       | When the whole file has been written                          | yes            |
| `error`           | After the last failed attempt                                 | no             |
| `progress`        | While data arrives                                            | no             |

Other names that are accepted: `onBeforeRequest`, `onAuthRequired`, `onHeadersReceived`, `complete`, `onCompleted`,
`errorOccurred`, `onErrorOccurred`, `onProgress`.

`authRequired` and `headersReceived` belong to the `HEAD` request that dwso sends before the download. A 401 or 407
that only the download itself gets asks no script for a login.

### beforeRequest

The fields are `url`, `headers` (an object with string values) and `userAgent`, all writable, and `downloadId`.

- `headers` are those stored on the download: the `default_headers` of its folder and what was given with `--header`,
  `--referrer` or in the window or TUI. A `Referer` here wins over the referrer policy.
- `userAgent` is the download's own, taken from its folder. With `null`, that of the folder or application is sent.
- What the handlers leave is stored on the download, so a handler that appends to a value appends at every start.
- If one of them cannot be sent (such as a line break in a header), none of the changes of this event are used, and a
  warning says why.

```javascript
dwso.on('beforeRequest', function (e) {
    e.url = e.url.replace('old-domain.com', 'new-domain.com');
    e.headers['Authorization'] = 'Bearer YOUR_TOKEN';
    return true;
}, 'old-domain.com');
```

### authRequired

The fields are `url`, `realm`, and `username` and `password`, which are writable and `null` on entry.

If both `username` and `password` are set, dwso repeats the request with HTTP Basic authentication; otherwise the
attempt fails. They count for this attempt and are not stored, so the handler is asked again in the next one.

```javascript
dwso.on('authRequired', function (e) {
    e.username = 'user';
    e.password = 'secret';
    return true;
}, 'files.example.com');
```

That filter also matches `https://other.example/?files.example.com`. Where a handler adds a credential, filter on the
host with a regular expression, as [`pixiv.js`](../examples/scripts/pixiv.js) does.

### headersReceived

The fields are `url`, `status`, `headers`, `contentLength`, `etag`, `lastModified` and `contentType`; none is
writable. `headers` holds the response headers about content, caching and rate limits, with lowercase names.

```javascript
dwso.on('headersReceived', function (e) {
    dwso.log(e.url + ': ' + e.status + ' ' + e.contentType);
});
```

### completed

The fields are `url`, `filename`, `savePath` (the directory the file is in), `size` (bytes), `duration` (seconds since
the download got its slot), and `newFilename` and `moveToPath`, which are writable and `null` on entry. Setting them
renames or moves the file.

- `newFilename` is made into a safe file name, without directories. A file name chosen by the user is kept.
- `moveToPath` is a directory, relative to `savePath` or absolute, and is created if missing. A path with `..` is
  refused. A move to another drive copies the file and deletes the original.
- Neither replaces an existing file: the file gets a unique name instead.
- The rename comes first. If one of the two fails, the log says why and the file stays where it is.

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

The fields are `url`, `filename`, `error` (the message), `retryCount` (the failed attempts, the first included) and
`statusCode` (the HTTP status that ended the last attempt, or `null` if it ended without one).

```javascript
dwso.on('error', function (e) {
    dwso.log('Failed: ' + e.url + ' (' + e.error + ')');
});
```

### progress

The fields are `url`, `filename`, `downloaded` (bytes, including those of earlier attempts), `total` (bytes), `speed`
(bytes per second of this attempt) and `percentage` (0 to 100). An event comes at most every 500 ms for each download.
While one waits for the script thread, no further one is queued for that download.

```javascript
dwso.on('progress', function (e) {
    if (e.percentage !== null) {
        dwso.log(e.filename + ': ' + e.percentage.toFixed(0) + '%');
    }
});
```

## Filters

A filter is compared with the `url` of the event, anywhere in it, and is case-sensitive. A handler without one runs for
every URL, and so does a handler whose filter is not a string (a `RegExp` object, for example).

- A filter that contains `*`, `^` or `$` is a regular expression in
  [RE2 syntax](https://github.com/google/re2/wiki/Syntax), not in that of JavaScript. `'\\.jpg$'` matches URLs that end
  in `.jpg`; `*.jpg` is not a wildcard.
- Any other filter is plain text: `.`, `?` and `\` stand for themselves.

`\d`, `\w` and `\s` match Unicode characters; `\b` knows only ASCII letters. There are no lookarounds, backreferences or
classes inside a class, and no repetition of more than 1000. A filter that cannot be used makes its file fail to load.

## Calls, logging and return values

Call `dwso.on` at the top level of the file; a call from inside a handler does nothing. An unknown event name, or a
callback that is not a function, makes the file fail to load. `dwso.log(message)` and `console.log`, `info`, `warn`,
`error` and `debug` write to the [log](#troubleshooting), all at INFO level; the last three put `[WARN]`, `[ERROR]` or
`[DEBUG]` in front. One load or handler call keeps at most 1000 lines and 1 MiB, written when it ends.

A handler need not return anything. `false` skips the handlers that follow for this event; the download goes on, and the
changes made so far are kept. A handler that throws, runs too long, or leaves a value of the wrong type (a number as a
header value) is logged, its changes are dropped, and the next handler runs. Of an `async` handler, only the changes
made before the first `await` count.

## Loading, reloading and switching off

The files are loaded in the order of their names, byte by byte (uppercase before lowercase); handlers run in that
order, and within a file in that of the `dwso.on` calls. Prefixes such as `01_` set the order. Subdirectories and links
are skipped; a file must be UTF-8 and at most 1 MiB.

All files share one global scope, so two files with the same top-level `const` or `let` conflict, and the second one
fails to load. A file that fails to load has no handlers; the others still load.

After editing a script, run `dwso script reload`; it reaches the running window, TUI or daemon. The window can also do
it under Settings > Scripts > Reload scripts. A reload starts every script afresh, so globals are new. A change of
`enabled`, `directory` or `timeout_secs` under `[scripts]` takes effect at the next start.

A single script is switched off with `dwso script disable`, in the window under Settings, or under `[scripts.files]`.
A folder can override this for its downloads (`script_files`), or turn all scripts off for them
(`scripts_enabled = false`); a download there that needs a login then fails. A change made through dwso counts from the
next event, one made in `config.toml` by hand when dwso has [read the file again](Configuration.md#when-changes-apply).

## Example scripts

A User-Agent for each domain:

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

`examples/scripts/` has files to copy into your scripts directory: a Referer for pixiv (`pixiv.js`), tidier file names
(`filename_cleanup.js`), and log lines for failures (`error_notifier.js`) and progress (`progress_logger.js`).

## Troubleshooting

`dwso logs` shows the log, `logs/app-YYYY-MM-DD.jsonl` below the config directory (one file per local day). Script
messages read `[Script] <file>: <message>`.

- No `Loaded script: <file>`: the file must end in `.js` and lie in the scripts directory itself, and
  `[scripts] enabled` must have been `true` when dwso started.
- `Failed to load script <file>` and `Script execution error in <file>` give the reason.
- Loaded but without effect: check `dwso script list`, the filter, the `scripts_enabled` of the folder, and whether an
  earlier handler returned `false`.

`dwso script test <file> --event beforeRequest --url <url>` runs the `beforeRequest` handlers of one file on a URL,
without a download and even if the file is switched off. It ends with exit code 1 if the file or a handler fails. Other
events cannot be tested.

## Limits and security

- The engine is [QuickJS-ng](https://github.com/quickjs-ng/quickjs). There is no `Intl` (so `toLocaleString` does not
  group digits), `Temporal`, `structuredClone`, `WebAssembly`, `fetch`, `require`, `import`, `setTimeout` or `URL`, and
  no access to files or the network.
- Loading a file and each handler call are stopped after `timeout_secs` seconds; 0 means no limit.
- All scripts together have 256 MiB of memory. A script that keeps it full makes later calls fail until a reload.
- A file can register at most 1000 handlers. Recursion that is too deep throws an error that a script can catch.
- One thread runs all handlers, one at a time. Keep them short and filtered: a slow one delays the downloads that wait.
- A script sees the headers stored on a download, can send it to another URL, and can rename and move files. Its log
  lines are written as they are, including a token in a URL. Install only scripts that you trust.
