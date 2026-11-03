//! Start-up shared by every entry point that works on the download core.

use super::config::Config;
use super::state::AppState;
use crate::download::manager::{DownloadManager, ManagerSettings};
use crate::paths::ConfigDir;
use crate::util::i18n;
use anyhow::Result;
use uuid::Uuid;

/// Everything a front end needs to drive the core, plus what could not be
/// loaded.
///
/// A `config.toml` or `queue.json` that fails to load does not stop the
/// start: the core runs on defaults or an empty queue, and the config and queue
/// stores refuse to save over the broken file. Each entry point decides what
/// the errors mean: read-only commands go on, the TUI exits.
pub struct Core {
    pub state: AppState,
    pub manager: DownloadManager,
    /// Tasks that were `Downloading` when the previous process stopped. They
    /// are `Paused` now; the daemon resumes the ones in auto-start folders.
    pub recovered: Vec<Uuid>,
    pub config_error: Option<String>,
    pub queue_error: Option<String>,
}

impl Core {
    /// What to tell the user about files that failed to load, one message per
    /// file.
    pub fn warnings(&self) -> Vec<String> {
        let mut warnings = Vec::new();
        if let Some(e) = &self.config_error {
            warnings.push(format!(
                "Warning: {e}\nUsing the default configuration; commands that save are refused until config.toml is fixed."
            ));
        }
        if let Some(e) = &self.queue_error {
            warnings.push(format!(
                "Warning: {e}\nStarting with an empty queue; commands that save are refused until queue.json is fixed."
            ));
        }
        warnings
    }

    /// Fails when `config.toml` could not be loaded. For commands that change
    /// only the configuration, so a broken `queue.json` does not stop them.
    pub fn require_config_writable(&self) -> Result<(), &'static str> {
        if self.config_error.is_some() {
            Err("config.toml must be fixed first; nothing was changed")
        } else {
            Ok(())
        }
    }

    /// Fails when `config.toml` or `queue.json` could not be loaded. The
    /// stores refuse to save in that state anyway, but a command must not
    /// change anything in memory that it can never persist. The load error was
    /// already reported at start-up, so the message only names the file.
    pub fn require_writable(&self) -> Result<(), &'static str> {
        self.require_config_writable()?;
        if self.queue_error.is_some() {
            Err("queue.json must be fixed first; nothing was changed")
        } else {
            Ok(())
        }
    }
}

/// Loads the configuration and the queue and builds the application state and
/// the download manager: configuration, translations, scripts, manager,
/// queue, then recovery of tasks that a previous process left `Downloading`.
/// Nothing is saved.
///
/// Logging must already be set up, so the start-up messages reach the log.
pub async fn init_core(dir: &ConfigDir) -> Result<Core> {
    let config = Config::load(dir);
    let config_error = config.load_error().map(str::to_string);
    if let Some(e) = &config_error {
        tracing::error!(error = %e, "load config");
    }
    // Only a summary: a folder's default headers can carry a Cookie or
    // Authorization value.
    tracing::info!(
        folders = config.folders.len(),
        max_concurrent = config.download.max_concurrent,
        retry_count = config.download.retry_count,
        "config loaded"
    );

    i18n::init(&config.general.language, Some(&dir.locales_dir()));

    let settings = ManagerSettings::from_config(&config);
    // A config that failed to load is only defaults, so its `scripts` section
    // means nothing: do not create the scripts directory or run script code.
    let state = if config_error.is_none() {
        AppState::new_with_scripts(config, dir.clone()).await?
    } else {
        AppState::new(config, dir.clone())
    };
    let manager = DownloadManager::new(dir.clone(), state.save_lock.clone(), settings)?;

    let queue_error = match manager.load_from_store().await {
        Ok(()) => {
            tracing::info!("queue loaded");
            None
        }
        Err(e) => {
            let e = format!("{e:#}");
            tracing::error!(error = %e, "load queue");
            Some(e)
        }
    };

    // No download handle can exist yet, so a persisted `Downloading` task can
    // only mean that the previous process was interrupted.
    let recovered = manager.recover_interrupted().await;

    Ok(Core {
        state,
        manager,
        recovered,
        config_error,
        queue_error,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::download::task::{DownloadStatus, DownloadTask};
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

    #[tokio::test]
    async fn broken_config_is_reported_with_its_line_and_not_overwritten() {
        let (_tmp, dir) = env();
        let content = "[download]\nmax_concurrent = 3\nretry_count = = 1\n";
        std::fs::write(dir.config_file(), content).unwrap();

        let core = init_core(&dir).await.unwrap();

        let err = core.config_error.as_deref().expect("config error");
        assert!(err.contains("config.toml:3:15"), "{err}");
        assert!(core.queue_error.is_none());
        assert!(core.state.script_sender.is_none());
        let warnings = core.warnings();
        assert_eq!(warnings.len(), 1);
        assert!(warnings[0].contains("config.toml:3:15"), "{warnings:?}");
        assert!(core.require_writable().unwrap_err().contains("config.toml"));
        assert!(
            core.require_config_writable()
                .unwrap_err()
                .contains("config.toml")
        );
        assert_eq!(std::fs::read_to_string(dir.config_file()).unwrap(), content);
    }

    #[tokio::test]
    async fn broken_queue_is_reported_and_not_overwritten() {
        let (_tmp, dir) = env();
        std::fs::write(dir.config_file(), "[scripts]\nenabled = false\n").unwrap();
        let content = "{\"version\": 2, \"tasks\": []}";
        std::fs::write(dir.queue_file(), content).unwrap();

        let core = init_core(&dir).await.unwrap();

        assert!(core.config_error.is_none());
        assert!(core.queue_error.is_some());
        assert_eq!(core.warnings().len(), 1);
        assert!(core.require_writable().unwrap_err().contains("queue.json"));
        // A broken queue does not stop commands that change only the config.
        assert!(core.require_config_writable().is_ok());
        assert!(core.manager.save_to_store().await.is_err());
        assert_eq!(std::fs::read_to_string(dir.queue_file()).unwrap(), content);
    }

    #[tokio::test]
    async fn loads_queue_and_recovers_interrupted_downloads() {
        let (_tmp, dir) = env();
        std::fs::write(dir.config_file(), "[scripts]\nenabled = false\n").unwrap();
        let mut running = DownloadTask::new("https://example.com/a".into(), dir.path().into());
        running.status = DownloadStatus::Downloading;
        let id = running.id;
        crate::download::store::save(&dir, &[running]).unwrap();

        let core = init_core(&dir).await.unwrap();

        assert!(core.warnings().is_empty());
        assert!(core.require_writable().is_ok());
        assert_eq!(core.recovered, vec![id]);
        let task = core.manager.get_by_id(id).await.expect("task loaded");
        assert_eq!(task.status, DownloadStatus::Paused);
    }
}
