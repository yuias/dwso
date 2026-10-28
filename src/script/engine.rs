use crate::script::api::INIT_SCRIPT;
use crate::script::error::{ScriptError, ScriptResult};
use crate::script::events::{EventContext, HookEvent};
use crate::script::vm::{JsVm, VmError, VmLimits, new_vm};
use regex::Regex;
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::time::Duration;

/// Maps `[scripts] timeout_secs` to a VM timeout: 0 means no limit. A zero
/// `Duration` would instead time out every script immediately.
pub fn timeout_from_secs(secs: u64) -> Option<Duration> {
    (secs > 0).then_some(Duration::from_secs(secs))
}

/// JavaScript engine on top of a [`JsVm`].
///
/// Manages:
/// - the `dwso` global and the event handler registry
/// - handler execution with timeout enforcement
/// - URL filtering
pub struct ScriptEngine {
    vm: Box<dyn JsVm>,
    handlers: HashMap<HookEvent, Vec<EventHandler>>,
    /// `None` means no limit.
    timeout: Option<Duration>,
}

/// Registered event handler
#[derive(Debug, Clone)]
struct EventHandler {
    /// Function name in JavaScript (generated callback ID)
    callback_id: String,
    /// URL filter pattern (optional)
    filter: Option<UrlFilter>,
    /// Source script path for error reporting
    script_path: PathBuf,
}

/// URL filter for conditional handler execution
#[derive(Debug, Clone)]
struct UrlFilter {
    regex: Regex,
}

/// Validate a generated callback identifier (`__callback_<digits>`) before it
/// is interpolated into JavaScript source as a bare identifier.
fn is_valid_callback_id(id: &str) -> bool {
    id.strip_prefix("__callback_")
        .map(|rest| !rest.is_empty() && rest.bytes().all(|b| b.is_ascii_digit()))
        .unwrap_or(false)
}

impl UrlFilter {
    /// Create new URL filter from a pattern string.
    ///
    /// Patterns containing `*`, `^`, or `$` are treated as regular expressions;
    /// anything else is matched as an escaped substring. (The `regex` crate is
    /// linear-time, so there is no catastrophic-backtracking risk; the size
    /// limit below only bounds a pathologically large compiled program.)
    fn new(pattern: &str, script: &Path) -> ScriptResult<Self> {
        let regex_pattern = if pattern.contains(['*', '^', '$']) {
            pattern.to_string()
        } else {
            regex::escape(pattern)
        };

        let regex = regex::RegexBuilder::new(&regex_pattern)
            .size_limit(1 << 20) // 1 MiB compiled-program cap
            .build()
            .map_err(|_| ScriptError::InvalidFilter {
                script: script.display().to_string(),
                pattern: pattern.to_string(),
            })?;

        Ok(Self { regex })
    }

    /// Check if URL matches this filter
    fn matches(&self, url: &str) -> bool {
        self.regex.is_match(url)
    }
}

/// Runs `code` in the VM and maps its error to a [`ScriptError`] that names
/// the internal script `name`.
fn eval(
    vm: &mut dyn JsVm,
    timeout: Option<Duration>,
    name: &'static str,
    code: &str,
) -> ScriptResult<serde_json::Value> {
    vm.eval(name, code, timeout).map_err(|e| match e {
        VmError::Timeout => ScriptError::Timeout {
            script: name.to_string(),
            timeout_ms: timeout.map_or(0, |t| t.as_millis() as u64),
        },
        VmError::Internal(message) => ScriptError::InternalError(message),
        e @ (VmError::HeapLimit | VmError::Exception(_)) => ScriptError::ExecutionError {
            script: name.to_string(),
            message: e.to_string(),
        },
    })
}

/// Empties the script-side log buffer.
fn take_log_messages(vm: &mut dyn JsVm, timeout: Option<Duration>) -> Vec<String> {
    match eval(vm, timeout, "<dwso:log>", "dwso._logBuffer.splice(0)") {
        Ok(serde_json::Value::Array(messages)) => messages
            .into_iter()
            .filter_map(|m| m.as_str().map(str::to_owned))
            .collect(),
        _ => Vec::new(),
    }
}

/// Writes buffered `dwso.log()` / `console.*` messages to tracing.
fn flush_log_buffer(vm: &mut dyn JsVm, timeout: Option<Duration>, script_path: &Path) {
    for msg in take_log_messages(vm, timeout) {
        tracing::info!(script = ?script_path, "[Script] {}", msg);
    }
}

