//! The headless daemon: hosts the engine for one config directory without a
//! UI, serves the control pipe, starts downloads in auto-start folders, and
//! saves the queue.

use super::error;
use crate::app::bootstrap::{self, Core};
use crate::app::state::AppState;
use crate::download::manager::{DownloadEvent, DownloadManager};
use crate::host::Host;
use crate::ipc::protocol::pipe_name;
use crate::ipc::server::{self, BindError, BoundPipe};
use crate::paths::ConfigDir;
use anyhow::Result;
use std::sync::Arc;
use std::time::Duration;
use tokio::signal;
use tokio::sync::broadcast;
use uuid::Uuid;

/// How often the background task saves the queue and sweeps again, so a task
/// that was refused a folder slot earlier gets another chance.
const AUTO_SAVE_INTERVAL: Duration = Duration::from_secs(30);

/// Starts the pending tasks of every auto-start folder. The manager's own
/// limits decide how many of them run. Folders are swept in key order, so the
/// folder that gets a contested slot does not change from one sweep to the
/// next.
async fn auto_start_sweep(state: &AppState, manager: &DownloadManager) {
    let folder_ids: Vec<String> = {
        let config = state.config.read().await;
        config
            .folders
            .iter()
            .filter(|(_, folder)| folder.auto_start_downloads)
            .map(|(id, _)| id.clone())
            .collect()
    };
    for folder_id in folder_ids {
        manager
            .start_folder_tasks(
                &folder_id,
                state.script_sender.clone(),
                state.config.clone(),
            )
            .await;
    }
}

/// Restarts a task that the previous process left running, but only if its
/// folder auto-starts. Otherwise it stays `Paused`, as `recover_interrupted`
/// left it, until a user or a command starts it.
async fn resume_if_auto_start(id: Uuid, state: &AppState, manager: &DownloadManager) {
    let Some(task) = manager.get_by_id(id).await else {
        return;
    };
    let auto_start = state
        .config
        .read()
        .await
        .folders
        .get(&task.folder_id)
        .is_some_and(|folder| folder.auto_start_downloads);
    if !auto_start {
        return;
    }
    if let Err(e) = manager
        .start_download(id, state.script_sender.clone(), state.config.clone())
        .await
    {
        tracing::warn!("Failed to resume interrupted download {id}: {e:#}");
    }
}

/// Runs the daemon until Ctrl+C or a `shutdown` request and returns the
/// process exit code.
///
/// The control pipe is claimed before anything is loaded, so a second host for
/// the same config directory exits 4 without reading or writing `config.toml`
/// or `queue.json`.
pub async fn run(dir: &ConfigDir, pipe_env: Option<&str>) -> Result<i32> {
    let pipe = match pipe_name(dir, pipe_env) {
        Ok(pipe) => pipe,
        Err(e) => {
            eprintln!("Error: {e}");
            return Ok(error::ERROR);
        }
    };
    let bound = match server::bind(&pipe).await {
        Ok(bound) => bound,
        Err(BindError::AlreadyRunning { pid }) => {
            let pid = pid.map_or_else(|| "unknown".to_string(), |pid| pid.to_string());
            eprintln!("Error: dwso is already running (pid {pid}) for this config directory");
            return Ok(error::ALREADY_RUNNING);
        }
        Err(BindError::InvalidName(reason)) => {
            eprintln!("Error: invalid pipe name {pipe:?}: {reason}");
            return Ok(error::ERROR);
        }
        Err(BindError::Io(e)) => {
            eprintln!("Error: failed to bind the control pipe: {e}");
            return Ok(error::ERROR);
        }
    };

    let core = bootstrap::init_core(dir).await?;
    for warning in core.warnings() {
        eprintln!("{warning}");
    }
    serve(core, bound).await?;
    Ok(error::SUCCESS)
}

async fn serve(core: Core, bound: BoundPipe) -> Result<()> {
    let Core {
        state,
        manager,
        recovered,
        queue_error,
        ..
    } = core;
    let pipe = bound.name().to_string();

    let mut host = Host::new(state.clone(), manager.clone(), pipe.clone());
    host.queue_load_error = queue_error.clone();
    let shutdown = host.shutdown.clone();
    let server = server::serve(bound, Arc::new(host));

    // A queue that failed to load is never saved over, so the periodic and the
    // final save are skipped instead of failing every 30 seconds.
    let can_save = queue_error.is_none();

    // Subscribed before the first sweep, so a task that finishes during it
    // still triggers the next one.
    let mut events = manager.subscribe();

    auto_start_sweep(&state, &manager).await;
    for id in recovered {
        resume_if_auto_start(id, &state, &manager).await;
    }

    // The periodic save and the event-triggered sweeps share one task so that
    // at most one sweep runs at a time. That is not what prevents double
    // starts: `start_download` holds a claim per task.
    let background = {
        let state = state.clone();
        let manager = manager.clone();
        tokio::spawn(async move {
            let mut interval = tokio::time::interval(AUTO_SAVE_INTERVAL);
            interval.tick().await; // the first tick fires at once
            loop {
                tokio::select! {
                    _ = interval.tick() => {
                        auto_start_sweep(&state, &manager).await;
                        if can_save && let Err(e) = manager.save_to_store().await {
                            tracing::error!("Failed to auto-save the queue: {e:#}");
                        }
                    }
                    event = events.recv() => match event {
                        Ok(DownloadEvent::Completed { .. }
                            | DownloadEvent::Failed { .. }
                            | DownloadEvent::Removed { .. }) => {
                            auto_start_sweep(&state, &manager).await;
                        }
                        Ok(_) => {}
                        // A lagging receiver may have missed one of those
                        // events, and a sweep is cheap.
                        Err(broadcast::error::RecvError::Lagged(_)) => {
                            auto_start_sweep(&state, &manager).await;
                        }
                        Err(broadcast::error::RecvError::Closed) => break,
                    },
                }
            }
        })
    };

    println!(
        "dwso daemon running (pid {}, pipe {pipe})",
        std::process::id()
    );
    tracing::info!("daemon running on {pipe}");

    tokio::select! {
        result = signal::ctrl_c() => match result {
            Ok(()) => tracing::info!("Interrupted, shutting down"),
            Err(e) => tracing::error!("Cannot wait for Ctrl+C: {e}"),
        },
        () = shutdown.notified() => tracing::info!("Shutdown requested, shutting down"),
    }

    // Stop accepting requests, then stop the background task so it cannot race
    // the final save, then save once.
    server.abort();
    let _ = server.await;
    background.abort();
    let _ = background.await;

    // Running tasks are saved as `Downloading` on purpose: the next start turns
    // them into `Paused`, so a crash and a clean stop resume the same way.
    if can_save {
        manager.save_to_store().await?;
    }
    tracing::info!("daemon stopped");
    Ok(())
}
