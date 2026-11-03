//! The script executor thread and the requests it serves.
//!
//! The JavaScript runtime is not `Send`, so the [`ScriptManager`] lives on one
//! dedicated OS thread. Download tasks talk to it through a channel of
//! [`ScriptRequest`]s; a request that wants an answer carries its own response
//! sender.

use super::ScriptManager;
use super::error::{ScriptError, ScriptResult};
use super::events::{
    AuthRequiredContext, BeforeRequestContext, CompletedContext, ErrorContext,
    HeadersReceivedContext, ProgressContext,
};
use crate::app::config::Scripts;
use crate::paths::ConfigDir;
use std::collections::HashMap;
use std::sync::mpsc;
use std::time::Duration;

/// Request to execute a script hook, sent from download tasks to the executor
/// thread.
pub enum ScriptRequest {
    /// Modifies the context in place and returns it.
    BeforeRequest {
        ctx: BeforeRequestContext,
        effective_script_files: HashMap<String, bool>,
        response: mpsc::Sender<(BeforeRequestContext, ScriptResult<()>)>,
    },

    /// Read-only inspection of the server response: handlers get a copy of the
    /// context, so nothing they change comes back.
    HeadersReceived {
        ctx: HeadersReceivedContext,
        effective_script_files: HashMap<String, bool>,
        response: mpsc::Sender<ScriptResult<()>>,
    },

    /// Modifies the context in place (rename, move) and returns it.
    Completed {
        ctx: CompletedContext,
        effective_script_files: HashMap<String, bool>,
        response: mpsc::Sender<(CompletedContext, ScriptResult<()>)>,
    },

    /// Fire-and-forget; no response.
    Error {
        ctx: ErrorContext,
        effective_script_files: HashMap<String, bool>,
    },

    /// Fire-and-forget; no response.
    Progress {
        ctx: ProgressContext,
        effective_script_files: HashMap<String, bool>,
    },

    /// Modifies the context in place (credentials) and returns it.
    AuthRequired {
        ctx: AuthRequiredContext,
        effective_script_files: HashMap<String, bool>,
        response: mpsc::Sender<(AuthRequiredContext, ScriptResult<()>)>,
    },

    /// Reload all scripts from disk.
    Reload {
        response: mpsc::Sender<ScriptResult<()>>,
    },

    /// Barrier: the executor replies once every request queued before this
    /// one has been processed. Used to wait for fire-and-forget hooks (e.g.
    /// the error hook) without adding a response channel to each of them.
    Flush { response: mpsc::Sender<()> },
}

impl ScriptRequest {
    /// The event kind, with no context: every `ctx` variant carries task
    /// headers, which may include a secret such as a `Cookie` or
    /// `Authorization` value, so logging must never format the context itself.
    pub(crate) fn kind(&self) -> &'static str {
        match self {
            Self::BeforeRequest { .. } => "BeforeRequest",
            Self::HeadersReceived { .. } => "HeadersReceived",
            Self::Completed { .. } => "Completed",
            Self::Error { .. } => "Error",
            Self::Progress { .. } => "Progress",
            Self::AuthRequired { .. } => "AuthRequired",
            Self::Reload { .. } => "Reload",
            Self::Flush { .. } => "Flush",
        }
    }
}

impl std::fmt::Debug for ScriptRequest {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "ScriptRequest::{}", self.kind())
    }
}

/// Starts the executor thread: creates the [`ScriptManager`] on it, loads the
/// scripts, and serves requests until every returned sender is dropped.
///
/// Returns only after the manager was created, so a failure to start the
/// runtime surfaces here instead of as a channel that silently never answers.
/// A script that fails to load is logged and does not fail the start.
pub fn spawn_executor(
    scripts: &Scripts,
    config_dir: &ConfigDir,
) -> ScriptResult<mpsc::Sender<ScriptRequest>> {
    let (tx, rx) = mpsc::channel();
    let (init_tx, init_rx) = mpsc::channel();
    let scripts = scripts.clone();
    let config_dir = config_dir.clone();

    std::thread::Builder::new()
        .name("script-executor".to_string())
        .spawn(move || {
            let mut manager = match ScriptManager::new(&scripts, &config_dir) {
                Ok(manager) => {
                    let _ = init_tx.send(Ok(()));
                    manager
                }
                Err(e) => {
                    let _ = init_tx.send(Err(e));
                    return;
                }
            };

            if let Err(e) = manager.load_all_scripts() {
                tracing::error!("Failed to load scripts: {}", e);
            }
            script_executor_loop(rx, manager);
        })
        .map_err(|e| ScriptError::InternalError(format!("cannot start script executor: {e}")))?;

    init_rx.recv().map_err(|_| {
        ScriptError::InternalError("script executor exited during startup".to_string())
    })??;
    Ok(tx)
}