impl ScriptEngine {
    /// Creates an engine. `timeout` limits each handler call and each script
    /// load; `None` means no limit (see [`timeout_from_secs`]). `limits` caps
    /// the VM heap.
    pub fn new(timeout: Option<Duration>, limits: VmLimits) -> ScriptResult<Self> {
        let mut vm = new_vm(limits).map_err(|e| ScriptError::RuntimeInitError(e.to_string()))?;

        vm.eval("<dwso:init>", INIT_SCRIPT, None).map_err(|e| {
            ScriptError::RuntimeInitError(format!("Failed to register dwso API: {}", e))
        })?;

        Ok(Self {
            vm,
            handlers: HashMap::new(),
            timeout,
        })
    }

    /// Clear all registered handlers (used when reloading scripts)
    pub fn clear_handlers(&mut self) {
        self.handlers.clear();

        // Also clear JavaScript-side handler registry and reset callback ID.
        // Delete the `globalThis.__callback_*` functions too, otherwise stale
        // callbacks (and their captured closures) leak for the runtime's
        // lifetime when a reload registers fewer handlers. Routed through the
        // timeout wrapper since a loaded script could override these globals.
        if let Err(e) = eval(
            &mut *self.vm,
            self.timeout,
            "<dwso:clear>",
            "for (const k of Object.keys(globalThis)) { \
                 if (k.startsWith('__callback_')) delete globalThis[k]; \
             } \
             dwso._handlers.clear(); dwso._nextCallbackId = 0;",
        ) {
            tracing::warn!("Failed to clear JavaScript handlers: {}", e);
        }

        tracing::debug!("Cleared all script handlers");
    }

    /// Load and compile a script file
    pub fn load_script(&mut self, path: &Path) -> ScriptResult<()> {
        // Cap script size before reading: scripts are read fully into memory
        // and executed, so an oversized file is rejected rather than risking
        // an out-of-memory read of an untrusted file.
        const MAX_SCRIPT_BYTES: u64 = 1024 * 1024; // 1 MiB
        if let Ok(meta) = std::fs::metadata(path)
            && meta.len() > MAX_SCRIPT_BYTES
        {
            return Err(ScriptError::CompilationError {
                path: path.to_owned(),
                message: format!(
                    "Script exceeds the {} byte size limit ({} bytes)",
                    MAX_SCRIPT_BYTES,
                    meta.len()
                ),
            });
        }

        let script_content =
            std::fs::read_to_string(path).map_err(|e| ScriptError::FileReadError {
                path: path.to_owned(),
                source: e,
            })?;

        // Collect handlers into a local Vec first, without touching the
        // registry. This way a script that throws partway through, or
        // registers a handler that fails to parse, cannot leave a partial
        // handler list adopted by the registry.
        let collected = self.collect_handlers(path, &script_content);

        // Clear the JS-side handlers map unconditionally, whether collection
        // succeeded or not, so a failed script's `dwso.on()` calls don't leak
        // into the next `load_script` call.
        // (Callbacks remain in globalThis, the handlers map is just for registration.)
        let clear_result = eval(
            &mut *self.vm,
            self.timeout,
            "<dwso:clear_map>",
            "dwso._handlers.clear()",
        );

        let handlers = match collected {
            Ok(handlers) => {
                if let Err(e) = clear_result {
                    tracing::warn!("Failed to clear handlers map: {}", e);
                    return Err(ScriptError::InternalError(format!(
                        "Failed to clear handlers map: {}",
                        e
                    )));
                }
                handlers
            }
            Err(e) => {
                if let Err(clear_err) = clear_result {
                    tracing::warn!("Failed to clear handlers map: {}", clear_err);
                }
                return Err(e);
            }
        };

        // Only now, with a fully-parsed handler list in hand, adopt it.
        for (event, handler) in handlers {
            self.handlers.entry(event).or_default().push(handler);
        }

        tracing::info!("Loaded script: {:?}", path);
        Ok(())
    }

