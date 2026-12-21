//! The headless daemon: hosts the engine for one config directory without a
//! UI, serves the control pipe, starts downloads in auto-start folders, and
//! saves the queue.

use super::error;
use crate::app::bootstrap::{self, Core};
use crate::app::state::AppState;
use crate::download::manager::{DownloadEvent, DownloadManager};
use crate::download::task::DownloadStatus;
use crate::host::{self, Host};
use crate::ipc::server::{self, BoundPipe};
use crate::paths::ConfigDir;
use anyhow::Result;
use std::collections::HashSet;
use std::sync::Arc;
use std::time::Duration;
use tokio::signal;
use tokio::sync::broadcast;
use uuid::Uuid;

/// How often the background task saves the queue and sweeps again, so a task
/// whose start was refused earlier (an open circuit breaker) gets another
/// chance.
const AUTO_SAVE_INTERVAL: Duration = Duration::from_secs(30);

/// Starts the pending tasks of every auto-start folder, and the tasks of
/// `recovered` (left running by the previous process) that are in one. The
/// manager starts them in the order they were added across the folders, and its
/// limits decide how many of them run; the others wait in its line. A recovered
/// task in a folder that does not auto-start stays `Paused`, as
/// `recover_interrupted` left it, until a user or a command starts it.
async fn auto_start_sweep(state: &AppState, manager: &DownloadManager, recovered: &[Uuid]) {
    let auto_start_folders: HashSet<String> = {
        let config = state.config.read().await;
        config
            .folders
            .iter()
            .filter(|(_, folder)| folder.auto_start_downloads)
            .map(|(id, _)| id.clone())
            .collect()
    };
    let tasks = manager
        .get_all_downloads()
        .await
        .into_iter()
        .filter(|task| {
            auto_start_folders.contains(&task.folder_id)
                && (task.status == DownloadStatus::Pending || recovered.contains(&task.id))
        })
        .collect();
    manager
        .start_in_line_order(tasks, state.script_sender.clone(), state.config.clone())
        .await;
}

/// Runs the daemon until Ctrl+C or a `shutdown` request and returns the
/// process exit code.
///
/// The control pipe is claimed before anything is loaded, so a second host for
/// the same config directory exits 4 without reading or writing `config.toml`
/// or `queue.json`.
pub async fn run(dir: &ConfigDir, pipe_env: Option<&str>) -> Result<i32> {
    let bound = match host::claim_pipe(dir, pipe_env).await {
        Ok(bound) => bound,
        Err(refused) => {
            eprintln!("{}", refused.message);
            return Ok(refused.code);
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

    auto_start_sweep(&state, &manager, &recovered).await;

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
                        auto_start_sweep(&state, &manager, &[]).await;
                        if can_save && let Err(e) = manager.save_to_store().await {
                            tracing::error!("Failed to auto-save the queue: {e:#}");
                        }
                    }
                    event = events.recv() => match event {
                        Ok(DownloadEvent::Completed { .. }
                            | DownloadEvent::Failed { .. }
                            | DownloadEvent::Removed { .. }) => {
                            auto_start_sweep(&state, &manager, &[]).await;
                        }
                        Ok(_) => {}
                        // A lagging receiver may have missed one of those
                        // events, and a sweep is cheap.
                        Err(broadcast::error::RecvError::Lagged(_)) => {
                            auto_start_sweep(&state, &manager, &[]).await;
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