/// Serves requests from `rx` with `script_manager` until the channel closes
/// (all senders dropped).
pub fn script_executor_loop(rx: mpsc::Receiver<ScriptRequest>, mut script_manager: ScriptManager) {
    tracing::info!("Starting script executor loop");

    // Delayed V8 tasks (e.g. GC memory reducer) also arrive while idle, so the
    // loop wakes up periodically to run them.
    const IDLE_PUMP_INTERVAL: Duration = Duration::from_secs(5);

    let mut request_count = 0;
    loop {
        let request = match rx.recv_timeout(IDLE_PUMP_INTERVAL) {
            Ok(request) => request,
            Err(mpsc::RecvTimeoutError::Timeout) => {
                script_manager.pump();
                continue;
            }
            Err(mpsc::RecvTimeoutError::Disconnected) => break,
        };
        request_count += 1;
        tracing::debug!(
            "Processing script request #{}: {}",
            request_count,
            request.kind()
        );

        match request {
            ScriptRequest::BeforeRequest {
                mut ctx,
                effective_script_files,
                response,
            } => {
                let result =
                    script_manager.trigger_before_request(&mut ctx, &effective_script_files);
                if let Err(e) = &result {
                    tracing::error!("beforeRequest hook error: {}", e);
                }
                let _ = response.send((ctx, result));
            }

            ScriptRequest::HeadersReceived {
                ctx,
                effective_script_files,
                response,
            } => {
                let result = script_manager.trigger_headers_received(&ctx, &effective_script_files);
                if let Err(e) = &result {
                    tracing::error!("headersReceived hook error: {}", e);
                }
                let _ = response.send(result);
            }

            ScriptRequest::Completed {
                mut ctx,
                effective_script_files,
                response,
            } => {
                let result = script_manager.trigger_completed(&mut ctx, &effective_script_files);
                if let Err(e) = &result {
                    tracing::error!("completed hook error: {}", e);
                }
                let _ = response.send((ctx, result));
            }

            ScriptRequest::Error {
                ctx,
                effective_script_files,
            } => {
                if let Err(e) = script_manager.trigger_error(&ctx, &effective_script_files) {
                    tracing::error!("error hook error: {}", e);
                }
            }

            ScriptRequest::Progress {
                ctx,
                effective_script_files,
            } => {
                if let Err(e) = script_manager.trigger_progress(&ctx, &effective_script_files) {
                    tracing::error!("progress hook error: {}", e);
                }
            }

            ScriptRequest::AuthRequired {
                mut ctx,
                effective_script_files,
                response,
            } => {
                let result =
                    script_manager.trigger_auth_required(&mut ctx, &effective_script_files);
                if let Err(e) = &result {
                    tracing::error!("authRequired hook error: {}", e);
                }
                let _ = response.send((ctx, result));
            }

            ScriptRequest::Reload { response } => {
                tracing::info!("Reloading scripts from disk...");
                let result = script_manager.load_all_scripts();
                match &result {
                    Ok(()) => tracing::info!("Scripts reloaded successfully"),
                    Err(e) => tracing::error!("Failed to reload scripts: {}", e),
                }
                let _ = response.send(result);
            }

            ScriptRequest::Flush { response } => {
                // The channel is FIFO, so replying here means every request
                // queued before this one has already been processed.
                let _ = response.send(());
            }
        }

        script_manager.pump();
    }

    tracing::info!(
        "Script executor loop shutting down (processed {} requests)",
        request_count
    );
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::paths::{Lookup, resolve};
    use tempfile::TempDir;

    fn env() -> (TempDir, ConfigDir) {
        let tmp = TempDir::new().unwrap();
        let dir = resolve(&Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        })
        .unwrap();
        (tmp, dir)
    }

    fn before_request(url: &str) -> BeforeRequestContext {
        BeforeRequestContext {
            url: url.to_string(),
            headers: HashMap::new(),
            user_agent: None,
            download_id: None,
        }
    }

    fn send_before_request(
        tx: &mpsc::Sender<ScriptRequest>,
        url: &str,
    ) -> (BeforeRequestContext, ScriptResult<()>) {
        let (response, rx) = mpsc::channel();
        tx.send(ScriptRequest::BeforeRequest {
            ctx: before_request(url),
            effective_script_files: HashMap::new(),
            response,
        })
        .unwrap();
        rx.recv_timeout(Duration::from_secs(10)).expect("answer")
    }

    #[test]
    fn executor_answers_before_request_and_flush() {
        let (_tmp, dir) = env();
        let tx = spawn_executor(&Scripts::default(), &dir).unwrap();

        // No scripts: the context comes back unchanged.
        let (ctx, result) = send_before_request(&tx, "https://example.com");
        assert!(result.is_ok());
        assert_eq!(ctx.url, "https://example.com");

        let (response, rx) = mpsc::channel();
        tx.send(ScriptRequest::Flush { response }).unwrap();
        rx.recv_timeout(Duration::from_secs(5))
            .expect("flush should be answered");
    }

    #[test]
    fn loop_ends_when_all_senders_are_dropped() {
        let (_tmp, dir) = env();
        let (tx, rx) = mpsc::channel();
        let handle = std::thread::spawn(move || {
            let manager = ScriptManager::new(&Scripts::default(), &dir).unwrap();
            script_executor_loop(rx, manager);
        });

        drop(tx);

        handle.join().unwrap();
    }

    #[test]
    fn reload_request_picks_up_a_new_script() {
        let (_tmp, dir) = env();
        let tx = spawn_executor(&Scripts::default(), &dir).unwrap();
        assert_eq!(send_before_request(&tx, "u").0.url, "u");

        std::fs::write(
            dir.path().join("scripts").join("a.js"),
            "dwso.on('beforeRequest', function(e) { e.url += '!'; });",
        )
        .unwrap();
        let (response, rx) = mpsc::channel();
        tx.send(ScriptRequest::Reload { response }).unwrap();
        rx.recv_timeout(Duration::from_secs(10)).unwrap().unwrap();

        assert_eq!(send_before_request(&tx, "u").0.url, "u!");
    }

    #[test]
    fn request_debug_output_names_the_kind_only() {
        let (response, _rx) = mpsc::channel();
        let mut ctx = before_request("https://example.com");
        ctx.headers.insert("Cookie".into(), "secret-value".into());
        let request = ScriptRequest::BeforeRequest {
            ctx,
            effective_script_files: HashMap::new(),
            response,
        };

        assert_eq!(format!("{request:?}"), "ScriptRequest::BeforeRequest");
    }
}
