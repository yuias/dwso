//! The engine host: answers control-pipe requests against the download engine.
//!
//! Whichever process owns a config directory (the TUI or the headless daemon)
//! builds one [`Host`] around its [`AppState`] and [`DownloadManager`] and
//! serves it on the control pipe. [`dispatch`] turns a request into a response
//! without touching a pipe, so it is testable without a running server.

use std::sync::Arc;
use std::time::{Duration, Instant};

use futures_util::future::BoxFuture;
use tokio::sync::{Notify, broadcast};
use uuid::Uuid;

use crate::app::config::Config;
use crate::app::state::AppState;
use crate::cli::error as exit_code;
use crate::download::enqueue::{
    EnqueueOptions, EnqueueOutcome, build_task, enqueue, resolve_folder_id, resolve_target_folder,
};
use crate::download::manager::{DownloadEvent, DownloadManager, EditHeadersError, StartOutcome};
use crate::download::task::{DownloadStatus, DownloadTask};
use crate::ipc::protocol::{
    AddedTask, ControlErrorCode, ControlRequest, ControlResponse, DaemonStatus, Header, HeaderEdit,
    MoveOp, PROTOCOL_VERSION, SkippedUrl, WaitOutcome,
};
use crate::ipc::server::{self, BindError, BoundPipe, ControlHandler};
use crate::paths::ConfigDir;
use crate::util::url_expansion::expand_url;
use crate::util::url_input::is_valid_download_url;

/// How often a wait re-checks the task regardless of events, covering a
/// `Lagged` receiver and any event that arrived before the subscription.
const WAIT_POLL_INTERVAL: Duration = Duration::from_secs(1);

/// Shared state of every control-pipe connection.
///
/// Queue saves go through [`DownloadManager::save_to_store`], which takes
/// `AppState::save_lock`; the host never holds that lock itself.
pub struct Host {
    pub state: AppState,
    pub manager: DownloadManager,
    /// Notified once a `shutdown` request has been answered. The owner decides
    /// what stopping means and in what order.
    pub shutdown: Arc<Notify>,
    pub started_at: Instant,
    pub pipe_name: String,
    /// Why `queue.json` could not be loaded, set by the entry point. While it
    /// is set, mutating requests are refused: the queue store will not save over
    /// the broken file, so an `ok` reply would promise a change that is lost.
    pub queue_load_error: Option<String>,
    /// The folder selected in the window or the TUI, when one of them is the
    /// host. An `add` that names no folder (the browser bridge sends none) goes
    /// there instead of to the default folder.
    pub selected_folder: Option<Arc<std::sync::Mutex<String>>>,
}

impl Host {
    pub fn new(state: AppState, manager: DownloadManager, pipe_name: String) -> Self {
        Self {
            state,
            manager,
            shutdown: Arc::new(Notify::new()),
            started_at: Instant::now(),
            pipe_name,
            queue_load_error: None,
            selected_folder: None,
        }
    }
}

/// Start-up that ended before a front end existed. The front end decides where
/// `message` is shown.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Refused {
    /// The process exit code.
    pub code: i32,
    pub message: String,
}

/// Claims the control pipe of `dir`, the single-instance lock of a host (the
/// TUI or the daemon). Call it before loading `config.toml` or `queue.json`, so
/// a second host exits without touching either.
pub async fn claim_pipe(dir: &ConfigDir, pipe_env: Option<&str>) -> Result<BoundPipe, Refused> {
    let refused = |code, message| Refused { code, message };
    let pipe = crate::ipc::protocol::pipe_name(dir, pipe_env)
        .map_err(|e| refused(exit_code::ERROR, format!("Error: {e}")))?;
    server::bind(&pipe).await.map_err(|e| match e {
        BindError::AlreadyRunning { pid } => {
            let pid = pid.map_or_else(|| "unknown".to_string(), |pid| pid.to_string());
            refused(
                exit_code::ALREADY_RUNNING,
                format!("Error: dwso is already running (pid {pid}) for this config directory"),
            )
        }
        BindError::InvalidName(reason) => refused(
            exit_code::ERROR,
            format!("Error: invalid pipe name {pipe:?}: {reason}"),
        ),
        BindError::Io(e) => refused(
            exit_code::ERROR,
            format!("Error: failed to bind the control pipe: {e}"),
        ),
    })
}

fn error(code: ControlErrorCode, message: impl Into<String>) -> ControlResponse {
    ControlResponse::Error {
        code,
        message: message.into(),
    }
}

fn not_found(message: impl Into<String>) -> ControlResponse {
    error(ControlErrorCode::NotFound, message)
}

/// The id and the operation are fine; another operation holds the task right
/// now, or the request conflicts with its state.
fn invalid_input(message: impl Into<String>) -> ControlResponse {
    error(ControlErrorCode::InvalidInput, message)
}

/// An error reply in the making. `ControlResponse` is large, so helpers that
/// can refuse return this and the dispatcher converts it with [`refusal`].
pub type Refusal = (ControlErrorCode, String);

fn refusal((code, message): Refusal) -> ControlResponse {
    error(code, message)
}

fn ok(message: impl Into<String>) -> ControlResponse {
    ControlResponse::Ok {
        message: message.into(),
    }
}

/// Answers one request against the current host state. The match is
/// exhaustive, so a new `ControlRequest` variant fails to compile here until
/// it is given a handler.
///
/// Contract: a handler for a mutating request (`ControlRequest::is_mutating`)
/// returns `ControlResponse::Error` only on paths that changed no state.
/// `after_response` relies on this to skip the queue save on an error reply
/// (see [`should_save`]); returning `Error` after a real mutation would leave
/// that change unsaved.
pub async fn dispatch(req: ControlRequest, host: &Host) -> ControlResponse {
    if req.is_mutating() && host.queue_load_error.is_some() {
        return error(
            ControlErrorCode::Internal,
            "queue.json could not be loaded; fix it first",
        );
    }
    match req {
        ControlRequest::Ping => ControlResponse::Pong {
            protocol: PROTOCOL_VERSION,
            pid: std::process::id(),
            version: env!("CARGO_PKG_VERSION").to_string(),
        },
        ControlRequest::Status => dispatch_status(host).await,
        // The shutdown signal is raised in `after_response`, once the client
        // already has this reply.
        ControlRequest::Shutdown => ok("shutting down"),
        ControlRequest::Add {
            url,
            folder,
            referrer,
            headers,
            immediate,
            no_expand,
        } => dispatch_add(url, folder, referrer, headers, immediate, no_expand, host).await,
        ControlRequest::List { statuses, folder } => dispatch_list(statuses, folder, host).await,
        ControlRequest::Get { id } => dispatch_get(id, host).await,
        ControlRequest::Start { id } => dispatch_start(id, host).await,
        ControlRequest::Pause { id } => dispatch_pause(id, host).await,
        ControlRequest::Remove { id } => dispatch_remove(id, host).await,
        ControlRequest::StartAll { folder } => dispatch_start_all(folder, host).await,
        ControlRequest::PauseAll { folder } => dispatch_pause_all(folder, host).await,
        ControlRequest::Wait { id, timeout_secs } => dispatch_wait(id, timeout_secs, host).await,
        ControlRequest::ReloadScripts => dispatch_reload_scripts(host).await,
        ControlRequest::SetScriptEnabled { name, enabled } => {
            dispatch_set_script_enabled(name, enabled, host).await
        }
        ControlRequest::Modify { id, edit } => dispatch_modify(id, edit, host).await,
        ControlRequest::Move { id, op } => dispatch_move(id, op, host).await,
        ControlRequest::Priority { id, priority } => dispatch_priority(id, priority, host).await,
        ControlRequest::ConfigGet { key } => match host.state.config.read().await.get_value(&key) {
            Ok(value) => ControlResponse::Value { value },
            Err(e) => invalid_input(e.to_string()),
        },
        ControlRequest::ConfigSet { key, value } => dispatch_config_set(key, value, host).await,
    }
}

async fn dispatch_status(host: &Host) -> ControlResponse {
    let mut status = DaemonStatus {
        pid: std::process::id(),
        version: env!("CARGO_PKG_VERSION").to_string(),
        protocol: PROTOCOL_VERSION,
        uptime_secs: host.started_at.elapsed().as_secs(),
        pipe_name: host.pipe_name.clone(),
        config_dir: host.state.config_dir.path().to_string_lossy().into_owned(),
        scripts_active: host.state.script_sender.is_some(),
        pending: 0,
        downloading: 0,
        paused: 0,
        error: 0,
        history: host.manager.history_len().await,
    };
    for task in host.manager.get_all_downloads().await {
        match task.status {
            DownloadStatus::Pending => status.pending += 1,
            DownloadStatus::Downloading => status.downloading += 1,
            DownloadStatus::Paused => status.paused += 1,
            DownloadStatus::Error => status.error += 1,
            // Completed tasks move to history; Deleted never appears in a
            // folder queue. Neither is counted here.
            DownloadStatus::Completed | DownloadStatus::Deleted => {}
        }
    }
    ControlResponse::Status { status }
}

