//! The JavaScript side of the script API: the `dwso` global and the `console`
//! replacement that every script sees.
//!
//! - `dwso.on(eventName, callback, [filter])` registers an event handler.
//! - `dwso.log(message)` writes to the application log.
//! - `dwso.config.get(key)` is a stub that returns `undefined`.
//!
//! Event objects are plain JSON objects. Handlers change the context by
//! assigning to its fields (`e.url = ...`, `e.headers[...] = ...`,
//! `e.newFilename = ...`); there are no setter methods.

/// Defines `globalThis.dwso` and replaces `console`. Evaluated once per VM.
///
/// Handlers are only recorded here (`_handlers`); the engine reads them back
/// after each script has loaded and decides whether to adopt them.
pub(super) const INIT_SCRIPT: &str = r#"
    globalThis.dwso = {
        // Handler storage (read back by Rust after a script loads)
        _handlers: new Map(),
        _nextCallbackId: 0,

        // Register event handler
        on: function(eventName, callback, filter) {
            if (typeof callback !== 'function') {
                throw new Error('Callback must be a function');
            }

            // Generate unique callback ID
            const callbackId = `__callback_${this._nextCallbackId++}`;
            globalThis[callbackId] = callback;

            // Store handler info for Rust to retrieve
            if (!this._handlers.has(eventName)) {
                this._handlers.set(eventName, []);
            }
            this._handlers.get(eventName).push({
                callbackId: callbackId,
                filter: filter || null
            });

            return true;
        },

        // Logging function (buffered, flushed to tracing by Rust).
        // Bounded so a script logging in a tight loop can't grow the
        // buffer until it hits the heap limit.
        _logBuffer: [],
        _maxLogBuffer: 1000,
        _pushLog: function(message) {
            if (dwso._logBuffer.length < dwso._maxLogBuffer) {
                dwso._logBuffer.push(message);
            }
        },
        log: function(message) {
            dwso._pushLog(String(message));
        },

        // Config access (stub)
        config: {
            get: function(key) {
                return undefined;
            }
        }
    };

    // Redirect console output to the log buffer so the runtime's own console
    // never writes to stdout.
    globalThis.console = {
        log: function(...args) {
            dwso._pushLog(args.map(String).join(' '));
        },
        warn: function(...args) {
            dwso._pushLog('[WARN] ' + args.map(String).join(' '));
        },
        error: function(...args) {
            dwso._pushLog('[ERROR] ' + args.map(String).join(' '));
        },
        info: function(...args) {
            dwso._pushLog(args.map(String).join(' '));
        },
        debug: function(...args) {
            dwso._pushLog('[DEBUG] ' + args.map(String).join(' '));
        },
    };
"#;
