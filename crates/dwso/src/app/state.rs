//! State shared by every front end of the engine: the configuration, where it
//! lives, and the script executor.

use super::config::Config;
use crate::paths::ConfigDir;
use crate::script::executor::{self, ScriptRequest};
use anyhow::{Result, anyhow};
use std::sync::{Arc, mpsc};
use std::time::Duration;
use tokio::sync::{Notify, RwLock};

#[derive(Clone)]
pub struct AppState {
    pub config: Arc<RwLock<Config>>,
    pub config_dir: ConfigDir,
    /// The one lock that orders queue saves in this process. Only
    /// `DownloadManager::save_to_store` takes it, and a caller must never hold
    /// it across that call (the mutex is not reentrant).
    pub save_lock: Arc<tokio::sync::Mutex<()>>,
    /// Channel sender for script execution requests
    ///
    /// When Some, scripts are enabled and requests are sent to the executor thread.
    /// The executor thread runs in a separate OS thread with its own ScriptManager.
    pub script_sender: Option<mpsc::Sender<ScriptRequest>>,
    /// Signalled after anything changed that a front end shows and that
    /// emits no download event: a mutating pipe request, a configuration
    /// write, a `Session` operation. A signal for a change that did not
    /// happen only costs a rebuild of the view; a missing one leaves it stale.
    /// Clones of the state share it, and `notify_one` keeps a permit until the
    /// single consumer waits.
    pub changed: Arc<Notify>,
}

impl AppState {
    /// State without a script executor.
    pub fn new(config: Config, config_dir: ConfigDir) -> Self {
        Self {
            config: Arc::new(RwLock::new(config)),
            config_dir,
            save_lock: Arc::new(tokio::sync::Mutex::new(())),
            script_sender: None,
            changed: Arc::new(Notify::new()),
        }
    }

    /// State with a script executor when `[scripts] enabled` is set. When the
    /// executor cannot start, scripting stays off (logged) instead of leaving
    /// a sender that nothing answers.
    pub async fn new_with_scripts(config: Config, config_dir: ConfigDir) -> Result<Self> {
        let mut state = Self::new(config, config_dir);
        let scripts = state.config.read().await.scripts.clone();
        if scripts.enabled {
            let dir = state.config_dir.clone();
            // Starting the executor waits for its thread to create the VM.
            let started =
                tokio::task::spawn_blocking(move || executor::spawn_executor(&scripts, &dir))
                    .await
                    .map_err(|e| anyhow!("script executor start task failed: {e}"))?;
            match started {
                Ok(sender) => {
                    tracing::info!("Script executor thread ready");
                    state.script_sender = Some(sender);
                }
                Err(e) => tracing::warn!("Scripting disabled: executor failed to start: {e}"),
            }
        }
        Ok(state)
    }

    /// Reload all scripts from disk
    pub async fn reload_scripts(&self) -> Result<()> {
        let Some(sender) = self.script_sender.clone() else {
            return Err(anyhow!("Scripts are not enabled"));
        };

        let (response_tx, response_rx) = mpsc::channel();

        // Send request and receive response in blocking task
        tokio::task::spawn_blocking(move || {
            sender
                .send(ScriptRequest::Reload {
                    response: response_tx,
                })
                .map_err(|e| anyhow!("Failed to send reload request: {}", e))?;

            response_rx
                .recv()
                .map_err(|e| anyhow!("Failed to receive reload response: {}", e))?
                // No extra prefix here: `ScriptError`'s own `Display` is
                // already the full detail, and the caller adds its own
                // framing around it.
                ?;

            Ok::<(), anyhow::Error>(())
        })
        .await
        .map_err(|e| anyhow!("Blocking task failed: {}", e))??;

        tracing::info!("Scripts reloaded successfully");
        Ok(())
    }

    /// Wait for every script request queued before this call to finish
    /// processing.
    ///
    /// Returns immediately when scripts are disabled (no executor thread).
    /// On timeout, logs a warning and returns without waiting further.
    pub async fn flush_scripts(&self, timeout: Duration) {
        let Some(sender) = self.script_sender.clone() else {
            return;
        };

        let result = tokio::task::spawn_blocking(move || {
            let (response_tx, response_rx) = mpsc::channel();
            if sender
                .send(ScriptRequest::Flush {
                    response: response_tx,
                })
                .is_err()
            {
                // Executor thread is gone; nothing to wait for.
                return Ok(());
            }
            response_rx.recv_timeout(timeout)
        })
        .await;

        match result {
            Ok(Ok(())) => {}
            Ok(Err(mpsc::RecvTimeoutError::Timeout)) => {
                tracing::warn!("Timed out waiting for script executor to flush");
            }
            // The executor dropped the reply sender, i.e. it exited mid-flush.
            Ok(Err(mpsc::RecvTimeoutError::Disconnected)) => {
                tracing::warn!("Script executor stopped before answering the flush");
            }
            Err(e) => tracing::warn!("Script flush task failed: {e}"),
        }
    }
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

    #[test]
    fn app_state_is_send_sync() {
        fn assert_send_sync<T: Send + Sync>() {}
        assert_send_sync::<AppState>();
        assert_send_sync::<crate::util::i18n::Translator>();
    }

    #[tokio::test]
    async fn flush_scripts_without_executor_returns_immediately() {
        let (_tmp, dir) = env();
        let state = AppState::new(Config::default(), dir);
        assert!(state.script_sender.is_none());

        let deadline = std::time::Instant::now() + Duration::from_secs(5);
        state.flush_scripts(Duration::from_secs(5)).await;
        assert!(std::time::Instant::now() < deadline);
    }

    #[tokio::test]
    async fn executor_starts_only_when_scripts_are_enabled() {
        let (_tmp, dir) = env();

        let mut config = Config::default();
        config.scripts.enabled = false;
        let state = AppState::new_with_scripts(config, dir.clone())
            .await
            .unwrap();
        assert!(state.script_sender.is_none());
        assert!(state.reload_scripts().await.is_err());

        let mut config = Config::default();
        config.scripts.enabled = true;
        let state = AppState::new_with_scripts(config, dir).await.unwrap();
        assert!(state.script_sender.is_some());
        state.reload_scripts().await.unwrap();
        state.flush_scripts(Duration::from_secs(5)).await;
    }
}