    /// Execute a script and parse its registered handlers into a local list,
    /// without touching the handler registry. The caller decides whether to
    /// adopt the result, so a script that errors partway through (or contains
    /// an invalid handler entry) cannot leave partial state in the registry.
    fn collect_handlers(
        &mut self,
        path: &Path,
        content: &str,
    ) -> ScriptResult<Vec<(HookEvent, EventHandler)>> {
        // Execute script to register handlers (with timeout)
        eval(&mut *self.vm, self.timeout, "<dwso:load>", content).map_err(|e| {
            ScriptError::CompilationError {
                path: path.to_owned(),
                message: e.to_string(),
            }
        })?;

        // Extract registered handlers from JavaScript. Bounded by the timeout:
        // a script could install a malicious `toJSON`/getter that loops during
        // `JSON.stringify`, which would otherwise hang the executor thread.
        let handlers_json = eval(
            &mut *self.vm,
            self.timeout,
            "<dwso:handlers>",
            "JSON.stringify(Array.from(dwso._handlers.entries()))",
        )
        .map_err(|e| ScriptError::InternalError(format!("Failed to get handlers: {}", e)))?;
        let handlers_json = handlers_json
            .as_str()
            .ok_or_else(|| ScriptError::InternalError("Failed to get handlers".to_string()))?;

        // Parse every handler entry: event name, callbackId, filter.
        let handlers_data: Vec<(String, Vec<serde_json::Value>)> =
            serde_json::from_str(handlers_json).map_err(|e| {
                ScriptError::InternalError(format!("Failed to parse handlers: {}", e))
            })?;

        let mut result = Vec::new();
        for (event_name, handlers_list) in handlers_data {
            let event = HookEvent::parse(&event_name)
                .ok_or_else(|| ScriptError::InvalidEventName(event_name.clone()))?;

            for handler_data in handlers_list {
                let callback_id = handler_data["callbackId"]
                    .as_str()
                    .ok_or_else(|| ScriptError::InternalError("Missing callbackId".to_string()))?
                    .to_string();

                let filter = match handler_data["filter"].as_str() {
                    Some(filter_str) => Some(UrlFilter::new(filter_str, path)?),
                    None => None,
                };

                result.push((
                    event,
                    EventHandler {
                        callback_id,
                        filter,
                        script_path: path.to_owned(),
                    },
                ));
            }
        }

        Ok(result)
    }

