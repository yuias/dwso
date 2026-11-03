//! Script hook system for download events.
//!
//! - [`ScriptManager`]: loads the scripts and triggers hooks
//! - [`engine::ScriptEngine`]: the `dwso` global and handler execution on a
//!   [`vm::JsVm`]
//! - [`loader`]: finds the script files and computes the per-file enable map
//! - [`executor`]: the thread that owns the manager, and its request type
//! - [`sender`]: async helper to talk to that thread
//! - [`events`], [`error`]: context and error types
//!
//! The JavaScript runtime is single-threaded and not `Send`, so callers do not
//! hold a `ScriptManager` directly: [`executor::spawn_executor`] runs it on a
//! dedicated thread and hands back a channel of [`executor::ScriptRequest`]s.

mod api;
pub mod engine;
pub mod error;
pub mod events;
pub mod executor;
pub mod loader;
pub mod sender;
pub mod vm;
pub mod vm_deno;

use crate::app::config::Scripts;
use crate::paths::ConfigDir;
use engine::{ScriptEngine, timeout_from_secs};
use error::{ScriptError, ScriptResult};
use events::{
    AuthRequiredContext, BeforeRequestContext, CompletedContext, ErrorContext,
    HeadersReceivedContext, HookEvent, ProgressContext,
};
use loader::ScriptLoader;
use std::collections::HashMap;
use vm::VmLimits;

/// Loads the scripts of a config directory and runs their hooks.
pub struct ScriptManager {
    engine: ScriptEngine,
    loader: ScriptLoader,
}

impl ScriptManager {
    /// Creates the engine from `[scripts]`: its timeout (0 = no limit) and heap
    /// growth factor, and the scripts directory resolved against `config_dir`.
    /// No script is loaded yet; see [`Self::load_all_scripts`].
    pub fn new(config: &Scripts, config_dir: &ConfigDir) -> ScriptResult<Self> {
        let loader = ScriptLoader::new(config_dir.resolve_relative(&config.directory));
        let engine = ScriptEngine::new(
            timeout_from_secs(config.timeout_secs),
            VmLimits::with_heap_growth_factor(config.heap_growth_factor()),
        )?;

        Ok(Self { engine, loader })
    }

    /// Loads every script of the scripts directory, in file-name order, after
    /// clearing the handlers of an earlier load. Which scripts run is decided
    /// at execution time by the per-file enable map, not here.
    ///
    /// A single bad script never stops the others from loading: every file is
    /// attempted, and each failure is logged. The return value still reports
    /// failure (aggregating every message) so a caller, notably a daemon
    /// `script reload`, can tell the client something needs fixing instead of
    /// silently loading fewer handlers than expected.
    pub fn load_all_scripts(&mut self) -> ScriptResult<()> {
        self.engine.clear_handlers();

        let mut failures: Vec<String> = Vec::new();
        for script_path in self.loader.list_scripts()? {
            if let Err(e) = self.engine.load_script(&script_path) {
                tracing::error!("Failed to load script {:?}: {}", script_path, e);
                failures.push(e.to_string());
            }
        }

        if failures.is_empty() {
            Ok(())
        } else {
            Err(ScriptError::InternalError(format!(
                "{} script(s) failed to load: {}",
                failures.len(),
                failures.join("; ")
            )))
        }
    }

    /// Runs V8 foreground tasks queued by the platform; call between events.
    pub fn pump(&mut self) {
        self.engine.pump();
    }

    /// `effective_script_files` is [`loader::effective_script_files`] of the
    /// task's folder; the same goes for every trigger below.
    pub fn trigger_before_request(
        &mut self,
        ctx: &mut BeforeRequestContext,
        effective_script_files: &HashMap<String, bool>,
    ) -> ScriptResult<()> {
        self.engine
            .execute_handlers(HookEvent::BeforeRequest, ctx, effective_script_files)?;
        Ok(())
    }

    /// Handlers receive a copy of `ctx`; nothing they change is visible to the
    /// caller.
    pub fn trigger_headers_received(
        &mut self,
        ctx: &HeadersReceivedContext,
        effective_script_files: &HashMap<String, bool>,
    ) -> ScriptResult<()> {
        let mut ctx = ctx.clone();
        self.engine.execute_handlers(
            HookEvent::HeadersReceived,
            &mut ctx,
            effective_script_files,
        )?;
        Ok(())
    }

    pub fn trigger_auth_required(
        &mut self,
        ctx: &mut AuthRequiredContext,
        effective_script_files: &HashMap<String, bool>,
    ) -> ScriptResult<()> {
        self.engine
            .execute_handlers(HookEvent::AuthRequired, ctx, effective_script_files)?;
        Ok(())
    }

    pub fn trigger_completed(
        &mut self,
        ctx: &mut CompletedContext,
        effective_script_files: &HashMap<String, bool>,
    ) -> ScriptResult<()> {
        self.engine
            .execute_handlers(HookEvent::Completed, ctx, effective_script_files)?;
        Ok(())
    }