/// Applies `mutate` to a copy of the configuration, validates and saves it, and
/// only then makes it current, so the memory and the file never disagree.
/// Holding the write lock for the whole sequence means a concurrent config
/// write (from the pipe or the TUI settings screen) cannot interleave with it
/// and lose a change.
pub async fn update_config(
    state: &AppState,
    manager: &DownloadManager,
    mutate: impl FnOnce(&mut Config) -> Result<(), Refusal>,
) -> Result<(), Refusal> {
    update_config_with(
        state,
        manager,
        mutate,
        |message| (ControlErrorCode::InvalidInput, message),
        |message| {
            (
                ControlErrorCode::Internal,
                format!("failed to save config: {message}"),
            )
        },
    )
    .await
}

/// [`update_config`] with the caller's own error type: `invalid` wraps the
/// validation problems and `save_failed` wraps the save error, each as text.
pub async fn update_config_with<E>(
    state: &AppState,
    manager: &DownloadManager,
    mutate: impl FnOnce(&mut Config) -> Result<(), E>,
    invalid: impl FnOnce(String) -> E,
    save_failed: impl FnOnce(String) -> E,
) -> Result<(), E> {
    let mut current = state.config.write().await;
    let mut next = current.clone();
    mutate(&mut next)?;
    if let Err(errors) = next.validate() {
        let message = errors
            .iter()
            .map(ToString::to_string)
            .collect::<Vec<_>>()
            .join(", ");
        return Err(invalid(message));
    }
    if let Err(e) = next.save(&state.config_dir) {
        return Err(save_failed(format!("{e:#}")));
    }
    *current = next;
    // Under the config guard, so that two edits cannot apply their limits in the
    // opposite order to the one they were saved in.
    manager.apply_limits(&current);
    state.changed.notify_one();
    Ok(())
}

async fn dispatch_config_set(key: String, value: String, host: &Host) -> ControlResponse {
    let result = update_config(&host.state, &host.manager, |config| {
        config
            .set_value(&key, &value)
            .map_err(|e| (ControlErrorCode::InvalidInput, format!("{e:#}")))
    })
    .await;
    match result {
        Ok(()) => ok(format!(
            "Configuration updated: {key} = {value} (the running host may apply this only after a restart)"
        )),
        Err(refused) => refusal(refused),
    }
}

/// Reloads scripts from disk on the executor thread.
///
/// The executor is a single OS thread draining one channel in FIFO order, and
/// `Reload` is just another message on that channel: a hook request queued
/// ahead of it runs to completion against the old handlers, and anything queued
/// after it sees the reloaded ones. Nothing in flight is dropped or answered
/// twice. The reload waits on that channel without its own timeout, so a slow
/// script queued ahead of it can make this call outlast the client's request
/// timeout even though the reload still happens.
async fn dispatch_reload_scripts(host: &Host) -> ControlResponse {
    if host.state.script_sender.is_none() {
        return error(ControlErrorCode::Unsupported, "scripts are not enabled");
    }
    match host.state.reload_scripts().await {
        Ok(()) => ok("Scripts reloaded"),
        // A bad script must not stop the host. Scripts that loaded before the
        // failure keep running, so the message says "with errors" rather than
        // implying nothing is active.
        Err(e) => error(
            ControlErrorCode::Internal,
            format!(
                "scripts reloaded with errors; {e} (scripts that loaded successfully remain active)"
            ),
        ),
    }
}

async fn dispatch_set_script_enabled(name: String, enabled: bool, host: &Host) -> ControlResponse {
    // The name becomes a path under the scripts directory, so it must be a
    // bare file name.
    if name.is_empty() || name.contains(['\\', '/']) {
        return invalid_input(format!("invalid script name: {name:?}"));
    }
    let dir = &host.state.config_dir;
    let result = update_config(&host.state, &host.manager, |config| {
        let path = dir.resolve_relative(&config.scripts.directory).join(&name);
        // Not `Path::is_file`: the loader skips symlinks, so a link is not a
        // script here either.
        if !std::fs::symlink_metadata(&path).is_ok_and(|m| m.is_file()) {
            return Err((
                ControlErrorCode::NotFound,
                format!("script not found: {name}"),
            ));
        }
        config.scripts.files.insert(name.clone(), enabled);
        Ok(())
    })
    .await;
    match result {
        Ok(()) => {
            let verb = if enabled { "Enabled" } else { "Disabled" };
            ok(format!("{verb} script: {name}"))
        }
        Err(refused) => refusal(refused),
    }
}

/// Applies a header edit in the order `add` applies its own overrides:
/// `set_headers` first, so an explicit referrer wins over a `Referer` passed as
/// a header, and `remove_headers` last, so an explicit removal wins over
/// anything else in the same edit.
pub fn apply_header_edit(task: &mut DownloadTask, edit: &HeaderEdit) {
    for header in &edit.set_headers {
        task.set_header(&header.name, &header.value);
    }
    if edit.clear_referrer {
        task.remove_header("Referer");
    }
    if let Some(referrer) = &edit.referrer {
        task.set_header("Referer", referrer);
    }
    for name in &edit.remove_headers {
        task.remove_header(name);
    }
}

async fn dispatch_modify(id: Uuid, edit: HeaderEdit, host: &Host) -> ControlResponse {
    match host
        .manager
        .edit_task_headers(id, move |task| apply_header_edit(task, &edit))
        .await
    {
        Ok(task) => ControlResponse::Task {
            task,
            in_history: false,
        },
        Err(e) => {
            let code = match e {
                EditHeadersError::NotFound => ControlErrorCode::NotFound,
                EditHeadersError::Busy(..) => ControlErrorCode::InvalidInput,
            };
            error(code, e.to_string())
        }
    }
}

async fn dispatch_move(id: Uuid, op: MoveOp, host: &Host) -> ControlResponse {
    // `move_to_top` and friends do not tell "not found" apart from other
    // failures, so the id is checked up front.
    if host.manager.get_by_id(id).await.is_none() {
        return not_found("Download not found");
    }
    match op {
        MoveOp::ToTop => match host.manager.move_to_top(id).await {
            Ok(()) => ok(format!("Moved download {id} to top of queue")),
            Err(e) => not_found(e.to_string()),
        },
        MoveOp::ToBottom => match host.manager.move_to_bottom(id).await {
            Ok(()) => ok(format!("Moved download {id} to bottom of queue")),
            Err(e) => not_found(e.to_string()),
        },
        MoveOp::Before { id: before_id } => {
            if host.manager.get_by_id(before_id).await.is_none() {
                return not_found("Target download not found");
            }
            match host.manager.move_before(id, before_id).await {
                Ok(()) => ok(format!("Moved download {id} before {before_id}")),
                Err(e) => invalid_input(e.to_string()),
            }
        }
        MoveOp::Folder { folder } => {
            // A display name works as well as the key, as in `add`. The guard
            // is gone before `change_folder`, which takes the config lock
            // itself.
            let folder_id = resolve_folder_id(&*host.state.config.read().await, &folder);
            let Some(folder_id) = folder_id else {
                return invalid_input(format!("Folder '{folder}' not found"));
            };
            match host
                .manager
                .change_folder(id, folder_id.clone(), Some(&host.state.config))
                .await
            {
                Ok(()) => ok(format!("Moved download {id} to folder '{folder_id}'")),
                Err(e) if e.to_string() == "Task not found" => not_found(e.to_string()),
                // Includes `TaskBusy`: another operation holds the task.
                Err(e) => invalid_input(e.to_string()),
            }
        }
    }
}

/// `set_priority`'s only error is "not found", so any `Err` maps to
/// `NotFound` without touching state.
async fn dispatch_priority(id: Uuid, priority: i32, host: &Host) -> ControlResponse {
    match host.manager.set_priority(id, priority).await {
        Ok(()) => ok(format!("Set priority to {priority} for download {id}")),
        Err(e) => not_found(e.to_string()),
    }
}

/// Resolves a `list`/`start-all`/`pause-all` `folder` argument (a key or a
/// display name, as in `add`) to a folder key. `None` means every folder.
async fn resolve_optional_folder(
    folder: &Option<String>,
    host: &Host,
) -> Result<Option<String>, Refusal> {
    let Some(folder) = folder else {
        return Ok(None);
    };
    resolve_folder_id(&*host.state.config.read().await, folder)
        .map(Some)
        .ok_or_else(|| (ControlErrorCode::InvalidInput, "unknown folder".to_string()))
}

/// Applies `list`'s optional status and folder filters; `folder_id` must be a
/// resolved folder key. Keeps the manager's task order.
pub fn filter_tasks(
    tasks: Vec<DownloadTask>,
    statuses: &[DownloadStatus],
    folder_id: Option<&str>,
) -> Vec<DownloadTask> {
    tasks
        .into_iter()
        .filter(|t| statuses.is_empty() || statuses.contains(&t.status))
        .filter(|t| folder_id.is_none_or(|f| t.folder_id == f))
        .collect()
}

async fn dispatch_list(
    statuses: Vec<DownloadStatus>,
    folder: Option<String>,
    host: &Host,
) -> ControlResponse {
    let folder_id = match resolve_optional_folder(&folder, host).await {
        Ok(f) => f,
        Err(refused) => return refusal(refused),
    };
    let tasks = filter_tasks(
        host.manager.get_all_downloads().await,
        &statuses,
        folder_id.as_deref(),
    );
    ControlResponse::Tasks { tasks }
}