    /// Execute handlers for a specific event.
    ///
    /// Returns `Ok(false)` when a handler stopped propagation.
    pub fn execute_handlers<C: EventContext>(
        &mut self,
        event: HookEvent,
        ctx: &mut C,
        effective_script_files: &HashMap<String, bool>,
    ) -> ScriptResult<bool> {
        let Self {
            vm,
            handlers,
            timeout,
        } = self;
        let vm = &mut **vm;
        let timeout = *timeout;

        let Some(event_handlers) = handlers.get(&event) else {
            return Ok(true); // No handlers, continue
        };

        // Handler contract:
        // - handlers run in registration order;
        // - each handler's context mutations are applied before its return
        //   value is inspected, so a handler that mutates `ctx` and then returns
        //   `false` (stop) still has its mutation applied;
        // - a handler that throws or times out is logged and skipped, and its
        //   mutations are discarded, so a broken script does not abort the
        //   remaining handlers.
        for handler in event_handlers {
            // Check if the script file is enabled. Keys come from config, which
            // stores enable/disable by file name; the loader only loads
            // top-level `.js` files (no subdirectories), so basenames are
            // unique and cannot collide. An entry absent from the map means the
            // user set no preference, so it defaults to enabled (new scripts are
            // on by default).
            let filename = handler
                .script_path
                .file_name()
                .and_then(|f| f.to_str())
                .unwrap_or("");
            let is_enabled = effective_script_files
                .get(filename)
                .copied()
                .unwrap_or(true);

            if !is_enabled {
                tracing::debug!(
                    script = ?handler.script_path,
                    "Skipping disabled script: {}",
                    filename
                );
                continue;
            }

            // Serialize current context to JSON (updated after each handler)
            let ctx_json = ctx.to_json()?;

            // Check URL filter if present
            if let Some(ref filter) = handler.filter
                && let Some(url) = ctx_json.get("url").and_then(|v| v.as_str())
                && !filter.matches(url)
            {
                continue;
            }

            // Defense-in-depth: `callback_id` is generated as `__callback_<n>`
            // and round-tripped through JSON. Validate it before splicing it
            // into JS source as a bare identifier so a tampered handler entry
            // cannot construct arbitrary code at this call site.
            if !is_valid_callback_id(&handler.callback_id) {
                tracing::error!(
                    script = ?handler.script_path,
                    "Rejecting handler with invalid callback id: {:?}",
                    handler.callback_id
                );
                continue;
            }

            // Execute handler with timeout
            let callback_code = format!(
                "(function() {{
                    const ctx = {};
                    const result = {}(ctx);
                    return {{ result: result, ctx: ctx }};
                }})()",
                serde_json::to_string(&ctx_json)?,
                handler.callback_id
            );

            let result = match eval(vm, timeout, "<dwso:callback>", &callback_code) {
                Ok(v) => v,
                Err(e) => {
                    tracing::error!(
                        script = ?handler.script_path,
                        "Script execution error: {}",
                        e
                    );
                    flush_log_buffer(vm, timeout, &handler.script_path);
                    continue; // Continue to next handler on error
                }
            };

            // Flush dwso.log() messages to tracing
            flush_log_buffer(vm, timeout, &handler.script_path);

            // Update context from modified JavaScript object
            if let Some(modified_ctx) = result.get("ctx") {
                *ctx = C::from_json(modified_ctx.clone())?;
            }

            // Check if handler returned false (stop propagation). Context
            // mutations above are applied first, then the stop is honored.
            if let Some(false) = result.get("result").and_then(|v| v.as_bool()) {
                tracing::debug!(
                    event = ?event,
                    script = ?handler.script_path,
                    "Handler stopped propagation"
                );
                return Ok(false); // Stop processing
            }
        }

        Ok(true) // Continue processing
    }

    /// Run V8 foreground tasks queued by the platform (GC and similar).
    /// Call between events.
    pub fn pump(&mut self) {
        self.vm.pump();
    }

    /// Get handler count for an event (for testing)
    #[cfg(test)]
    pub fn handler_count(&self, event: HookEvent) -> usize {
        self.handlers.get(&event).map_or(0, Vec::len)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::script::events::{
        AuthRequiredContext, BeforeRequestContext, CompletedContext, HeadersReceivedContext,
    };
    use std::time::Instant;
    use tempfile::TempDir;

    const SECS_30: Option<Duration> = Some(Duration::from_secs(30));

    fn write_script(dir: &TempDir, name: &str, source: &str) -> PathBuf {
        let path = dir.path().join(name);
        std::fs::write(&path, source).unwrap();
        path
    }

    /// Engine with one script loaded from `source`.
    fn engine_with(timeout: Option<Duration>, source: &str) -> (ScriptEngine, TempDir) {
        let dir = TempDir::new().unwrap();
        let path = write_script(&dir, "test.js", source);
        let mut engine = ScriptEngine::new(timeout, VmLimits::default()).unwrap();
        engine.load_script(&path).unwrap();
        (engine, dir)
    }

    fn before_request(url: &str) -> BeforeRequestContext {
        BeforeRequestContext {
            url: url.to_string(),
            headers: HashMap::new(),
            user_agent: None,
            download_id: None,
        }
    }

    fn run_before_request(
        engine: &mut ScriptEngine,
        ctx: &mut BeforeRequestContext,
    ) -> ScriptResult<bool> {
        engine.execute_handlers(HookEvent::BeforeRequest, ctx, &HashMap::new())
    }

    #[test]
    fn test_is_valid_callback_id() {
        assert!(is_valid_callback_id("__callback_0"));
        assert!(is_valid_callback_id("__callback_12345"));
        assert!(!is_valid_callback_id("__callback_"));
        assert!(!is_valid_callback_id("__callback_1a"));
        assert!(!is_valid_callback_id("evil(); //"));
        assert!(!is_valid_callback_id("globalThis.x"));
        assert!(!is_valid_callback_id(""));
    }

    #[test]
    fn url_filter_substring_vs_regex() {
        let script = Path::new("test.js");

        // No `*`, `^` or `$`: an escaped, unanchored substring.
        let substring = UrlFilter::new("pbs.twimg.com", script).unwrap();
        assert!(substring.matches("https://pbs.twimg.com/media/image.jpg"));
        assert!(!substring.matches("https://example.com/file.zip"));
        // `.` is literal in a substring filter.
        assert!(!substring.matches("https://pbsXtwimgXcom/media/image.jpg"));
        // `+` is only literal in a substring filter, not a quantifier.
        assert!(
            UrlFilter::new("a+b", script)
                .unwrap()
                .matches("https://x/a+b")
        );

        let regex = UrlFilter::new("^https://.*\\.twimg\\.com", script).unwrap();
        assert!(regex.matches("https://pbs.twimg.com/media/image.jpg"));
        assert!(regex.matches("https://video.twimg.com/video.mp4"));
        assert!(!regex.matches("http://pbs.twimg.com/image.jpg"));

        assert!(matches!(
            UrlFilter::new("^(", script),
            Err(ScriptError::InvalidFilter { .. })
        ));
    }

    #[test]
    fn timeout_from_secs_zero_means_no_limit() {
        assert_eq!(timeout_from_secs(0), None);
        assert_eq!(timeout_from_secs(30), Some(Duration::from_secs(30)));
    }

    /// beforeRequest handlers may change the URL, headers and user agent; the
    /// download id is passed through; `dwso.log` output is flushed.
    #[test]
    fn before_request_changes_are_applied() {
        let (mut engine, _dir) = engine_with(
            SECS_30,
            r#"
            dwso.on('beforeRequest', function(e) {
                dwso.log('Handler called');
                e.url = 'https://modified.com/file.zip';
                e.headers['X-Custom'] = 'test';
                e.userAgent = 'UA/2';
                return true;
            });
            "#,
        );
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 1);

        let mut ctx = before_request("https://example.com/file.zip");
        ctx.download_id = Some("id-1".to_string());
        assert!(run_before_request(&mut engine, &mut ctx).unwrap());

        assert_eq!(ctx.url, "https://modified.com/file.zip");
        assert_eq!(ctx.headers.get("X-Custom"), Some(&"test".to_string()));
        assert_eq!(ctx.user_agent.as_deref(), Some("UA/2"));
        assert_eq!(ctx.download_id.as_deref(), Some("id-1"));
        // The handler's log line was already flushed.
        assert!(take_log_messages(&mut *engine.vm, engine.timeout).is_empty());
    }

    /// authRequired: the handler sees empty credentials and may supply both.
    #[test]
    fn auth_required_handler_supplies_credentials() {
        let (mut engine, _dir) = engine_with(
            SECS_30,
            r#"
            dwso.on('authRequired', function(e) {
                if (e.username !== null || e.password !== null || e.realm !== 'files') {
                    throw new Error('unexpected context');
                }
                e.username = 'user';
                e.password = 'secret';
                return true;
            }, 'files.example.com');
            "#,
        );
        let mut ctx = AuthRequiredContext {
            url: "https://files.example.com/a.zip".to_string(),
            realm: Some("files".to_string()),
            username: None,
            password: None,
        };
        assert!(
            engine
                .execute_handlers(HookEvent::AuthRequired, &mut ctx, &HashMap::new())
                .unwrap()
        );
        assert_eq!(ctx.username.as_deref(), Some("user"));
        assert_eq!(ctx.password.as_deref(), Some("secret"));
    }

    /// completed: the handler's `newFilename` and `moveToPath` reach the
    /// context; the file facts stay as they were.
    #[test]
    fn completed_handler_sets_rename_and_move() {
        let (mut engine, _dir) = engine_with(
            SECS_30,
            r#"
            dwso.on('completed', function(e) {
                if (e.newFilename !== null || e.moveToPath !== null || e.savePath !== 'dl') {
                    throw new Error('unexpected context');
                }
                e.newFilename = 'renamed.zip';
                e.moveToPath = 'archive';
                return true;
            });
            "#,
        );
        let mut ctx = CompletedContext {
            url: "https://example.com/f.zip".to_string(),
            filename: "f.zip".to_string(),
            save_path: "dl".to_string(),
            new_filename: None,
            move_to_path: None,
            size: 10,
            duration: Some(2.5),
        };
        assert!(
            engine
                .execute_handlers(HookEvent::Completed, &mut ctx, &HashMap::new())
                .unwrap()
        );
        assert_eq!(ctx.new_filename.as_deref(), Some("renamed.zip"));
        assert_eq!(ctx.move_to_path.as_deref(), Some("archive"));
        assert_eq!(ctx.url, "https://example.com/f.zip");
        assert_eq!(ctx.filename, "f.zip");
        assert_eq!(ctx.save_path, "dl");
        assert_eq!(ctx.size, 10);
        assert_eq!(ctx.duration, Some(2.5));
    }

    /// headersReceived handlers see the response fields in camelCase. The
    /// event is read-only because the caller discards the context.
    #[test]
    fn headers_received_handler_sees_response_fields() {
        let (mut engine, _dir) = engine_with(
            SECS_30,
            r#"
            dwso.on('onHeadersReceived', function(e) {
                return !(e.status === 200 && e.contentLength === 1024
                    && e.contentType === 'application/zip' && e.lastModified === null
                    && e.headers['etag'] === 'x');
            });
            "#,
        );
        let mut headers = HashMap::new();
        headers.insert("etag".to_string(), "x".to_string());
        let mut ctx = HeadersReceivedContext {
            url: "https://example.com/f.zip".to_string(),
            status: 200,
            headers,
            content_length: Some(1024),
            etag: Some("x".to_string()),
            last_modified: None,
            content_type: Some("application/zip".to_string()),
        };
        let proceed = engine
            .execute_handlers(HookEvent::HeadersReceived, &mut ctx, &HashMap::new())
            .unwrap();
        assert!(!proceed, "handler did not see the expected fields");
    }

    /// `false` stops later handlers but keeps the stopping handler's own
    /// mutations.
    #[test]
    fn handler_stop_propagation_keeps_mutations() {
        let (mut engine, _dir) = engine_with(
            SECS_30,
            r#"
            dwso.on('beforeRequest', function(e) {
                e.headers['First'] = '1';
                return false;
            });
            dwso.on('beforeRequest', function(e) {
                e.url = 'https://modified.com';
                return true;
            });
            "#,
        );
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 2);

        let mut ctx = before_request("https://example.com/file.zip");
        assert!(!run_before_request(&mut engine, &mut ctx).unwrap());

        assert_eq!(ctx.url, "https://example.com/file.zip");
        assert_eq!(ctx.headers.get("First"), Some(&"1".to_string()));
    }

    #[test]
    fn handlers_run_in_registration_order_and_see_earlier_changes() {
        let (mut engine, _dir) = engine_with(
            SECS_30,
            r#"
            dwso.on('beforeRequest', function(e) { e.url += 'a'; });
            dwso.on('beforeRequest', function(e) { e.url += 'b'; });
            dwso.on('beforeRequest', function(e) { e.url += 'c'; });
            "#,
        );
        let mut ctx = before_request("u");
        assert!(run_before_request(&mut engine, &mut ctx).unwrap());
        assert_eq!(ctx.url, "uabc");
    }

    /// A handler that throws or times out is skipped, its mutations are
    /// discarded, and the remaining handlers still run.
    #[test]
    fn throw_and_timeout_discard_mutations_but_later_handlers_run() {
        let (mut engine, _dir) = engine_with(
            Some(Duration::from_millis(150)),
            r#"
            dwso.on('beforeRequest', function(e) {
                e.headers['Thrown'] = '1';
                throw new Error('boom');
            });
            dwso.on('beforeRequest', function(e) {
                e.headers['Looped'] = '1';
                while (true) {}
            });
            dwso.on('beforeRequest', function(e) {
                e.headers['Last'] = '1';
            });
            "#,
        );
        let mut ctx = before_request("https://example.com/file.zip");
        assert!(run_before_request(&mut engine, &mut ctx).unwrap());
        assert_eq!(ctx.headers.len(), 1, "{:?}", ctx.headers);
        assert_eq!(ctx.headers.get("Last"), Some(&"1".to_string()));
    }

    /// A handler that loops forever must be terminated by the watchdog, and
    /// the runtime must remain usable afterwards (a pending termination left
    /// behind would poison the next execution).
    #[test]
    fn timeout_terminates_and_engine_recovers() {
        let dir = TempDir::new().unwrap();
        let mut engine =
            ScriptEngine::new(Some(Duration::from_millis(150)), VmLimits::default()).unwrap();
        let loop_path = write_script(
            &dir,
            "loop.js",
            "dwso.on('beforeRequest', function(e){ while(true){} });",
        );
        engine.load_script(&loop_path).unwrap();

        let started = Instant::now();
        let mut ctx = before_request("https://example.com/file.zip");
        // Times out internally; execute_handlers logs and continues.
        assert!(run_before_request(&mut engine, &mut ctx).unwrap());
        assert!(started.elapsed() < Duration::from_secs(10));

        engine.clear_handlers();
        let ok_path = write_script(
            &dir,
            "ok.js",
            "dwso.on('beforeRequest', function(e){ e.url = 'https://recovered.com'; return true; });",
        );
        engine.load_script(&ok_path).unwrap();

        let mut ctx2 = before_request("https://example.com/file.zip");
        run_before_request(&mut engine, &mut ctx2).unwrap();
        assert_eq!(ctx2.url, "https://recovered.com");
    }

    /// A script that loops while loading is stopped by the same timeout and
    /// registers nothing.
    #[test]
    fn load_timeout_registers_nothing() {
        let dir = TempDir::new().unwrap();
        let mut engine =
            ScriptEngine::new(Some(Duration::from_millis(150)), VmLimits::default()).unwrap();
        let path = write_script(
            &dir,
            "loop.js",
            "dwso.on('beforeRequest', function(e){}); while(true){}",
        );
        assert!(engine.load_script(&path).is_err());
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 0);

        let ok = write_script(&dir, "ok.js", "dwso.on('beforeRequest', function(e){});");
        engine.load_script(&ok).unwrap();
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 1);
    }

    #[test]
    fn no_timeout_lets_a_slow_handler_finish() {
        let (mut engine, _dir) = engine_with(
            timeout_from_secs(0),
            r#"
            dwso.on('beforeRequest', function(e) {
                const s = Date.now();
                while (Date.now() - s < 200) {}
                e.url = 'https://slow.example/';
            });
            "#,
        );
        let mut ctx = before_request("https://example.com/file.zip");
        run_before_request(&mut engine, &mut ctx).unwrap();
        assert_eq!(ctx.url, "https://slow.example/");
    }

    /// A handler that exhausts the heap is skipped and the same VM keeps
    /// working; no runtime re-creation is needed.
    #[test]
    fn heap_limit_handler_is_skipped_and_engine_recovers() {
        let (mut engine, _dir) = engine_with(
            // The timeout is only a safety net so a regression fails instead
            // of eating memory.
            SECS_30,
            r#"
            dwso.on('beforeRequest', function(e) {
                e.headers['Heap'] = '1';
                const a = [];
                while (true) a.push({x: a.length});
            });
            dwso.on('beforeRequest', function(e) { e.headers['After'] = '1'; });
            "#,
        );
        let mut ctx = before_request("https://example.com/file.zip");
        assert!(run_before_request(&mut engine, &mut ctx).unwrap());
        assert_eq!(ctx.headers.len(), 1, "{:?}", ctx.headers);
        assert_eq!(ctx.headers.get("After"), Some(&"1".to_string()));
    }

    #[test]
    fn url_filter_conditional_execution() {
        let (mut engine, _dir) = engine_with(
            SECS_30,
            r#"
            dwso.on('beforeRequest', function(e) {
                e.headers['X-Twitter'] = 'yes';
                return true;
            }, 'twimg.com');
            dwso.on('beforeRequest', function(e) {
                e.headers['X-Jpg'] = 'yes';
            }, '\\.jpg$');
            "#,
        );

        let mut matching = before_request("https://pbs.twimg.com/image.jpg");
        run_before_request(&mut engine, &mut matching).unwrap();
        assert_eq!(matching.headers.get("X-Twitter"), Some(&"yes".to_string()));
        assert_eq!(matching.headers.get("X-Jpg"), Some(&"yes".to_string()));

        let mut other = before_request("https://example.com/file.zip");
        run_before_request(&mut engine, &mut other).unwrap();
        assert!(other.headers.is_empty());

        // The substring filter does not act as a regex: the dot is literal.
        let mut lookalike = before_request("https://pbs.twimgXcom/file.zip");
        run_before_request(&mut engine, &mut lookalike).unwrap();
        assert!(lookalike.headers.is_empty());
    }

    #[test]
    fn disabled_script_file_is_skipped() {
        let dir = TempDir::new().unwrap();
        let mut engine = ScriptEngine::new(SECS_30, VmLimits::default()).unwrap();
        for (name, header) in [("a.js", "A"), ("b.js", "B")] {
            let path = write_script(
                &dir,
                name,
                &format!(
                    "dwso.on('beforeRequest', function(e) {{ e.headers['{header}'] = '1'; }});"
                ),
            );
            engine.load_script(&path).unwrap();
        }

        let mut files = HashMap::new();
        files.insert("a.js".to_string(), false);
        // An explicit `true` and an absent entry both mean enabled.
        files.insert("other.js".to_string(), true);

        let mut ctx = before_request("https://example.com/file.zip");
        engine
            .execute_handlers(HookEvent::BeforeRequest, &mut ctx, &files)
            .unwrap();
        assert_eq!(ctx.headers.len(), 1, "{:?}", ctx.headers);
        assert!(ctx.headers.contains_key("B"));
    }

    #[test]
    fn failed_script_handlers_not_adopted_by_next_script() {
        let dir = TempDir::new().unwrap();
        let mut engine = ScriptEngine::new(SECS_30, VmLimits::default()).unwrap();

        let script_a = write_script(
            &dir,
            "a.js",
            "dwso.on('beforeRequest', function(e){ return true; }); throw new Error('x');",
        );
        assert!(engine.load_script(&script_a).is_err());
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 0);

        // Script B registers nothing; it must not inherit script A's leaked handler.
        let script_b = write_script(&dir, "b.js", "// no handlers here");
        engine.load_script(&script_b).unwrap();
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 0);
    }

    #[test]
    fn unknown_event_registers_nothing() {
        let dir = TempDir::new().unwrap();
        let mut engine = ScriptEngine::new(SECS_30, VmLimits::default()).unwrap();
        let path = write_script(
            &dir,
            "a.js",
            "dwso.on('beforeRequest', function(e){ return true; }); \
             dwso.on('noSuchEvent', function(e){ return true; });",
        );
        assert!(matches!(
            engine.load_script(&path),
            Err(ScriptError::InvalidEventName(name)) if name == "noSuchEvent"
        ));
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 0);
    }

    #[test]
    fn invalid_filter_registers_nothing() {
        let dir = TempDir::new().unwrap();
        let mut engine = ScriptEngine::new(SECS_30, VmLimits::default()).unwrap();
        let path = write_script(
            &dir,
            "a.js",
            "dwso.on('beforeRequest', function(e){ return true; }); \
             dwso.on('beforeRequest', function(e){ return true; }, '^(');",
        );
        assert!(matches!(
            engine.load_script(&path),
            Err(ScriptError::InvalidFilter { .. })
        ));
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 0);
    }

    #[test]
    fn non_function_callback_registers_nothing() {
        let dir = TempDir::new().unwrap();
        let mut engine = ScriptEngine::new(SECS_30, VmLimits::default()).unwrap();
        let path = write_script(&dir, "a.js", "dwso.on('beforeRequest', 'nope');");
        assert!(engine.load_script(&path).is_err());
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 0);
    }

    #[test]
    fn dwso_global_registers() {
        let dir = TempDir::new().unwrap();
        let mut engine = ScriptEngine::new(SECS_30, VmLimits::default()).unwrap();

        let new = write_script(
            &dir,
            "new.js",
            "dwso.on('beforeRequest', function(e){ return true; });",
        );
        engine.load_script(&new).unwrap();
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 1);
    }

    #[test]
    fn event_aliases_register_for_the_canonical_event() {
        let (engine, _dir) = engine_with(
            SECS_30,
            r#"
            dwso.on('onBeforeRequest', function(e){});
            dwso.on('complete', function(e){});
            dwso.on('onCompleted', function(e){});
            dwso.on('errorOccurred', function(e){});
            "#,
        );
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 1);
        assert_eq!(engine.handler_count(HookEvent::Completed), 2);
        assert_eq!(engine.handler_count(HookEvent::ErrorOccurred), 1);
    }

    #[test]
    fn oversized_script_is_rejected() {
        let dir = TempDir::new().unwrap();
        let mut engine = ScriptEngine::new(SECS_30, VmLimits::default()).unwrap();
        let path = write_script(&dir, "big.js", &" ".repeat(1024 * 1024 + 1));
        assert!(matches!(
            engine.load_script(&path),
            Err(ScriptError::CompilationError { .. })
        ));
    }

    #[test]
    fn missing_script_file_is_a_read_error() {
        let dir = TempDir::new().unwrap();
        let mut engine = ScriptEngine::new(SECS_30, VmLimits::default()).unwrap();
        assert!(matches!(
            engine.load_script(&dir.path().join("missing.js")),
            Err(ScriptError::FileReadError { .. })
        ));
    }

    #[test]
    fn clear_handlers_removes_registered_handlers() {
        let (mut engine, dir) = engine_with(SECS_30, "dwso.on('beforeRequest', function(e){});");
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 1);
        engine.clear_handlers();
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 0);

        // The JS-side callback counter restarts, so a reload registers cleanly.
        engine.load_script(&dir.path().join("test.js")).unwrap();
        assert_eq!(engine.handler_count(HookEvent::BeforeRequest), 1);
        let mut ctx = before_request("u");
        assert!(run_before_request(&mut engine, &mut ctx).unwrap());
    }

    /// `dwso.log` and `console.*` share one buffer; `warn`, `error` and
    /// `debug` add a level prefix, `log` and `info` add nothing.
    #[test]
    fn log_and_console_prefixes() {
        let mut engine = ScriptEngine::new(SECS_30, VmLimits::default()).unwrap();
        eval(
            &mut *engine.vm,
            engine.timeout,
            "<test>",
            r#"
            dwso.log('plain');
            dwso.log(42);
            console.log('a', 1, 'b');
            console.info('info');
            console.warn('careful');
            console.error('bad');
            console.debug('detail');
            "#,
        )
        .unwrap();
        assert_eq!(
            take_log_messages(&mut *engine.vm, engine.timeout),
            [
                "plain",
                "42",
                "a 1 b",
                "info",
                "[WARN] careful",
                "[ERROR] bad",
                "[DEBUG] detail",
            ]
        );
        assert!(take_log_messages(&mut *engine.vm, engine.timeout).is_empty());
    }

    #[test]
    fn log_buffer_is_bounded() {
        let mut engine = ScriptEngine::new(SECS_30, VmLimits::default()).unwrap();
        eval(
            &mut *engine.vm,
            engine.timeout,
            "<test>",
            "for (let i = 0; i < 5000; i++) dwso.log(i);",
        )
        .unwrap();
        assert_eq!(
            take_log_messages(&mut *engine.vm, engine.timeout).len(),
            1000
        );
    }

    #[test]
    fn config_get_stub_returns_undefined() {
        let (mut engine, _dir) = engine_with(
            SECS_30,
            "dwso.on('beforeRequest', function(e) { e.url = String(dwso.config.get('x')); });",
        );
        let mut ctx = before_request("u");
        run_before_request(&mut engine, &mut ctx).unwrap();
        assert_eq!(ctx.url, "undefined");
    }

    #[test]
    fn pump_between_events_keeps_the_engine_working() {
        let (mut engine, _dir) = engine_with(
            SECS_30,
            "dwso.on('beforeRequest', function(e) { e.url += '!'; });",
        );
        let mut ctx = before_request("u");
        for _ in 0..3 {
            run_before_request(&mut engine, &mut ctx).unwrap();
            engine.pump();
        }
        assert_eq!(ctx.url, "u!!!");
    }
}