    /// Fire-and-forget: handlers get a copy of `ctx`.
    pub fn trigger_error(
        &mut self,
        ctx: &ErrorContext,
        effective_script_files: &HashMap<String, bool>,
    ) -> ScriptResult<()> {
        let mut ctx = ctx.clone();
        self.engine
            .execute_handlers(HookEvent::ErrorOccurred, &mut ctx, effective_script_files)?;
        Ok(())
    }

    /// Fire-and-forget: handlers get a copy of `ctx`.
    pub fn trigger_progress(
        &mut self,
        ctx: &ProgressContext,
        effective_script_files: &HashMap<String, bool>,
    ) -> ScriptResult<()> {
        let mut ctx = ctx.clone();
        self.engine
            .execute_handlers(HookEvent::Progress, &mut ctx, effective_script_files)?;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::paths::{Lookup, resolve};
    use tempfile::TempDir;

    /// A config directory with the default `scripts` directory holding `files`.
    fn manager_with(scripts: Scripts, files: &[(&str, &str)]) -> (ScriptManager, TempDir) {
        let tmp = TempDir::new().unwrap();
        let dir = resolve(&Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        })
        .unwrap();
        let scripts_dir = dir.resolve_relative(&scripts.directory);
        std::fs::create_dir_all(&scripts_dir).unwrap();
        for (name, source) in files {
            std::fs::write(scripts_dir.join(name), source).unwrap();
        }
        (ScriptManager::new(&scripts, &dir).unwrap(), tmp)
    }

    fn before_request(url: &str) -> BeforeRequestContext {
        BeforeRequestContext {
            url: url.to_string(),
            headers: HashMap::new(),
            user_agent: None,
            download_id: None,
        }
    }

    fn headers_received() -> HeadersReceivedContext {
        HeadersReceivedContext {
            url: "https://example.com/f".into(),
            status: 200,
            headers: HashMap::new(),
            content_length: None,
            etag: None,
            last_modified: None,
            content_type: None,
        }
    }

    #[test]
    fn scripts_load_in_file_name_order_and_run_in_that_order() {
        let (mut manager, _tmp) = manager_with(
            Scripts::default(),
            &[
                (
                    "02_second.js",
                    "dwso.on('beforeRequest', e => { e.url += '&second'; });",
                ),
                (
                    "01_first.js",
                    "dwso.on('beforeRequest', e => { e.url += '?first'; });",
                ),
                (
                    "notes.txt",
                    "dwso.on('beforeRequest', e => { e.url += '#txt'; });",
                ),
            ],
        );
        manager.load_all_scripts().unwrap();

        let mut ctx = before_request("https://example.com/f");
        manager
            .trigger_before_request(&mut ctx, &HashMap::new())
            .unwrap();

        assert_eq!(ctx.url, "https://example.com/f?first&second");
    }

    #[test]
    fn a_missing_scripts_directory_is_created_and_loads_nothing() {
        let tmp = TempDir::new().unwrap();
        let dir = resolve(&Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        })
        .unwrap();
        let mut manager = ScriptManager::new(&Scripts::default(), &dir).unwrap();

        manager.load_all_scripts().unwrap();