/// Looks a task up in the live queue first, then in history, so a completed or
/// failed task can still be reported.
async fn dispatch_get(id: Uuid, host: &Host) -> ControlResponse {
    if let Some(task) = host.manager.get_by_id(id).await {
        return ControlResponse::Task {
            task,
            in_history: false,
        };
    }
    if let Some(task) = host.manager.get_history_item(id).await {
        return ControlResponse::Task {
            task,
            in_history: true,
        };
    }
    not_found("Download not found")
}

/// Starts one task and reports `start_download`'s outcome: started, already
/// running (including retry backoff), or busy (another operation holds the
/// claim).
async fn dispatch_start(id: Uuid, host: &Host) -> ControlResponse {
    let Some(task) = host.manager.get_by_id(id).await else {
        return not_found("Download not found");
    };
    let started = host
        .manager
        .start_download(
            id,
            host.state.script_sender.clone(),
            host.state.config.clone(),
        )
        .await;
    match started {
        Ok(StartOutcome::Started) => ok(format!("Started download: {}", task.filename)),
        Ok(StartOutcome::AlreadyRunning) => {
            ok(format!("Download already running: {}", task.filename))
        }
        Ok(StartOutcome::Busy) => ok(format!(
            "Download is busy (being started or modified): {}",
            task.filename
        )),
        Err(e) => error(ControlErrorCode::Internal, e.to_string()),
    }
}

async fn dispatch_pause(id: Uuid, host: &Host) -> ControlResponse {
    let Some(task) = host.manager.get_by_id(id).await else {
        return not_found("Download not found");
    };
    match host.manager.pause_download(id).await {
        Ok(()) => ok(format!("Paused download: {}", task.filename)),
        Err(e) => invalid_input(e.to_string()),
    }
}

async fn dispatch_remove(id: Uuid, host: &Host) -> ControlResponse {
    match host.manager.remove_download(id).await {
        Ok(Some(task)) => ok(format!("Removed download: {}", task.filename)),
        Ok(None) => not_found("Download not found"),
        Err(e) => invalid_input(e.to_string()),
    }
}

/// Starts every `Pending` and `Paused` task in scope (all folders, or one
/// resolved folder), in the order of the line for download slots. The manager's
/// `resume_all` takes only `Paused` and `Error` tasks; this command also starts
/// pending ones.
async fn dispatch_start_all(folder: Option<String>, host: &Host) -> ControlResponse {
    let folder_id = match resolve_optional_folder(&folder, host).await {
        Ok(f) => f,
        Err(refused) => return refusal(refused),
    };
    let tasks: Vec<DownloadTask> = host
        .manager
        .get_all_downloads()
        .await
        .into_iter()
        .filter(|task| {
            folder_id.as_deref().is_none_or(|f| task.folder_id == f)
                && matches!(
                    task.status,
                    DownloadStatus::Pending | DownloadStatus::Paused
                )
        })
        .collect();
    let started = host
        .manager
        .start_in_line_order(
            tasks,
            host.state.script_sender.clone(),
            host.state.config.clone(),
        )
        .await
        .started;
    ok(format!("Started {started} download(s)"))
}

async fn dispatch_pause_all(folder: Option<String>, host: &Host) -> ControlResponse {
    let folder_id = match resolve_optional_folder(&folder, host).await {
        Ok(f) => f,
        Err(refused) => return refusal(refused),
    };
    let paused = match folder_id {
        Some(id) => host.manager.stop_folder_tasks(&id).await,
        None => host.manager.pause_all().await,
    };
    ok(format!("Paused {paused} download(s)"))
}

/// Checks whether `id` has reached a final state. A history entry always means
/// `Completed`; missing from both the queue and history means `Removed`,
/// except while a live download handle exists; otherwise the live task's
/// status decides. `None` means keep waiting: a `Pending` or `Downloading`
/// task, a `Paused` task whose handle is still alive (retry backoff, not a real
/// pause), or a task whose start is still in progress.
pub async fn wait_state(
    id: Uuid,
    manager: &DownloadManager,
) -> Option<(WaitOutcome, Option<DownloadTask>)> {
    if let Some(task) = manager.get_history_item(id).await {
        return Some((WaitOutcome::Completed, Some(task)));
    }
    let Some(task) = manager.get_by_id(id).await else {
        // A completing download leaves its folder queue, then waits for the
        // queue save, and only then enters history, so a queue miss right
        // after a history miss can still be that gap. Checking history again
        // narrows the window and a live handle closes it: the handle stays
        // until the completion path is done, whereas `remove_download` drops
        // it before removing the task.
        if let Some(task) = manager.get_history_item(id).await {
            return Some((WaitOutcome::Completed, Some(task)));
        }
        if manager.is_running(id).await {
            return None;
        }
        return Some((WaitOutcome::Removed, None));
    };
    match task.status {
        DownloadStatus::Error => Some((WaitOutcome::Failed, Some(task))),
        // A start claimed after the task was paused (a sweep, or another
        // client) is about to make it Downloading again; report the pause only
        // once nothing can flip it back.
        DownloadStatus::Paused
            if !manager.is_running(id).await && !manager.is_start_in_progress(id) =>
        {
            Some((WaitOutcome::Paused, Some(task)))
        }
        _ => None,
    }
}

async fn check_wait_state(id: Uuid, manager: &DownloadManager) -> Option<ControlResponse> {
    wait_state(id, manager)
        .await
        .map(|(outcome, task)| ControlResponse::Waited { outcome, task })
}

/// Answers `wait`. Subscribes before the first state check so a result landing
/// between the two is not missed. The server runs every connection on its own
/// task, so a long wait holds only its own connection. With `timeout_secs`
/// `None` it waits until the task is final or the connection goes away: a
/// client that disconnects ends the wait, because the server races this future
/// against the connection's EOF and drops it without writing a reply.
async fn dispatch_wait(id: Uuid, timeout_secs: Option<u64>, host: &Host) -> ControlResponse {
    let mut rx = host.manager.subscribe();
    if let Some(resp) = check_wait_state(id, &host.manager).await {
        return resp;
    }
    let wait_loop = wait_for_final_state(id, &host.manager, &mut rx);
    match timeout_secs {
        Some(secs) => tokio::time::timeout(Duration::from_secs(secs), wait_loop)
            .await
            .unwrap_or(ControlResponse::Waited {
                outcome: WaitOutcome::Timeout,
                task: None,
            }),
        None => wait_loop.await,
    }
}

/// Re-checks the state on every event that mentions `id`, on `Lagged` (the
/// missed event may have been the one that mattered), and every
/// [`WAIT_POLL_INTERVAL`], which catches an event this receiver never saw.
async fn wait_for_final_state(
    id: Uuid,
    manager: &DownloadManager,
    rx: &mut broadcast::Receiver<DownloadEvent>,
) -> ControlResponse {
    let mut interval = tokio::time::interval(WAIT_POLL_INTERVAL);
    interval.tick().await; // the first tick fires immediately
    // Once the channel is closed, `recv` resolves immediately forever; the
    // guard turns that branch off so the loop falls back to the interval
    // instead of spinning.
    let mut rx_closed = false;
    loop {
        tokio::select! {
            event = rx.recv(), if !rx_closed => {
                let relevant = match &event {
                    Ok(DownloadEvent::Completed { task_id })
                    | Ok(DownloadEvent::Failed { task_id, .. })
                    | Ok(DownloadEvent::Paused { task_id })
                    | Ok(DownloadEvent::Removed { task_id }) => *task_id == id,
                    Ok(_) => false,
                    Err(broadcast::error::RecvError::Lagged(_)) => true,
                    Err(broadcast::error::RecvError::Closed) => {
                        rx_closed = true;
                        true
                    }
                };
                if relevant && let Some(resp) = check_wait_state(id, manager).await {
                    return resp;
                }
            }
            _ = interval.tick() => {
                if let Some(resp) = check_wait_state(id, manager).await {
                    return resp;
                }
            }
        }
    }
}

/// Expands `url`'s range patterns and queues each result, so folder rules
/// (`save_path`, `default_headers`, auto-start) apply as they do to every other
/// front end. A concurrent auto-start sweep is safe without a lock: the start
/// claim in `DownloadManager::start_download` collapses the two starts.
async fn dispatch_add(
    url: String,
    folder: Option<String>,
    referrer: Option<String>,
    headers: Vec<Header>,
    immediate: bool,
    no_expand: bool,
    host: &Host,
) -> ControlResponse {
    // A copy, not a read guard: `enqueue` reads the config again, and a writer
    // queued in between would deadlock a second read behind the first.
    let config = host.state.config.read().await.clone();
    let folder = folder.or_else(|| {
        let selected = host.selected_folder.as_ref()?.lock().unwrap().clone();
        (!selected.is_empty()).then_some(selected)
    });
    let Ok(folder_id) = resolve_target_folder(&config, folder.as_deref()) else {
        return invalid_input("unknown folder");
    };

    let opts = EnqueueOptions {
        referrer,
        headers: headers.into_iter().map(|h| (h.name, h.value)).collect(),
    };
    let mut added = Vec::new();
    let mut skipped = Vec::new();

    let urls = if no_expand {
        vec![url.clone()]
    } else {
        expand_url(&url)
    };
    if urls.is_empty() {
        // An invalid or oversized range expands to nothing and must not fall
        // back to the literal URL; reporting the input says why nothing was
        // queued.
        skipped.push(SkippedUrl {
            url,
            reason: "invalid_url".to_string(),
        });
    }
    for u in urls {
        if !is_valid_download_url(&u) {
            skipped.push(SkippedUrl {
                url: u,
                reason: "invalid_url".to_string(),
            });
            continue;
        }
        let task = build_task(&u, &folder_id, &config, &opts);
        match enqueue(&host.manager, &host.state, task, immediate, true).await {
            EnqueueOutcome::Added {
                id,
                started,
                start_error,
            } => added.push(AddedTask {
                id,
                url: u,
                folder_id: folder_id.clone(),
                started,
                start_error,
            }),
            EnqueueOutcome::Duplicate => skipped.push(SkippedUrl {
                url: u,
                reason: "duplicate".to_string(),
            }),
        }
    }

    ControlResponse::Added { added, skipped }
}