        assert!(tmp.path().join("scripts").is_dir());
    }

    #[test]
    fn an_absolute_scripts_directory_is_used_as_is() {
        let config_tmp = TempDir::new().unwrap();
        let dir = resolve(&Lookup {
            cli_override: Some(config_tmp.path()),
            ..Lookup::default()
        })
        .unwrap();
        let elsewhere = TempDir::new().unwrap();
        std::fs::write(
            elsewhere.path().join("a.js"),
            "dwso.on('beforeRequest', e => { e.url = 'abs'; });",
        )
        .unwrap();
        let scripts = Scripts {
            directory: elsewhere.path().to_path_buf(),
            ..Scripts::default()
        };
        let mut manager = ScriptManager::new(&scripts, &dir).unwrap();
        manager.load_all_scripts().unwrap();

        let mut ctx = before_request("u");
        manager
            .trigger_before_request(&mut ctx, &HashMap::new())
            .unwrap();

        assert_eq!(ctx.url, "abs");
        assert!(!config_tmp.path().join("scripts").exists());
    }

    #[test]
    fn a_stop_keeps_the_mutation_and_skips_later_handlers() {
        let (mut manager, _tmp) = manager_with(
            Scripts::default(),
            &[
                (
                    "first.js",
                    "dwso.on('beforeRequest', e => { e.headers['X-First'] = 'yes'; return false; });",
                ),
                (
                    "second.js",
                    "dwso.on('beforeRequest', e => { e.headers['X-Second'] = 'yes'; });",
                ),
            ],
        );
        manager.load_all_scripts().unwrap();

        let mut ctx = before_request("u");
        manager
            .trigger_before_request(&mut ctx, &HashMap::new())
            .unwrap();

        assert_eq!(ctx.headers.get("X-First").map(String::as_str), Some("yes"));
        assert_eq!(ctx.headers.get("X-Second"), None);
    }

    #[test]
    fn a_bad_script_is_reported_but_does_not_stop_the_others() {
        let (mut manager, _tmp) = manager_with(
            Scripts::default(),
            &[
                (
                    "a_good.js",
                    "dwso.on('beforeRequest', e => { e.headers['X-Good'] = 'yes'; });",
                ),
                // Missing comma: a syntax error.
                (
                    "b_bad.js",
                    "dwso.on('beforeRequest' e => { e.headers['X-Bad'] = 'yes'; });",
                ),
                (
                    "c_good.js",
                    "dwso.on('beforeRequest', e => { e.headers['X-Other'] = 'yes'; });",
                ),
            ],
        );

        let err = manager.load_all_scripts().unwrap_err();
        assert!(
            err.to_string().contains("1 script(s) failed to load"),
            "{err}"
        );

        let mut ctx = before_request("u");
        manager
            .trigger_before_request(&mut ctx, &HashMap::new())
            .unwrap();
        assert_eq!(ctx.headers.get("X-Good").map(String::as_str), Some("yes"));
        assert_eq!(ctx.headers.get("X-Other").map(String::as_str), Some("yes"));
        assert_eq!(ctx.headers.get("X-Bad"), None);
    }

    #[test]
    fn a_script_over_one_mebibyte_is_rejected_and_the_rest_still_load() {
        let big = format!("{}// padding", " ".repeat(1024 * 1024));
        let (mut manager, _tmp) = manager_with(
            Scripts::default(),
            &[
                ("a_big.js", &big),
                (
                    "b_ok.js",
                    "dwso.on('beforeRequest', e => { e.url = 'ok'; });",
                ),
            ],
        );

        let err = manager.load_all_scripts().unwrap_err();
        assert!(err.to_string().contains("size limit"), "{err}");

        let mut ctx = before_request("u");
        manager
            .trigger_before_request(&mut ctx, &HashMap::new())
            .unwrap();
        assert_eq!(ctx.url, "ok");
    }

    #[test]
    fn reload_replaces_the_handlers_of_the_earlier_load() {
        let (mut manager, tmp) = manager_with(
            Scripts::default(),
            &[("a.js", "dwso.on('beforeRequest', e => { e.url += '1'; });")],
        );
        manager.load_all_scripts().unwrap();
        std::fs::write(
            tmp.path().join("scripts").join("a.js"),
            "dwso.on('beforeRequest', e => { e.url += '2'; });",
        )
        .unwrap();
        manager.load_all_scripts().unwrap();

        let mut ctx = before_request("u");
        manager
            .trigger_before_request(&mut ctx, &HashMap::new())
            .unwrap();

        assert_eq!(ctx.url, "u2");
    }

    #[test]
    fn the_enable_map_switches_single_files_off() {
        let (mut manager, _tmp) = manager_with(
            Scripts::default(),
            &[
                ("a.js", "dwso.on('beforeRequest', e => { e.url += 'a'; });"),
                ("b.js", "dwso.on('beforeRequest', e => { e.url += 'b'; });"),
            ],
        );
        manager.load_all_scripts().unwrap();

        let mut ctx = before_request("u");
        let files = HashMap::from([("a.js".to_string(), false)]);
        manager.trigger_before_request(&mut ctx, &files).unwrap();

        assert_eq!(ctx.url, "ub");
    }

    #[test]
    fn zero_timeout_lets_a_slow_handler_finish() {
        let scripts = Scripts {
            timeout_secs: 0,
            ..Scripts::default()
        };
        let (mut manager, _tmp) = manager_with(
            scripts,
            &[(
                "slow.js",
                "dwso.on('beforeRequest', e => { \
                     const start = Date.now(); \
                     while (Date.now() - start < 200) {} \
                     e.url = 'finished'; \
                 });",
            )],
        );
        manager.load_all_scripts().unwrap();

        let mut ctx = before_request("u");
        manager
            .trigger_before_request(&mut ctx, &HashMap::new())
            .unwrap();

        assert_eq!(ctx.url, "finished");
    }

    #[test]
    fn a_handler_gets_a_copy_of_the_headers_received_context() {
        let (mut manager, _tmp) = manager_with(
            Scripts::default(),
            &[(
                "a.js",
                "dwso.on('headersReceived', e => { globalThis.seen = e.status; e.status = 999; }); \
                     dwso.on('beforeRequest', e => { e.url = 'seen=' + globalThis.seen; });",
            )],
        );
        manager.load_all_scripts().unwrap();

        let ctx = headers_received();
        manager
            .trigger_headers_received(&ctx, &HashMap::new())
            .unwrap();
        manager.pump();

        // The handler saw the real status, and its change did not come back.
        assert_eq!(ctx.status, 200);
        let mut before = before_request("u");
        manager
            .trigger_before_request(&mut before, &HashMap::new())
            .unwrap();
        assert_eq!(before.url, "seen=200");
    }
}