/// Error replies mean the handler changed nothing, so there is nothing to save
/// (see the contract on [`dispatch`]).
pub fn should_save(req: &ControlRequest, resp: &ControlResponse) -> bool {
    req.is_mutating() && !matches!(resp, ControlResponse::Error { .. })
}

impl ControlHandler for Host {
    fn handle(&self, req: ControlRequest) -> BoxFuture<'_, ControlResponse> {
        Box::pin(dispatch(req, self))
    }

    fn after_response(&self, req: &ControlRequest, resp: &ControlResponse) -> BoxFuture<'_, ()> {
        let needs_save = should_save(req, resp);
        let is_shutdown = matches!(req, ControlRequest::Shutdown);
        Box::pin(async move {
            // `save_to_store` takes the save lock itself, which orders this
            // save against the periodic and the final one.
            if needs_save {
                if let Err(e) = self.manager.save_to_store().await {
                    tracing::error!("Failed to save queue after control request: {e:#}");
                }
                // The queue changed in memory whether or not the save worked.
                self.state.changed.notify_one();
            }
            if is_shutdown {
                self.shutdown.notify_one();
            }
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::Folder;
    use crate::download::manager::ManagerSettings;
    use crate::download::manager::test_support::{TestEnv, mount_user_filename_server};
    use crate::download::slots::Limits;
    use crate::script::executor::ScriptRequest;
    use std::sync::mpsc;

    /// A host over a temp config directory with one folder named "default";
    /// every path stays inside the temp directory.
    fn fixture_with(tweak: impl FnOnce(&mut Config), settings: ManagerSettings) -> (TestEnv, Host) {
        let env = TestEnv::new();
        let downloads = env.dir.path().join("downloads");
        let mut config = Config::default();
        config.download.default_directory = downloads.clone();
        config.folders.insert(
            "default-folder".to_string(),
            Folder {
                name: "default".to_string(),
                save_path: downloads,
                ..Folder::default()
            },
        );
        tweak(&mut config);
        let state = env.app_state(config);
        // The manager shares the state's save lock, as a real host does.
        let manager =
            DownloadManager::new(env.dir.clone(), state.save_lock.clone(), settings).unwrap();
        let host = Host::new(state, manager, r"\\.\pipe\dwso-test-host".to_string());
        (env, host)
    }

    fn fixture() -> (TestEnv, Host) {
        fixture_with(|_| {}, ManagerSettings::default())
    }

    #[tokio::test]
    async fn a_second_claim_is_refused_with_the_message_to_show() {
        let env = TestEnv::new();
        let pipe = format!(r"\\.\pipe\dwso-test-{}", uuid::Uuid::new_v4());
        let Ok(_bound) = claim_pipe(&env.dir, Some(&pipe)).await else {
            panic!("the first claim must succeed");
        };

        let refused = claim_pipe(&env.dir, Some(&pipe)).await.err();

        // No server answers on the claimed pipe yet, so the pid is unknown.
        assert_eq!(
            refused,
            Some(Refused {
                code: exit_code::ALREADY_RUNNING,
                message: "Error: dwso is already running (pid unknown) for this config directory"
                    .to_string(),
            })
        );
    }

    fn task_with_status(env: &TestEnv, status: DownloadStatus) -> DownloadTask {
        let mut task = DownloadTask::new(
            "https://example.com/a".to_string(),
            env.dir.path().join("downloads"),
        );
        task.status = status;
        task
    }

    fn add_request(url: &str) -> ControlRequest {
        ControlRequest::Add {
            url: url.to_string(),
            folder: None,
            referrer: None,
            headers: vec![],
            immediate: false,
            no_expand: false,
        }
    }

    fn assert_error(resp: ControlResponse, expected: ControlErrorCode) -> String {
        match resp {
            ControlResponse::Error { code, message } => {
                assert_eq!(code, expected, "message: {message}");
                message
            }
            other => panic!("expected Error{{{expected:?}}}, got {other:?}"),
        }
    }

    #[tokio::test]
    async fn dispatch_ping_returns_protocol_version() {
        let (_env, host) = fixture();
        match dispatch(ControlRequest::Ping, &host).await {
            ControlResponse::Pong {
                protocol,
                pid,
                version,
            } => {
                assert_eq!(protocol, PROTOCOL_VERSION);
                assert_eq!(pid, std::process::id());
                assert_eq!(version, env!("CARGO_PKG_VERSION"));
            }
            other => panic!("expected Pong, got {other:?}"),
        }
    }

    #[tokio::test]
    async fn dispatch_status_counts_tasks() {
        let (env, host) = fixture();
        host.manager
            .add_download(task_with_status(&env, DownloadStatus::Pending))
            .await;
        host.manager
            .add_download(task_with_status(&env, DownloadStatus::Pending))
            .await;

        match dispatch(ControlRequest::Status, &host).await {
            ControlResponse::Status { status } => {
                assert_eq!(status.pending, 2);
                assert_eq!(status.downloading, 0);
                assert_eq!(status.paused, 0);
                assert_eq!(status.error, 0);
                assert_eq!(status.history, 0);
                assert_eq!(status.pipe_name, host.pipe_name);
                assert_eq!(status.config_dir, env.dir.path().to_string_lossy());
                assert!(!status.scripts_active);
            }
            other => panic!("expected Status, got {other:?}"),
        }
    }

    #[tokio::test]
    async fn mutating_requests_are_refused_while_the_queue_failed_to_load() {
        let (env, mut host) = fixture();
        host.queue_load_error = Some("queue.json:1:1: expected value".to_string());

        let resp = dispatch(add_request("https://example.com/f.zip"), &host).await;
        let message = assert_error(resp, ControlErrorCode::Internal);
        assert_eq!(message, "queue.json could not be loaded; fix it first");
        let resp = dispatch(ControlRequest::PauseAll { folder: None }, &host).await;
        assert_error(resp, ControlErrorCode::Internal);
        assert!(host.manager.get_all_downloads().await.is_empty());

        // Reads, and the config requests that never touch the queue, still work.
        assert!(matches!(
            dispatch(ControlRequest::Ping, &host).await,
            ControlResponse::Pong { .. }
        ));
        assert!(matches!(
            dispatch(
                ControlRequest::List {
                    statuses: vec![],
                    folder: None
                },
                &host
            )
            .await,
            ControlResponse::Tasks { .. }
        ));
        let resp = dispatch(
            ControlRequest::ConfigGet {
                key: "download.max_concurrent".to_string(),
            },
            &host,
        )
        .await;
        assert!(matches!(resp, ControlResponse::Value { .. }));
        assert!(!env.dir.path().join("queue.json").exists());
    }

    #[test]
    fn should_save_only_after_a_successful_mutation() {
        let mutating = ControlRequest::Pause { id: Uuid::nil() };
        let ok_reply = ok("");
        let err_reply = not_found("");
        assert!(should_save(&mutating, &ok_reply));
        assert!(!should_save(&mutating, &err_reply));
        assert!(!should_save(&ControlRequest::Ping, &ok_reply));
    }

    #[tokio::test]
    async fn after_response_saves_the_queue_only_after_a_successful_mutation() {
        let (env, host) = fixture();
        let queue_file = env.dir.queue_file();
        let added = match dispatch(add_request("https://example.com/f.zip"), &host).await {
            ControlResponse::Added { added, .. } => added,
            other => panic!("expected Added, got {other:?}"),
        };
        let id = added[0].id;

        // An error reply means nothing changed, so nothing is written.
        let remove = ControlRequest::Remove { id: Uuid::new_v4() };
        let resp = dispatch(remove.clone(), &host).await;
        host.after_response(&remove, &resp).await;
        assert!(!queue_file.exists());

        let add = add_request("https://example.com/f.zip");
        let reply = ControlResponse::Added {
            added: added.clone(),
            skipped: vec![],
        };
        host.after_response(&add, &reply).await;
        let saved = std::fs::read_to_string(&queue_file).expect("queue.json written");
        assert!(saved.contains(&id.to_string()), "{saved}");
    }

    /// Whether `changed` holds a permit; asking takes it.
    fn take_changed(host: &Host) -> bool {
        use futures_util::FutureExt;
        host.state.changed.notified().now_or_never().is_some()
    }

    #[tokio::test]
    async fn a_change_without_an_engine_event_signals_the_front_end() {
        let (_env, host) = fixture();
        assert!(!take_changed(&host));

        // A mutating request that was answered with an error changed nothing.
        let remove = ControlRequest::Remove { id: Uuid::new_v4() };
        let resp = dispatch(remove.clone(), &host).await;
        host.after_response(&remove, &resp).await;
        assert!(!take_changed(&host));

        let add = add_request("https://example.com/f.zip");
        let resp = dispatch(add.clone(), &host).await;
        host.after_response(&add, &resp).await;
        assert!(take_changed(&host));

        // A refused edit is not applied, so nothing is shown differently.
        let bad = ControlRequest::ConfigSet {
            key: "no.such.key".to_string(),
            value: "1".to_string(),
        };
        assert_error(dispatch(bad, &host).await, ControlErrorCode::InvalidInput);
        assert!(!take_changed(&host));

        let good = ControlRequest::ConfigSet {
            key: "download.max_concurrent".to_string(),
            value: "7".to_string(),
        };
        let resp = dispatch(good.clone(), &host).await;
        assert!(matches!(resp, ControlResponse::Ok { .. }), "{resp:?}");
        // Not a mutating request, so `after_response` adds nothing: the edit
        // itself signals.
        assert!(take_changed(&host));
    }

    // `notify_one` stores a permit even before anyone waits, so `notified()`
    // called afterwards resolves at once.
    #[tokio::test]
    async fn after_response_notifies_shutdown() {
        let (_env, host) = fixture();
        let resp = ok("shutting down");
        host.after_response(&ControlRequest::Shutdown, &resp).await;
        let notified = tokio::time::timeout(Duration::from_millis(200), host.shutdown.notified());
        assert!(notified.await.is_ok(), "shutdown was not notified");
    }

    // `fixture` never starts the script executor, so `script_sender` is `None`.
    #[tokio::test]
    async fn dispatch_reload_without_scripts_is_unsupported() {
        let (_env, host) = fixture();
        let resp = dispatch(ControlRequest::ReloadScripts, &host).await;
        assert_error(resp, ControlErrorCode::Unsupported);
    }

    #[tokio::test]
    async fn dispatch_set_script_enabled_missing_script_is_not_found() {
        let (_env, host) = fixture();
        let resp = dispatch(
            ControlRequest::SetScriptEnabled {
                name: "does-not-exist.js".to_string(),
                enabled: true,
            },
            &host,
        )
        .await;
        assert_error(resp, ControlErrorCode::NotFound);
    }

    #[tokio::test]
    async fn dispatch_set_script_enabled_rejects_path_components() {
        let (_env, host) = fixture();
        for name in ["", "../x.js", "sub\\x.js", "sub/x.js"] {
            let resp = dispatch(
                ControlRequest::SetScriptEnabled {
                    name: name.to_string(),
                    enabled: true,
                },
                &host,
            )
            .await;
            assert_error(resp, ControlErrorCode::InvalidInput);
        }
    }

    #[tokio::test]
    async fn dispatch_set_script_enabled_saves_the_flag() {
        let (env, host) = fixture();
        let scripts = env.dir.path().join("scripts");
        std::fs::create_dir_all(&scripts).unwrap();
        std::fs::write(scripts.join("a.js"), "// no handlers").unwrap();

        let resp = dispatch(
            ControlRequest::SetScriptEnabled {
                name: "a.js".to_string(),
                enabled: false,
            },
            &host,
        )
        .await;
        assert_eq!(resp, ok("Disabled script: a.js"));
        assert!(!host.state.config.read().await.scripts.files["a.js"]);
        let saved = Config::load(&env.dir);
        assert!(!saved.scripts.files["a.js"]);
    }

    #[tokio::test]
    async fn dispatch_add_no_expand_keeps_brackets_literal() {
        let (_env, host) = fixture();
        let resp = dispatch(
            ControlRequest::Add {
                url: "https://example.com/f[1-3].zip".to_string(),
                folder: None,
                referrer: Some("https://example.org/".to_string()),
                headers: vec![Header {
                    name: "X-Test".to_string(),
                    value: "1".to_string(),
                }],
                immediate: false,
                no_expand: true,
            },
            &host,
        )
        .await;
        let ControlResponse::Added { added, skipped } = resp else {
            panic!("expected Added, got {resp:?}");
        };
        assert!(skipped.is_empty());
        assert_eq!(added.len(), 1);
        assert_eq!(added[0].url, "https://example.com/f[1-3].zip");
        assert!(!added[0].started);
        assert_eq!(added[0].folder_id, "default-folder");

        // The referrer and the header reach the queued task.
        let task = host.manager.get_by_id(added[0].id).await.expect("queued");
        assert_eq!(
            task.headers.get("Referer").map(String::as_str),
            Some("https://example.org/")
        );
        assert_eq!(task.headers.get("X-Test").map(String::as_str), Some("1"));
    }

    #[tokio::test]
    async fn dispatch_add_expands_ranges() {
        let (_env, host) = fixture();
        let resp = dispatch(add_request("https://example.com/f[1-3].zip"), &host).await;
        let ControlResponse::Added { added, skipped } = resp else {
            panic!("expected Added, got {resp:?}");
        };
        assert!(skipped.is_empty());
        let urls: Vec<&str> = added.iter().map(|a| a.url.as_str()).collect();
        assert_eq!(
            urls,
            [
                "https://example.com/f1.zip",
                "https://example.com/f2.zip",
                "https://example.com/f3.zip"
            ]
        );
    }

    #[tokio::test]
    async fn dispatch_add_unknown_folder_is_invalid_input() {
        let (_env, host) = fixture();
        let resp = dispatch(
            ControlRequest::Add {
                url: "https://example.com/f.zip".to_string(),
                folder: Some("no-such-folder".to_string()),
                referrer: None,
                headers: vec![],
                immediate: false,
                no_expand: false,
            },
            &host,
        )
        .await;
        assert_error(resp, ControlErrorCode::InvalidInput);
    }

    #[tokio::test]
    async fn dispatch_add_skips_invalid_urls() {
        let (_env, host) = fixture();
        let resp = dispatch(add_request("not a url"), &host).await;
        let ControlResponse::Added { added, skipped } = resp else {
            panic!("expected Added, got {resp:?}");
        };
        assert!(added.is_empty());
        assert_eq!(
            skipped,
            [SkippedUrl {
                url: "not a url".to_string(),
                reason: "invalid_url".to_string()
            }]
        );

        // A reversed range expands to nothing; it is reported, and the literal
        // URL is not queued instead.
        let resp = dispatch(add_request("https://example.com/[5-1]"), &host).await;
        let ControlResponse::Added { added, skipped } = resp else {
            panic!("expected Added, got {resp:?}");
        };
        assert!(added.is_empty());
        assert_eq!(
            skipped,
            [SkippedUrl {
                url: "https://example.com/[5-1]".to_string(),
                reason: "invalid_url".to_string()
            }]
        );
        assert!(host.manager.get_all_downloads().await.is_empty());
    }

    #[tokio::test]
    async fn dispatch_add_skips_duplicates_in_a_folder_that_prevents_them() {
        let (_env, host) = fixture_with(
            |config| {
                config
                    .folders
                    .get_mut("default-folder")
                    .unwrap()
                    .prevent_duplicate_url = true;
            },
            ManagerSettings::default(),
        );
        let first = dispatch(add_request("https://example.com/f.zip"), &host).await;
        assert!(matches!(first, ControlResponse::Added { ref added, .. } if added.len() == 1));

        let second = dispatch(add_request("https://example.com/f.zip"), &host).await;
        let ControlResponse::Added { added, skipped } = second else {
            panic!("expected Added, got {second:?}");
        };
        assert!(added.is_empty());
        assert_eq!(skipped[0].reason, "duplicate");
    }

    #[tokio::test]
    async fn dispatch_list_filters_by_status_and_folder() {
        let (env, host) = fixture();
        host.manager
            .add_download(task_with_status(&env, DownloadStatus::Pending))
            .await;
        host.manager
            .add_download(task_with_status(&env, DownloadStatus::Error))
            .await;

        let resp = dispatch(
            ControlRequest::List {
                statuses: vec![DownloadStatus::Pending],
                folder: None,
            },
            &host,
        )
        .await;
        let ControlResponse::Tasks { tasks } = resp else {
            panic!("expected Tasks, got {resp:?}");
        };
        assert_eq!(tasks.len(), 1);
        assert_eq!(tasks[0].status, DownloadStatus::Pending);

        let resp = dispatch(
            ControlRequest::List {
                statuses: vec![],
                folder: Some("no-such-folder".to_string()),
            },
            &host,
        )
        .await;
        assert_error(resp, ControlErrorCode::InvalidInput);
    }

    #[tokio::test]
    async fn dispatch_get_finds_history_item() {
        let (env, host) = fixture();
        let task = task_with_status(&env, DownloadStatus::Completed);
        let id = task.id;
        host.manager.add_to_history(task).await;

        let resp = dispatch(ControlRequest::Get { id }, &host).await;
        let ControlResponse::Task { task, in_history } = resp else {
            panic!("expected Task, got {resp:?}");
        };
        assert!(in_history);
        assert_eq!(task.id, id);

        let resp = dispatch(ControlRequest::Get { id: Uuid::new_v4() }, &host).await;
        assert_error(resp, ControlErrorCode::NotFound);
    }

    #[tokio::test]
    async fn dispatch_remove_not_found_code() {
        let (_env, host) = fixture();
        let resp = dispatch(ControlRequest::Remove { id: Uuid::new_v4() }, &host).await;
        assert_error(resp, ControlErrorCode::NotFound);
    }

    #[tokio::test]
    async fn dispatch_pause_unknown_id_is_not_found() {
        let (_env, host) = fixture();
        let resp = dispatch(ControlRequest::Pause { id: Uuid::new_v4() }, &host).await;
        assert_error(resp, ControlErrorCode::NotFound);
    }

    #[tokio::test]
    async fn dispatch_start_all_reports_zero_when_nothing_pending() {
        let (_env, host) = fixture();
        let resp = dispatch(ControlRequest::StartAll { folder: None }, &host).await;
        assert_eq!(resp, ok("Started 0 download(s)"));
    }

    /// `start-all` starts in the order the downloads were added across folders,
    /// not folder by folder: with one slot, the download added first holds it
    /// although its folder sorts after the other one.
    #[tokio::test]
    async fn dispatch_start_all_follows_the_order_of_the_line() {
        use wiremock::matchers::any;
        use wiremock::{Mock, ResponseTemplate};

        let server = wiremock::MockServer::start().await;
        Mock::given(any())
            .respond_with(ResponseTemplate::new(200).set_delay(Duration::from_secs(30)))
            .mount(&server)
            .await;
        let settings = ManagerSettings {
            limits: Limits {
                total: 1,
                ..Limits::default()
            },
            ..ManagerSettings::default()
        };
        let (env, host) = fixture_with(|_| {}, settings);
        let base = chrono::Utc::now();
        let mut ids = Vec::new();
        for (folder, age) in [("folder-b", 0), ("folder-a", 1)] {
            let mut task = task_with_status(&env, DownloadStatus::Pending);
            task.url = format!("{}/{folder}", server.uri());
            task.folder_id = folder.to_string();
            task.created_at = base + chrono::Duration::seconds(age);
            ids.push(task.id);
            host.manager.add_download(task).await;
        }

        let resp = dispatch(ControlRequest::StartAll { folder: None }, &host).await;
        assert_eq!(resp, ok("Started 2 download(s)"));

        let deadline = tokio::time::Instant::now() + Duration::from_secs(10);
        let mut started = Vec::new();
        while started.iter().all(|has| !has) {
            assert!(
                tokio::time::Instant::now() < deadline,
                "no download got the slot"
            );
            tokio::time::sleep(Duration::from_millis(20)).await;
            started.clear();
            for id in &ids {
                let task = host.manager.get_by_id(*id).await.unwrap();
                started.push(task.started_at.is_some());
            }
        }
        assert_eq!(started, [true, false]);

        host.manager.pause_all().await;
    }

    #[tokio::test]
    async fn dispatch_start_all_unknown_folder_is_invalid_input() {
        let (_env, host) = fixture();
        let resp = dispatch(
            ControlRequest::StartAll {
                folder: Some("no-such-folder".to_string()),
            },
            &host,
        )
        .await;
        assert_error(resp, ControlErrorCode::InvalidInput);
    }

    /// A task whose `start_download` holds its claim across a slow
    /// `beforeRequest` round trip. Returns once the claim is held.
    async fn start_slow_task(env: &TestEnv, host: &Host, script_delay: Duration) -> Uuid {
        let mut task = task_with_status(env, DownloadStatus::Pending);
        task.url = "http://127.0.0.1:1/x".to_string();
        task.folder_id = "folder1".to_string();
        let id = task.id;
        host.manager.add_download(task).await;

        let (script_tx, script_rx) = mpsc::channel::<ScriptRequest>();
        // Ends when `script_tx`, owned by the start below, is dropped.
        std::thread::spawn(move || {
            while let Ok(req) = script_rx.recv() {
                if let ScriptRequest::BeforeRequest { ctx, response, .. } = req {
                    std::thread::sleep(script_delay);
                    let _ = response.send((ctx, Ok(())));
                }
            }
        });
        let manager = host.manager.clone();
        let config = host.state.config.clone();
        tokio::spawn(async move {
            let _ = manager.start_download(id, Some(script_tx), config).await;
        });

        let deadline = tokio::time::Instant::now() + Duration::from_secs(2);
        while !host.manager.is_start_in_progress(id) {
            assert!(
                tokio::time::Instant::now() < deadline,
                "start did not claim the id within 2s"
            );
            tokio::time::sleep(Duration::from_millis(5)).await;
        }
        id
    }

    /// A concurrent `pause` waits out the start's claim instead of racing its
    /// write-back.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn dispatch_pause_waits_out_concurrent_start_then_succeeds() {
        let (env, host) = fixture();
        let id = start_slow_task(&env, &host, Duration::from_millis(150)).await;

        let resp = dispatch(ControlRequest::Pause { id }, &host).await;
        assert!(
            matches!(resp, ControlResponse::Ok { .. }),
            "pause must wait out the claim and then succeed, got {resp:?}"
        );
        assert!(!host.manager.is_running(id).await);
        let task = host.manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(task.status, DownloadStatus::Paused);
    }

    /// `pause` gives up with a retryable error once the claim-wait budget is
    /// spent, rather than hang the connection behind a slow script.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn dispatch_pause_busy_while_start_in_progress() {
        let (env, host) = fixture_with(
            |_| {},
            ManagerSettings {
                claim_wait: Duration::from_millis(50),
                ..ManagerSettings::default()
            },
        );
        let id = start_slow_task(&env, &host, Duration::from_millis(500)).await;

        let resp = dispatch(ControlRequest::Pause { id }, &host).await;
        assert_error(resp, ControlErrorCode::InvalidInput);
    }

    #[tokio::test]
    async fn wait_history_item_returns_completed_immediately() {
        let (env, host) = fixture();
        let task = task_with_status(&env, DownloadStatus::Completed);
        let id = task.id;
        host.manager.add_to_history(task).await;

        let resp = dispatch(
            ControlRequest::Wait {
                id,
                timeout_secs: Some(3),
            },
            &host,
        )
        .await;
        let ControlResponse::Waited { outcome, task } = resp else {
            panic!("expected Waited, got {resp:?}");
        };
        assert_eq!(outcome, WaitOutcome::Completed);
        assert_eq!(task.map(|t| t.id), Some(id));
    }

    /// Runs a `wait` on its own task, lets it subscribe, runs `act`, and
    /// returns the reply. The 500 ms bound is well under the 1 s poll
    /// interval, so it proves the event path, not the fallback poll, resolved
    /// the wait.
    async fn wait_resolved_by<F: Future<Output = ()>>(
        host: Arc<Host>,
        id: Uuid,
        act: impl FnOnce(Arc<Host>) -> F,
    ) -> ControlResponse {
        let waiter = tokio::spawn({
            let host = host.clone();
            async move {
                dispatch(
                    ControlRequest::Wait {
                        id,
                        timeout_secs: Some(5),
                    },
                    &host,
                )
                .await
            }
        });
        // Let the wait subscribe before the event fires.
        tokio::time::sleep(Duration::from_millis(50)).await;
        act(host).await;
        tokio::time::timeout(Duration::from_millis(500), waiter)
            .await
            .expect("wait must return promptly after the event")
            .expect("wait task must not panic")
    }

    #[tokio::test]
    async fn wait_removed_task_returns_removed() {
        let (env, host) = fixture();
        let task = task_with_status(&env, DownloadStatus::Pending);
        let id = task.id;
        host.manager.add_download(task).await;

        let resp = wait_resolved_by(Arc::new(host), id, |host| async move {
            let _ = host.manager.remove_download(id).await;
        })
        .await;
        assert_eq!(
            resp,
            ControlResponse::Waited {
                outcome: WaitOutcome::Removed,
                task: None
            }
        );
    }

    #[tokio::test]
    async fn wait_manual_pause_returns_paused() {
        let (env, host) = fixture();
        let task = task_with_status(&env, DownloadStatus::Pending);
        let id = task.id;
        host.manager.add_download(task).await;

        let resp = wait_resolved_by(Arc::new(host), id, |host| async move {
            let _ = host.manager.pause_download(id).await;
        })
        .await;
        let ControlResponse::Waited { outcome, task } = resp else {
            panic!("expected Waited, got {resp:?}");
        };
        assert_eq!(outcome, WaitOutcome::Paused);
        assert_eq!(task.map(|t| t.status), Some(DownloadStatus::Paused));
    }

    /// A handle can outlive its task's presence in every queue (completion
    /// removes the task, saves, and only then adds it to history and drops the
    /// handle). `id` is in no queue or history here, which simulates that gap:
    /// `wait` must not read "missing everywhere" as `Removed` while a handle
    /// is live. The outcome is `Timeout`, which also shows a task nobody
    /// starts is not mistaken for a final state.
    #[tokio::test]
    async fn wait_running_handle_with_no_queue_entry_is_not_removed() {
        let (_env, host) = fixture();
        let id = Uuid::new_v4();
        let handle = tokio::spawn(std::future::pending::<()>());
        host.manager.insert_active_handle_for_test(id, handle).await;

        let resp = tokio::time::timeout(
            Duration::from_secs(3),
            dispatch(
                ControlRequest::Wait {
                    id,
                    timeout_secs: Some(1),
                },
                &host,
            ),
        )
        .await
        .expect("dispatch must return once the server-side timeout elapses");
        assert_eq!(
            resp,
            ControlResponse::Waited {
                outcome: WaitOutcome::Timeout,
                task: None
            },
            "a live handle must not be reported as Removed"
        );

        host.manager.abort_active_handle_for_test(id).await;
    }

    #[tokio::test]
    async fn dispatch_modify_sets_and_clears_referrer() {
        let (env, host) = fixture();
        let task = task_with_status(&env, DownloadStatus::Pending);
        let id = task.id;
        host.manager.add_download(task).await;

        let resp = dispatch(
            ControlRequest::Modify {
                id,
                edit: HeaderEdit {
                    referrer: Some("https://a.example/".to_string()),
                    set_headers: vec![Header {
                        name: "X-Set".to_string(),
                        value: "v".to_string(),
                    }],
                    ..HeaderEdit::default()
                },
            },
            &host,
        )
        .await;
        let ControlResponse::Task { task, .. } = resp else {
            panic!("expected Task, got {resp:?}");
        };
        assert_eq!(
            task.headers.get("Referer").map(String::as_str),
            Some("https://a.example/")
        );
        assert_eq!(task.headers.get("X-Set").map(String::as_str), Some("v"));

        let resp = dispatch(
            ControlRequest::Modify {
                id,
                edit: HeaderEdit {
                    clear_referrer: true,
                    ..HeaderEdit::default()
                },
            },
            &host,
        )
        .await;
        let ControlResponse::Task { task, .. } = resp else {
            panic!("expected Task, got {resp:?}");
        };
        assert!(!task.headers.contains_key("Referer"));
    }

    #[tokio::test]
    async fn modify_remove_header_case_insensitive() {
        let (env, host) = fixture();
        let mut task = task_with_status(&env, DownloadStatus::Pending);
        task.headers.insert("X-Test".to_string(), "1".to_string());
        let id = task.id;
        host.manager.add_download(task).await;

        let resp = dispatch(
            ControlRequest::Modify {
                id,
                edit: HeaderEdit {
                    remove_headers: vec!["x-test".to_string()],
                    ..HeaderEdit::default()
                },
            },
            &host,
        )
        .await;
        let ControlResponse::Task { task, .. } = resp else {
            panic!("expected Task, got {resp:?}");
        };
        assert!(
            !task.headers.contains_key("X-Test"),
            "removal must be case-insensitive"
        );
    }

    #[tokio::test]
    async fn dispatch_modify_unknown_id_is_not_found() {
        let (_env, host) = fixture();
        let resp = dispatch(
            ControlRequest::Modify {
                id: Uuid::new_v4(),
                edit: HeaderEdit::default(),
            },
            &host,
        )
        .await;
        assert_error(resp, ControlErrorCode::NotFound);
    }

    #[tokio::test]
    async fn dispatch_modify_downloading_is_invalid_input() {
        let (env, host) = fixture();
        let task = task_with_status(&env, DownloadStatus::Downloading);
        let id = task.id;
        host.manager.add_download(task).await;
        // `edit_task_headers` rejects through `is_running`, which looks at the
        // handle map and not just the persisted status.
        let handle = tokio::spawn(std::future::pending::<()>());
        host.manager.insert_active_handle_for_test(id, handle).await;

        let resp = dispatch(
            ControlRequest::Modify {
                id,
                edit: HeaderEdit {
                    clear_referrer: true,
                    ..HeaderEdit::default()
                },
            },
            &host,
        )
        .await;
        let message = assert_error(resp, ControlErrorCode::InvalidInput);
        assert!(message.contains("pause the download first"), "{message}");

        host.manager.abort_active_handle_for_test(id).await;
    }

    /// A task in retry backoff (`Paused`, live handle) must not be reported as
    /// freshly started.
    #[tokio::test]
    async fn dispatch_start_running_task_not_reported_started() {
        let (env, host) = fixture();
        let task = task_with_status(&env, DownloadStatus::Paused);
        let id = task.id;
        host.manager.add_download(task).await;
        let handle = tokio::spawn(std::future::pending::<()>());
        host.manager.insert_active_handle_for_test(id, handle).await;

        let resp = dispatch(ControlRequest::Start { id }, &host).await;
        let ControlResponse::Ok { message } = resp else {
            panic!("expected Ok, got {resp:?}");
        };
        assert!(message.contains("already running"), "{message}");

        host.manager.abort_active_handle_for_test(id).await;
    }

    #[tokio::test]
    async fn dispatch_move_to_top_reorders() {
        let (env, host) = fixture();
        let task1 = task_with_status(&env, DownloadStatus::Pending);
        let task2 = task_with_status(&env, DownloadStatus::Pending);
        let id2 = task2.id;
        host.manager.add_download(task1).await;
        host.manager.add_download(task2).await;

        let resp = dispatch(
            ControlRequest::Move {
                id: id2,
                op: MoveOp::ToTop,
            },
            &host,
        )
        .await;
        let ControlResponse::Ok { message } = resp else {
            panic!("expected Ok, got {resp:?}");
        };
        assert!(message.contains("top of queue"), "{message}");
        assert_eq!(host.manager.get_all_downloads().await[0].id, id2);
    }

    #[tokio::test]
    async fn dispatch_move_unknown_id_not_found() {
        let (_env, host) = fixture();
        let resp = dispatch(
            ControlRequest::Move {
                id: Uuid::new_v4(),
                op: MoveOp::ToTop,
            },
            &host,
        )
        .await;
        assert_error(resp, ControlErrorCode::NotFound);
    }

    #[tokio::test]
    async fn dispatch_move_unknown_folder_invalid() {
        let (env, host) = fixture();
        let task = task_with_status(&env, DownloadStatus::Pending);
        let id = task.id;
        host.manager.add_download(task).await;

        let resp = dispatch(
            ControlRequest::Move {
                id,
                op: MoveOp::Folder {
                    folder: "no-such-folder".to_string(),
                },
            },
            &host,
        )
        .await;
        assert_error(resp, ControlErrorCode::InvalidInput);
    }

    #[tokio::test]
    async fn dispatch_move_folder_moves_task() {
        let (env, host) = fixture_with(
            |config| {
                config.folders.insert(
                    "archive".to_string(),
                    Folder {
                        name: "Archive".to_string(),
                        ..Folder::default()
                    },
                );
            },
            ManagerSettings::default(),
        );
        let task = task_with_status(&env, DownloadStatus::Pending);
        let id = task.id;
        host.manager.add_download(task).await;

        let resp = dispatch(
            ControlRequest::Move {
                id,
                op: MoveOp::Folder {
                    folder: "archive".to_string(),
                },
            },
            &host,
        )
        .await;
        let ControlResponse::Ok { message } = resp else {
            panic!("expected Ok, got {resp:?}");
        };
        assert!(message.contains("archive"), "{message}");
        let task = host.manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(task.folder_id, "archive");
    }

    #[tokio::test]
    async fn dispatch_priority_sets_priority() {
        let (env, host) = fixture();
        let task = task_with_status(&env, DownloadStatus::Pending);
        let id = task.id;
        host.manager.add_download(task).await;

        // The wire carries an `i32`, so a negative value must survive.
        for priority in [5, -5] {
            let resp = dispatch(ControlRequest::Priority { id, priority }, &host).await;
            assert_eq!(
                resp,
                ok(format!("Set priority to {priority} for download {id}"))
            );
            assert_eq!(host.manager.get_by_id(id).await.unwrap().priority, priority);
        }

        let resp = dispatch(
            ControlRequest::Priority {
                id: Uuid::new_v4(),
                priority: 1,
            },
            &host,
        )
        .await;
        assert_error(resp, ControlErrorCode::NotFound);
    }

    fn config_set(key: &str, value: &str) -> ControlRequest {
        ControlRequest::ConfigSet {
            key: key.to_string(),
            value: value.to_string(),
        }
    }

    #[tokio::test]
    async fn dispatch_config_set_then_get() {
        let (env, host) = fixture();
        let resp = dispatch(config_set("download.max_concurrent", "7"), &host).await;
        let ControlResponse::Ok { message } = resp else {
            panic!("expected Ok, got {resp:?}");
        };
        assert!(message.contains("download.max_concurrent"), "{message}");
        assert!(message.contains('7'), "{message}");
        // The change reached the file in the injected config directory.
        assert!(env.dir.config_file().exists());
        assert_eq!(Config::load(&env.dir).download.max_concurrent, 7);
        // The running manager uses the new limit without a restart.
        assert_eq!(host.manager.limits().total, 7);

        let resp = dispatch(
            ControlRequest::ConfigGet {
                key: "download.max_concurrent".to_string(),
            },
            &host,
        )
        .await;
        assert_eq!(
            resp,
            ControlResponse::Value {
                value: "7".to_string()
            }
        );
    }

    #[tokio::test]
    async fn dispatch_config_set_unknown_key_invalid() {
        let (_env, host) = fixture();
        let resp = dispatch(config_set("no.such.key", "1"), &host).await;
        assert_error(resp, ControlErrorCode::InvalidInput);
        let resp = dispatch(
            ControlRequest::ConfigGet {
                key: "no.such.key".to_string(),
            },
            &host,
        )
        .await;
        assert_error(resp, ControlErrorCode::InvalidInput);
    }

    #[tokio::test]
    async fn dispatch_config_set_bad_value_leaves_config_unchanged() {
        let (env, host) = fixture();
        let resp = dispatch(config_set("download.max_concurrent", "abc"), &host).await;
        assert_error(resp, ControlErrorCode::InvalidInput);
        assert_eq!(host.state.config.read().await.download.max_concurrent, 3);
        assert!(!env.dir.config_file().exists());
    }

    #[tokio::test]
    async fn dispatch_config_set_failing_validation_leaves_config_unchanged() {
        let (env, host) = fixture();
        let resp = dispatch(config_set("download.max_concurrent_per_folder", "3"), &host).await;
        assert!(matches!(resp, ControlResponse::Ok { .. }), "{resp:?}");
        // 3 per folder x 2 folders at once exceeds the application limit of 3.
        let resp = dispatch(config_set("download.parallel_folder_count", "2"), &host).await;
        let message = assert_error(resp, ControlErrorCode::InvalidInput);
        assert!(message.contains("constraint"), "{message}");

        assert_eq!(
            host.state
                .config
                .read()
                .await
                .download
                .parallel_folder_count,
            None
        );
        assert_eq!(Config::load(&env.dir).download.parallel_folder_count, None);
    }

    /// A config.toml that failed to load is never overwritten: the set is
    /// refused as an internal error and the running configuration stays.
    #[tokio::test]
    async fn dispatch_config_set_after_a_failed_load_is_refused() {
        let (env, host) = fixture();
        let broken = "quit = \"q\"\n[download\n";
        std::fs::write(env.dir.config_file(), broken).unwrap();
        let loaded = Config::load(&env.dir);
        assert!(loaded.load_error().is_some());
        *host.state.config.write().await = loaded;

        let resp = dispatch(config_set("download.max_concurrent", "7"), &host).await;
        let message = assert_error(resp, ControlErrorCode::Internal);
        assert!(message.contains("failed to save config"), "{message}");
        assert_eq!(host.state.config.read().await.download.max_concurrent, 3);
        assert_eq!(
            std::fs::read_to_string(env.dir.config_file()).unwrap(),
            broken
        );
    }

    #[cfg(windows)]
    mod pipe {
        use super::*;
        use crate::ipc::client;
        use crate::ipc::protocol::PROTOCOL_VERSION;
        use crate::ipc::server;
        use tokio::task::JoinHandle;

        /// A host served on a pipe name that no other test or process uses.
        async fn serve_fixture() -> (TestEnv, Arc<Host>, JoinHandle<()>) {
            let (env, mut host) = fixture();
            host.pipe_name = format!(r"\\.\pipe\dwso-test-{}", Uuid::new_v4());
            let host = Arc::new(host);
            let bound = server::bind(&host.pipe_name).await.expect("bind");
            let serve = server::serve(bound, host.clone());
            (env, host, serve)
        }

        async fn call(host: &Host, req: ControlRequest) -> ControlResponse {
            client::send(&host.pipe_name, &req, Some(Duration::from_secs(30)))
                .await
                .expect("send")
        }

        /// Polls `cond` for at most 5 s. Stops early when the server task has
        /// exited, because then the condition can no longer come true.
        async fn wait_until(what: &str, serve: &JoinHandle<()>, mut cond: impl FnMut() -> bool) {
            let deadline = Instant::now() + Duration::from_secs(5);
            while !cond() {
                assert!(
                    !serve.is_finished(),
                    "server stopped while waiting for {what}"
                );
                assert!(Instant::now() < deadline, "timed out waiting for {what}");
                tokio::time::sleep(Duration::from_millis(20)).await;
            }
        }

        #[tokio::test]
        async fn pipe_answers_every_request_type() {
            let (env, host, serve) = serve_fixture().await;

            let ControlResponse::Pong { protocol, .. } = call(&host, ControlRequest::Ping).await
            else {
                panic!("expected Pong");
            };
            assert_eq!(protocol, PROTOCOL_VERSION);

            let ControlResponse::Status { status } = call(&host, ControlRequest::Status).await
            else {
                panic!("expected Status");
            };
            assert_eq!(status.pipe_name, host.pipe_name);
            assert_eq!(status.pending, 0);

            let reply = call(
                &host,
                ControlRequest::Add {
                    url: "https://example.com/a.bin".to_string(),
                    folder: None,
                    referrer: None,
                    headers: vec![],
                    immediate: false,
                    no_expand: false,
                },
            )
            .await;
            let ControlResponse::Added { added, .. } = reply else {
                panic!("expected Added, got {reply:?}");
            };
            let first = added[0].id;
            let reply = call(&host, add_request("https://example.com/b.bin")).await;
            let ControlResponse::Added { added, .. } = reply else {
                panic!("expected Added, got {reply:?}");
            };
            let second = added[0].id;

            let ControlResponse::Tasks { tasks } = call(
                &host,
                ControlRequest::List {
                    statuses: vec![DownloadStatus::Pending],
                    folder: None,
                },
            )
            .await
            else {
                panic!("expected Tasks");
            };
            assert_eq!(tasks.len(), 2);

            let ControlResponse::Task { in_history, .. } =
                call(&host, ControlRequest::Get { id: first }).await
            else {
                panic!("expected Task");
            };
            assert!(!in_history);

            let reply = call(
                &host,
                ControlRequest::Modify {
                    id: first,
                    edit: HeaderEdit {
                        referrer: Some("https://r.example/".to_string()),
                        ..HeaderEdit::default()
                    },
                },
            )
            .await;
            let ControlResponse::Task { task, .. } = reply else {
                panic!("expected Task, got {reply:?}");
            };
            assert_eq!(
                task.headers.get("Referer").map(String::as_str),
                Some("https://r.example/")
            );

            let reply = call(
                &host,
                ControlRequest::Priority {
                    id: first,
                    priority: -5,
                },
            )
            .await;
            assert!(matches!(reply, ControlResponse::Ok { .. }), "{reply:?}");
            let reply = call(
                &host,
                ControlRequest::Move {
                    id: second,
                    op: MoveOp::ToTop,
                },
            )
            .await;
            assert!(matches!(reply, ControlResponse::Ok { .. }), "{reply:?}");
            let ControlResponse::Tasks { tasks } = call(
                &host,
                ControlRequest::List {
                    statuses: vec![],
                    folder: None,
                },
            )
            .await
            else {
                panic!("expected Tasks");
            };
            assert_eq!(tasks[0].id, second);

            let reply = call(&host, config_set("download.max_concurrent", "5")).await;
            assert!(matches!(reply, ControlResponse::Ok { .. }), "{reply:?}");
            let reply = call(
                &host,
                ControlRequest::ConfigGet {
                    key: "download.max_concurrent".to_string(),
                },
            )
            .await;
            assert_eq!(
                reply,
                ControlResponse::Value {
                    value: "5".to_string()
                }
            );

            let reply = call(&host, add_request("https://example.com/[5-1]")).await;
            let ControlResponse::Added { added, skipped } = reply else {
                panic!("expected Added, got {reply:?}");
            };
            assert!(added.is_empty());
            assert_eq!(
                skipped,
                [SkippedUrl {
                    url: "https://example.com/[5-1]".to_string(),
                    reason: "invalid_url".to_string()
                }]
            );

            // The queue is saved after the reply, so it shows up shortly after;
            // the last snapshot taken holds both tasks and the new priority.
            let queue_file = env.dir.queue_file();
            wait_until("queue.json to hold both added tasks", &serve, || {
                std::fs::read_to_string(&queue_file).is_ok_and(|saved| {
                    saved.contains(&first.to_string())
                        && saved.contains(&second.to_string())
                        && saved.contains("-5")
                })
            })
            .await;

            let reply = call(&host, ControlRequest::Shutdown).await;
            assert_eq!(reply, ok("shutting down"));
            tokio::time::timeout(Duration::from_secs(5), host.shutdown.notified())
                .await
                .expect("shutdown was not notified");
            serve.abort();
        }

        #[tokio::test]
        async fn pipe_wait_completes_for_a_wiremock_download() {
            let (env, host, serve) = serve_fixture().await;
            let server = wiremock::MockServer::start().await;
            mount_user_filename_server(&server, "/file.bin", None).await;

            let reply = call(
                &host,
                ControlRequest::Add {
                    url: format!("{}/file.bin", server.uri()),
                    folder: None,
                    referrer: None,
                    headers: vec![],
                    immediate: true,
                    no_expand: false,
                },
            )
            .await;
            let ControlResponse::Added { added, .. } = reply else {
                panic!("expected Added, got {reply:?}");
            };
            assert!(added[0].started, "{:?}", added[0].start_error);
            let id = added[0].id;

            // A failed download answers `failed`, so this cannot hang; the 20 s
            // server-side bound covers a stalled one.
            let reply = call(
                &host,
                ControlRequest::Wait {
                    id,
                    timeout_secs: Some(20),
                },
            )
            .await;
            let ControlResponse::Waited { outcome, task } = reply else {
                panic!("expected Waited, got {reply:?}");
            };
            assert_eq!(outcome, WaitOutcome::Completed);
            assert_eq!(task.map(|t| t.status), Some(DownloadStatus::Completed));
            let body = std::fs::read(env.dir.path().join("downloads").join("file.bin"))
                .expect("downloaded file");
            assert_eq!(body, b"complete file contents");

            serve.abort();
        }
    }
}
