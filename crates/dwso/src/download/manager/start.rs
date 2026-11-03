use super::claims::{ActiveEntry, StartClaim};
use super::{DownloadEvent, DownloadManager, StartOutcome};
use crate::app::config::Config;
use crate::download::circuit_breaker::CircuitBreaker;
use crate::download::circuit_breaker::{CircuitState, extract_domain};
use crate::download::task::DownloadStatus;
use crate::script::events::BeforeRequestContext;
use crate::script::executor::ScriptRequest;
use crate::script::loader::{effective_script_files, folder_scripts_disabled};
use crate::script::sender::send_script_request;
use anyhow::Result;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, mpsc};
use uuid::Uuid;

/// Holds the half-open probe slot of a domain's circuit breaker for a start
/// that was admitted as the recovery probe. Dropping it without calling
/// [`ProbeGuard::settle`] (pause, remove, refused start, aborted download)
/// gives the slot back; otherwise the breaker would block the domain until the
/// process restarts.
struct ProbeGuard {
    breaker: Arc<CircuitBreaker>,
    domain: String,
    settled: bool,
}

impl ProbeGuard {
    /// The attempt recorded a verdict on the breaker for `verdict_domain`. It
    /// settles the probe only when that is the domain the probe was taken for:
    /// a beforeRequest hook can rewrite the URL, and the verdict then lands on
    /// another domain, so the probe slot must be given back.
    fn settle(&mut self, verdict_domain: &str) {
        if self.domain == verdict_domain {
            self.settled = true;
        }
    }
}

impl Drop for ProbeGuard {
    fn drop(&mut self) {
        if !self.settled {
            self.breaker.release_probe(&self.domain);
        }
    }
}

/// Start of the task log line written when the active folder limit rejects a
/// start; also used to avoid writing that line twice in a row.
const FOLDER_LIMIT_LOG_PREFIX: &str = "Not started: active folder limit reached";

impl DownloadManager {
    /// Starts a download for `id`. Concurrent calls for the same id collapse
    /// into a single start: only the first caller to claim `id` proceeds, and
    /// the rest return `Ok(Busy)` immediately without touching the task. A
    /// call for a task whose download handle is still running (for example
    /// during retry backoff, where the status is `Paused` but a handle is
    /// still alive) is `Ok(AlreadyRunning)`.
    pub async fn start_download(
        &self,
        id: Uuid,
        script_sender: Option<mpsc::Sender<ScriptRequest>>,
        config: Arc<tokio::sync::RwLock<Config>>,
    ) -> Result<StartOutcome> {
        let Some(_claim) = StartClaim::try_acquire(&self.start_claims, id) else {
            return Ok(StartOutcome::Busy);
        };

        if self.is_running(id).await {
            return Ok(StartOutcome::AlreadyRunning);
        }

        let mut task = self
            .get_by_id(id)
            .await
            .ok_or_else(|| anyhow::anyhow!("Task not found"))?;

        if task.status == DownloadStatus::Downloading {
            return Ok(StartOutcome::AlreadyRunning);
        }

        // Check circuit breaker for the domain. A half-open circuit admits this
        // start as its single probe; the guard returns the slot unless the run
        // reaches a verdict.
        let mut probe_guard = None;
        if let Some(domain) = extract_domain(&task.url) {
            match self.circuit_breaker.can_request(&domain) {
                CircuitState::Open => {
                    return Err(anyhow::anyhow!(
                        "Circuit breaker open for domain '{}'. Too many consecutive failures.",
                        domain
                    ));
                }
                CircuitState::HalfOpen => {
                    tracing::info!("Testing recovery for domain '{}'", domain);
                    probe_guard = Some(ProbeGuard {
                        breaker: self.circuit_breaker.clone(),
                        domain,
                        settled: false,
                    });
                }
                CircuitState::Closed => {}
            }
        }

        // Try to activate folder (check active folder limit)
        let folder_id = task.folder_id.clone();
        if !self.try_activate_folder(&folder_id).await {
            let active_count = self.active_folders.read().await.len();
            // The rejection is otherwise visible only in the app log, so a task
            // that stays Pending looks stuck. Log it once on the task itself;
            // repeated start attempts would only add identical lines.
            if let Some(queue) = self.get_folder_queue(&folder_id).await {
                let limit = self.parallel_folder_count;
                queue
                    .modify(id, |t| {
                        let already_logged = t
                            .logs
                            .last()
                            .is_some_and(|e| e.message.starts_with(FOLDER_LIMIT_LOG_PREFIX));
                        if !already_logged {
                            t.log_info(format!(
                                "{FOLDER_LIMIT_LOG_PREFIX} ({active_count}/{limit}). Will start when another folder finishes (auto-start) or when started again."
                            ));
                        }
                    })
                    .await;
            }
            return Err(anyhow::anyhow!(
                "Cannot start download: folder '{}' cannot be activated ({} folders already active, max active folders: {})",
                folder_id,
                active_count,
                self.parallel_folder_count
            ));
        }

        // Get folder queue and its semaphore
        let folder_queue = self.get_or_create_folder_queue(&folder_id).await;
        let folder_semaphore = folder_queue.semaphore();

        // A folder can opt out of scripting. Dropping the sender here covers every
        // hook for this run: beforeRequest, the retry loop's download_task calls,
        // and the error hook (script_sender_for_error is cloned from it below).
        let folder_disabled = folder_scripts_disabled(&*config.read().await, &task.folder_id);
        let script_sender = if folder_disabled { None } else { script_sender };

        // Hook Point 1: beforeRequest - Modify URL, headers, user-agent before HTTP request
        // Execute via message passing BEFORE spawning download task
        if let Some(ref sender) = script_sender {
            // Compute effective script_files (Application + Folder override)
            let effective_script_files =
                effective_script_files(&*config.read().await, &task.folder_id);

            let ctx = BeforeRequestContext {
                url: task.url.clone(),
                headers: task.headers.clone().into_iter().collect(),
                user_agent: task.user_agent.clone(),
                download_id: Some(task.id.to_string()),
            };

            // Send request and await response
            match send_script_request(sender, move |response_tx| ScriptRequest::BeforeRequest {
                ctx,
                effective_script_files,
                response: response_tx,
            })
            .await
            {
                Ok((modified_ctx, Ok(()))) => {
                    // Apply modifications from script
                    task.url = modified_ctx.url;
                    task.headers = modified_ctx.headers.into_iter().collect();
                    task.user_agent = modified_ctx.user_agent;
                    task.log_info("beforeRequest hook executed".to_string());
                }
                Ok((_, Err(e))) => {
                    tracing::error!("beforeRequest hook error: {}", e);
                }
                Err(e) => {
                    tracing::error!("beforeRequest error: {}", e);
                }
            }
        }

        // Update folder task counts based on previous status
        let previous_status = task.status;
        task.status = DownloadStatus::Downloading;
        task.started_at = Some(chrono::Utc::now());
        task.error_message = None; // Clear any previous error
        task.log_info(format!("Starting download: {}", task.url));
        folder_queue.update(task.clone()).await;

        // Update counts: transition from Pending/Paused to Downloading
        // Note: FolderQueue.update() handles count updates internally
        match previous_status {
            DownloadStatus::Pending | DownloadStatus::Paused | DownloadStatus::Error => {
                // Status transition handled by folder_queue.update()
            }
            _ => {}
        }

        // Resume only for interrupted tasks (Paused/Error), not for new downloads
        let is_resuming = matches!(
            previous_status,
            DownloadStatus::Paused | DownloadStatus::Error
        );

        // Clone folder queue for the spawned task
        let queue = folder_queue.clone();
        let http_client = self.http_client.clone();
        let global_semaphore = self.global_semaphore.clone();
        let script_sender_for_error = script_sender.clone();
        let max_retries = self.max_retries;
        let retry_delay_secs = self.retry_delay_secs;
        let manager_for_cleanup = self.clone();
        let circuit_breaker = self.circuit_breaker.clone();
        let history = self.history.clone();
        let task_url = task.url.clone();

        let generation = self.next_generation.fetch_add(1, Ordering::Relaxed);
        let in_backoff = Arc::new(AtomicBool::new(false));
        // Clone before `in_backoff` is moved into `body`; the entry keeps this one.
        let entry_in_backoff = in_backoff.clone();
        let body = async move {
            // Acquire both global and folder semaphore permits. The semaphores
            // are never closed in normal operation, but handle the error path
            // gracefully instead of panicking the download task (which would
            // leave the task stuck `Downloading` and leak its folder slot).
            let _global_permit = match global_semaphore.acquire().await {
                Ok(permit) => permit,
                Err(_) => {
                    tracing::error!(
                        "Global semaphore closed; aborting download '{}'",
                        task.filename
                    );
                    manager_for_cleanup
                        .abort_unstarted(&queue, task, &folder_id)
                        .await;
                    return;
                }
            };
            let _folder_permit = match folder_semaphore.acquire().await {
                Ok(permit) => permit,
                Err(_) => {
                    tracing::error!(
                        "Folder semaphore closed; aborting download '{}'",
                        task.filename
                    );
                    manager_for_cleanup
                        .abort_unstarted(&queue, task, &folder_id)
                        .await;
                    return;
                }
            };

            tracing::debug!(
                "Acquired slots for '{}' (folder: {})",
                task.filename,
                folder_id
            );

            let mut current_task = task.clone();
            // Emitted only after the folder slot is released below: a listener
            // that starts the next task on this event (the daemon's sweep)
            // would otherwise be refused while this folder still counts as
            // active.
            let terminal_event;

            // Retry loop
            loop {
                // A download that started fresh (Pending) has `is_resuming ==
                // false`, but once an attempt has resolved and deduped the
                // on-disk filename (`filename_settled`), every following
                // attempt in this loop is a resume of that file, not a new
                // download. Deliberately not bare `retry_count > 0`: a
                // failure before filename resolution (e.g. `get_info` itself
                // erroring) bumps `retry_count` without ever having verified
                // that `current_task.filename` is this task's own file, and
                // treating that as resumable could adopt an unrelated file
                // of the same name as this task's partial.
                let attempt_is_resuming = is_resuming || current_task.filename_settled;
                // Clone Arc-wrapped types (cheap) and task for retry attempt
                match manager_for_cleanup
                    .download_task(
                        current_task.clone(),
                        &http_client,
                        queue.clone(),
                        script_sender.clone(),
                        config.clone(),
                        attempt_is_resuming,
                    )
                    .await
                {
                    Ok(completed_task) => {
                        // Add completed task to history for display of finished items
                        history.write().await.add_completed(completed_task);

                        // Download succeeded - record success for circuit breaker
                        if let Some(domain) = extract_domain(&task_url) {
                            circuit_breaker.record_success(&domain);
                            if let Some(guard) = probe_guard.as_mut() {
                                guard.settle(&domain);
                            }
                        }
                        terminal_event = DownloadEvent::Completed { task_id: id };
                        break;
                    }
                    Err(e) => {
                        tracing::error!("Download failed for {}: {}", current_task.filename, e);

                        // `download_task` resolves and persists (via
                        // `queue.update`) the filename/etag/size/resume
                        // support for this attempt on its own local clone of
                        // the task, but never hands the mutation back to this
                        // loop. Re-read it so the next attempt looks for the
                        // file this attempt actually left on disk, instead of
                        // the values `current_task` started this attempt
                        // with.
                        if let Some(refreshed) = queue.get_by_id(current_task.id).await {
                            current_task = refreshed;
                        }

                        current_task.error_message = Some(e.to_string());
                        current_task.retry_count += 1;
                        current_task.log_error(format!(
                            "Download failed (attempt {}): {}",
                            current_task.retry_count, e
                        ));

                        // Check if we should retry
                        if current_task.retry_count < max_retries {
                            // Calculate exponential backoff delay: base_delay * 2^(retry_count - 1)
                            // Cap the exponent so a large retry_count can't overflow the shift.
                            let exponent = current_task.retry_count.saturating_sub(1).min(16);
                            let backoff_delay =
                                retry_delay_secs.saturating_mul(2_u64.pow(exponent));
                            tracing::info!(
                                "Retrying download {} in {} seconds (attempt {}/{})",
                                current_task.filename,
                                backoff_delay,
                                current_task.retry_count + 1,
                                max_retries
                            );
                            current_task.status = DownloadStatus::Paused;
                            current_task
                                .log_info(format!("Retrying in {} seconds...", backoff_delay));
                            // Flag after the write, so a reader that sees backoff
                            // also sees this attempt's retry_count.
                            queue.update(current_task.clone()).await;
                            in_backoff.store(true, Ordering::Relaxed);

                            // Wait before retry with exponential backoff
                            tokio::time::sleep(tokio::time::Duration::from_secs(backoff_delay))
                                .await;

                            // Prepare for retry
                            current_task.status = DownloadStatus::Downloading;
                            current_task.error_message = None;
                            queue.update(current_task.clone()).await;
                            in_backoff.store(false, Ordering::Relaxed);
                        } else {
                            // Max retries exceeded, mark as error
                            current_task.status = DownloadStatus::Error;
                            current_task
                                .log_error(format!("Max retries ({}) exceeded", max_retries));

                            // Hook Point 4: error - fire-and-forget, but queued before
                            // the queue write and the Failed event, so a `wait`
                            // unblocked by either one, or a standalone process exiting
                            // right after them, still has the request in the channel
                            // by the time it flushes. The send is inline (not
                            // spawn_blocking): this is an unbounded std channel, so
                            // send() never blocks.
                            if let Some(ref sender) = script_sender_for_error {
                                let effective_script_files = effective_script_files(
                                    &*config.read().await,
                                    &current_task.folder_id,
                                );

                                let ctx = crate::script::events::ErrorContext {
                                    url: current_task.url.clone(),
                                    filename: Some(current_task.filename.clone()),
                                    error: current_task
                                        .error_message
                                        .as_deref()
                                        .unwrap_or("Unknown error")
                                        .to_string(),
                                    retry_count: current_task.retry_count,
                                    status_code: current_task.last_status_code,
                                };

                                if let Err(e) = sender.send(ScriptRequest::Error {
                                    ctx,
                                    effective_script_files,
                                }) {
                                    tracing::error!("Failed to send error hook: {}", e);
                                }
                            }

                            queue.update(current_task.clone()).await;
                            terminal_event = DownloadEvent::Failed {
                                task_id: id,
                                error: current_task.error_message.clone().unwrap_or_default(),
                            };

                            // Record failure for circuit breaker
                            if let Some(domain) = extract_domain(&task_url) {
                                circuit_breaker.record_failure(&domain);
                                if let Some(guard) = probe_guard.as_mut() {
                                    guard.settle(&domain);
                                }
                            }

                            break;
                        }
                    }
                }
            }

            // Cleanup: the terminal queue operation already adjusted the count
            // (download_task removes the task on success, or marks it Error on
            // failure), so only the folder slot needs releasing here. Calling
            // decrement_downloading here would double-count and wrongly free a
            // sibling download's slot when several run in the same folder.
            manager_for_cleanup
                .deactivate_folder_if_empty(&folder_id)
                .await;
            manager_for_cleanup.emit(terminal_event);
        };

        // Insert happens while holding the write lock, so the spawned body's
        // release (which takes the same lock) cannot run before the entry
        // exists, even if the body finishes immediately.
        let releaser = self.clone();
        let mut active = self.active_downloads.write().await;
        let handle = tokio::spawn(async move {
            body.await;
            releaser.release_active_entry(id, generation).await;
        });
        active.insert(
            id,
            ActiveEntry {
                handle,
                generation,
                in_backoff: entry_in_backoff,
            },
        );
        drop(active);

        self.emit(DownloadEvent::Started { task_id: id });

        Ok(StartOutcome::Started)
    }

    /// Resume all paused and error downloads
    /// Returns the number of downloads resumed
    pub async fn resume_all(
        &self,
        script_sender: Option<mpsc::Sender<ScriptRequest>>,
        config: Arc<tokio::sync::RwLock<Config>>,
    ) -> usize {
        let downloads = self.get_all_downloads().await;
        let resumable: Vec<Uuid> = downloads
            .iter()
            .filter(|t| matches!(t.status, DownloadStatus::Paused | DownloadStatus::Error))
            .map(|t| t.id)
            .collect();

        let mut resumed = 0;
        for id in resumable {
            if matches!(
                self.start_download(id, script_sender.clone(), config.clone())
                    .await,
                Ok(StartOutcome::Started)
            ) {
                resumed += 1;
            }
        }
        resumed
    }

    // ========== Batch Operations ==========

    /// Start all pending tasks in a specific folder
    /// Returns the number of tasks started
    pub async fn start_folder_tasks(
        &self,
        folder_id: &str,
        script_sender: Option<mpsc::Sender<ScriptRequest>>,
        config: Arc<tokio::sync::RwLock<Config>>,
    ) -> usize {
        let queue = match self.get_folder_queue(folder_id).await {
            Some(q) => q,
            None => return 0,
        };

        let pending_tasks = queue.get_pending_tasks().await;
        let mut started = 0;

        for task in pending_tasks {
            if matches!(
                self.start_download(task.id, script_sender.clone(), config.clone())
                    .await,
                Ok(StartOutcome::Started)
            ) {
                started += 1;
            }
        }

        started
    }

    /// Start all pending tasks across all folders
    /// Returns the number of tasks started
    pub async fn start_all_tasks(
        &self,
        script_sender: Option<mpsc::Sender<ScriptRequest>>,
        config: Arc<tokio::sync::RwLock<Config>>,
    ) -> usize {
        let downloads = self.get_all_downloads().await;
        let pending: Vec<Uuid> = downloads
            .iter()
            .filter(|t| t.status == DownloadStatus::Pending)
            .map(|t| t.id)
            .collect();

        let mut started = 0;
        for id in pending {
            if matches!(
                self.start_download(id, script_sender.clone(), config.clone())
                    .await,
                Ok(StartOutcome::Started)
            ) {
                started += 1;
            }
        }

        started
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::{Config, Folder};
    use crate::download::circuit_breaker::CircuitBreakerConfig;
    use crate::download::manager::test_support::{
        TestEnv, limits, mount_user_filename_server, test_manager, test_manager_with,
    };
    use crate::download::manager::{DownloadEvent, RunState, StartOutcome};
    use crate::download::task::{DownloadStatus, DownloadTask};
    use crate::script::executor::ScriptRequest;
    use std::sync::{Arc, mpsc};

    /// A download that exhausts its retries must have already queued the
    /// error hook request by the time the `Failed` event is observable, so a
    /// `wait` unblocked by that event (or a standalone process exiting right
    /// after it) still sees the hook in the channel. Needs a multi-thread
    /// runtime: on a current-thread runtime the test task would only resume
    /// (and observe `Failed`) after the download task itself yields, which
    /// would hide a stale ordering where the hook is sent after `emit`.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn error_hook_queued_before_failed_event() {
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 1, 0));
        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let mut events = manager.subscribe();
        let (script_tx, script_rx) = mpsc::channel::<ScriptRequest>();
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));

        // `start_download` awaits the beforeRequest hook's response before it
        // returns, so a single blocking recv answers it and hands the
        // receiver back untouched for the assertion below.
        let responder = tokio::task::spawn_blocking(move || {
            if let Ok(ScriptRequest::BeforeRequest { ctx, response, .. }) = script_rx.recv() {
                let _ = response.send((ctx, Ok(())));
            }
            script_rx
        });

        assert_eq!(
            manager
                .start_download(id, Some(script_tx), config)
                .await
                .expect("start must succeed"),
            StartOutcome::Started
        );

        let script_rx = responder.await.expect("responder task panicked");

        let wait_for_failed = async {
            loop {
                match events.recv().await {
                    Ok(DownloadEvent::Failed { task_id, .. }) if task_id == id => return,
                    Ok(_) => continue,
                    Err(e) => panic!("event channel closed before Failed: {e}"),
                }
            }
        };
        tokio::time::timeout(tokio::time::Duration::from_secs(10), wait_for_failed)
            .await
            .expect("did not observe Failed within timeout");

        match script_rx.try_recv() {
            Ok(ScriptRequest::Error { .. }) => {}
            other => panic!("expected a queued Error hook request, got {other:?}"),
        }
    }

    /// With the sender dropped for the folder, neither the beforeRequest hook
    /// nor the error hook may be sent. A sent beforeRequest would hang
    /// `start_download` because nobody answers it, hence the timeout.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn folder_with_scripts_disabled_sends_no_hooks() {
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 1, 0));
        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let folder = Folder {
            scripts_enabled: Some(false),
            ..Folder::default()
        };
        let mut cfg = Config::default();
        cfg.folders.insert("folder1".to_string(), folder);
        let config = Arc::new(tokio::sync::RwLock::new(cfg));

        let mut events = manager.subscribe();
        let (script_tx, script_rx) = mpsc::channel::<ScriptRequest>();

        let outcome = tokio::time::timeout(
            tokio::time::Duration::from_secs(5),
            manager.start_download(id, Some(script_tx), config),
        )
        .await
        .expect("start_download hung: a hook was probably sent")
        .expect("start must succeed");
        assert_eq!(outcome, StartOutcome::Started);

        let wait_for_failed = async {
            loop {
                match events.recv().await {
                    Ok(DownloadEvent::Failed { task_id, .. }) if task_id == id => return,
                    Ok(_) => continue,
                    Err(e) => panic!("event channel closed before Failed: {e}"),
                }
            }
        };
        tokio::time::timeout(tokio::time::Duration::from_secs(10), wait_for_failed)
            .await
            .expect("did not observe Failed within timeout");

        assert!(
            script_rx.try_recv().is_err(),
            "no hook request may be sent for a folder with scripts disabled"
        );
    }

    /// Content-Disposition variant of the regression above: a server (like
    /// Hugging Face's `resolve/main` redirect) names the file via
    /// Content-Disposition on every `HEAD`, not just the first. That must
    /// not be allowed to override an earlier attempt's unique-name dedup on
    /// a resuming retry -- otherwise it silently re-targets the retry at an
    /// unrelated file that happens to have the server's name.
    #[tokio::test]
    async fn retry_keeps_deduped_name_despite_content_disposition_every_attempt() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let mock_server = MockServer::start().await;
        let full_data = b"complete file contents";

        // The URL itself gives no filename hint; the server always supplies
        // one via Content-Disposition, on every HEAD.
        Mock::given(method("HEAD"))
            .and(path("/download"))
            .respond_with(
                ResponseTemplate::new(200)
                    .append_header("Content-Length", full_data.len().to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v1\"")
                    .append_header("Content-Disposition", "attachment; filename=\"file.bin\""),
            )
            .mount(&mock_server)
            .await;

        // First attempt fails outright, before any bytes are written.
        Mock::given(method("GET"))
            .and(path("/download"))
            .respond_with(ResponseTemplate::new(500))
            .up_to_n_times(1)
            .mount(&mock_server)
            .await;

        // The retry succeeds with the full body.
        Mock::given(method("GET"))
            .and(path("/download"))
            .respond_with(
                ResponseTemplate::new(200)
                    .set_body_bytes(full_data.to_vec())
                    .append_header("Content-Length", full_data.len().to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v1\""),
            )
            .mount(&mock_server)
            .await;

        let temp_dir = tempfile::tempdir().unwrap();
        // An unrelated file already occupying the Content-Disposition name.
        std::fs::write(
            temp_dir.path().join("file.bin"),
            b"unrelated existing content",
        )
        .unwrap();

        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 0));
        let mut task = DownloadTask::new(
            format!("{}/download", mock_server.uri()),
            temp_dir.path().to_path_buf(),
        );
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let mut events = manager.subscribe();
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager
                .start_download(id, None, config)
                .await
                .expect("start must succeed"),
            StartOutcome::Started
        );

        let wait_for_completed = async {
            loop {
                match events.recv().await {
                    Ok(DownloadEvent::Completed { task_id }) if task_id == id => return,
                    Ok(_) => continue,
                    Err(e) => panic!("event channel closed before Completed: {e}"),
                }
            }
        };
        tokio::time::timeout(tokio::time::Duration::from_secs(10), wait_for_completed)
            .await
            .expect("did not observe Completed within timeout");

        let unrelated =
            std::fs::read(temp_dir.path().join("file.bin")).expect("unrelated file exists");
        assert_eq!(
            unrelated, b"unrelated existing content",
            "a Content-Disposition name repeated on the retry must not override the earlier dedup"
        );

        let siblings: Vec<_> = std::fs::read_dir(temp_dir.path())
            .unwrap()
            .filter_map(|e| e.ok())
            .map(|e| e.file_name().to_string_lossy().to_string())
            .filter(|name| name != "file.bin")
            .collect();
        assert_eq!(
            siblings.len(),
            1,
            "expected exactly one deduped sibling holding the download, got {siblings:?}"
        );
        let content = std::fs::read(temp_dir.path().join(&siblings[0])).unwrap();
        assert_eq!(content, full_data);
    }

    #[tokio::test]
    async fn retry_restarts_into_same_file_when_resource_changed() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let mock_server = MockServer::start().await;
        let new_data = b"NEW-CONTENT-AFTER-CHANGE!!";

        Mock::given(method("HEAD"))
            .and(path("/changed.bin"))
            .respond_with(
                ResponseTemplate::new(200)
                    .append_header("Content-Length", new_data.len().to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v2\""),
            )
            .mount(&mock_server)
            .await;

        Mock::given(method("GET"))
            .and(path("/changed.bin"))
            .respond_with(
                ResponseTemplate::new(200)
                    .set_body_bytes(new_data.to_vec())
                    .append_header("Content-Length", new_data.len().to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v2\""),
            )
            .mount(&mock_server)
            .await;

        let temp_dir = tempfile::tempdir().unwrap();
        // Stale partial file left by an earlier attempt against the old
        // version of the resource.
        std::fs::write(temp_dir.path().join("changed.bin"), b"stale-old-bytes").unwrap();

        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 0));
        let mut task = DownloadTask::new(
            format!("{}/changed.bin", mock_server.uri()),
            temp_dir.path().to_path_buf(),
        );
        task.folder_id = "folder1".to_string();
        // A previously interrupted task, resumable in principle, whose
        // stored etag no longer matches what the server has now.
        task.status = DownloadStatus::Paused;
        task.resume_supported = true;
        task.etag = Some("\"v1\"".to_string());
        task.size = Some(15);
        let id = task.id;
        manager.add_download(task).await;

        let mut events = manager.subscribe();
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager
                .start_download(id, None, config)
                .await
                .expect("start must succeed"),
            StartOutcome::Started
        );

        let wait_for_completed = async {
            loop {
                match events.recv().await {
                    Ok(DownloadEvent::Completed { task_id }) if task_id == id => return,
                    Ok(_) => continue,
                    Err(e) => panic!("event channel closed before Completed: {e}"),
                }
            }
        };
        tokio::time::timeout(tokio::time::Duration::from_secs(10), wait_for_completed)
            .await
            .expect("did not observe Completed within timeout");

        let content =
            std::fs::read(temp_dir.path().join("changed.bin")).expect("final file exists");
        assert_eq!(
            content, new_data,
            "a changed resource must be rewritten in full, not appended to the stale partial"
        );

        let siblings: Vec<_> = std::fs::read_dir(temp_dir.path())
            .unwrap()
            .filter_map(|e| e.ok())
            .map(|e| e.file_name().to_string_lossy().to_string())
            .collect();
        assert_eq!(
            siblings,
            vec!["changed.bin".to_string()],
            "an etag mismatch must restart into the same file, not a [UnixTime]-suffixed sibling"
        );

        let requests = mock_server
            .received_requests()
            .await
            .expect("request recording enabled");
        let get_request = requests
            .iter()
            .find(|r| r.method == wiremock::http::Method::GET)
            .expect("GET request recorded");
        assert!(
            get_request.headers.get("range").is_none(),
            "a detected resource change must not attempt a ranged resume"
        );
    }

    /// wiremock validates that a response's body matches its declared
    /// `Content-Length` (it panics rather than hand the client a body
    /// shorter than advertised), so there is no way to make it cut a live
    /// stream mid-transfer the way a dropped connection would. This
    /// reproduces the reported scenario the other faithful way available: a
    /// partial file already on disk, as a real earlier attempt would leave
    /// one, for a task whose `retry_count` is already nonzero while its
    /// persisted status is still `Pending` (never reached `Paused`) -- the
    /// exact combination that made every retry after a mid-stream failure
    /// treat itself as a brand new download instead of a resume.
    #[tokio::test]
    async fn retry_resumes_partial_file_into_same_name() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let mock_server = MockServer::start().await;
        let full_data = b"0123456789ABCDEFGHIJ";
        let split_at = 8usize;

        Mock::given(method("HEAD"))
            .and(path("/file.bin"))
            .respond_with(
                ResponseTemplate::new(200)
                    .append_header("Content-Length", full_data.len().to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v1\""),
            )
            .mount(&mock_server)
            .await;

        // The only GET this test expects: a ranged request for the bytes
        // still missing from the partial file created below.
        Mock::given(method("GET"))
            .and(path("/file.bin"))
            .respond_with(
                ResponseTemplate::new(206)
                    .set_body_bytes(full_data[split_at..].to_vec())
                    .append_header("Content-Length", (full_data.len() - split_at).to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v1\""),
            )
            .mount(&mock_server)
            .await;

        let temp_dir = tempfile::tempdir().unwrap();
        // Partial bytes an earlier, already-failed attempt left behind.
        std::fs::write(temp_dir.path().join("file.bin"), &full_data[..split_at]).unwrap();

        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 0));
        let mut task = DownloadTask::new(
            format!("{}/file.bin", mock_server.uri()),
            temp_dir.path().to_path_buf(),
        );
        task.folder_id = "folder1".to_string();
        // Status Pending (never persisted as Paused), but a prior attempt in
        // this task's lifetime already resolved/deduped the filename and
        // produced the partial file above -- the case the fix's
        // `is_resuming || filename_settled` rule covers.
        task.retry_count = 2;
        task.filename_settled = true;
        task.resume_supported = true;
        task.etag = Some("\"v1\"".to_string());
        task.size = Some(full_data.len() as u64);
        let id = task.id;
        manager.add_download(task).await;

        let mut events = manager.subscribe();
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager
                .start_download(id, None, config)
                .await
                .expect("start must succeed"),
            StartOutcome::Started
        );

        let wait_for_completed = async {
            loop {
                match events.recv().await {
                    Ok(DownloadEvent::Completed { task_id }) if task_id == id => return,
                    Ok(_) => continue,
                    Err(e) => panic!("event channel closed before Completed: {e}"),
                }
            }
        };
        tokio::time::timeout(tokio::time::Duration::from_secs(10), wait_for_completed)
            .await
            .expect("did not observe Completed within timeout");

        let content = std::fs::read(temp_dir.path().join("file.bin")).expect("final file exists");
        assert_eq!(content, full_data);

        let siblings: Vec<_> = std::fs::read_dir(temp_dir.path())
            .unwrap()
            .filter_map(|e| e.ok())
            .map(|e| e.file_name().to_string_lossy().to_string())
            .collect();
        assert_eq!(
            siblings,
            vec!["file.bin".to_string()],
            "a retry-eligible task must not create a [UnixTime]-suffixed sibling"
        );

        let requests = mock_server
            .received_requests()
            .await
            .expect("request recording enabled");
        let get_request = requests
            .iter()
            .find(|r| r.method == wiremock::http::Method::GET)
            .expect("GET request recorded");
        assert_eq!(
            get_request
                .headers
                .get("range")
                .and_then(|v| v.to_str().ok()),
            Some(format!("bytes={split_at}-").as_str())
        );
        assert_eq!(
            get_request
                .headers
                .get("if-range")
                .and_then(|v| v.to_str().ok()),
            Some("\"v1\"")
        );
    }

    /// Regression coverage for the loop's queue refresh: `download_task`
    /// resolves the unique-name-deduped filename on its own local clone and
    /// persists it via `queue.update`, but never hands that back to the
    /// loop. Without re-reading the task after a failed attempt, a retry
    /// would keep looking for the pre-dedupe name and, on finding an
    /// unrelated same-named file, treat retrying into a wrong resume offset
    /// and then (on the server ignoring the resulting Range) truncate and
    /// overwrite that unrelated file.
    #[tokio::test]
    async fn retry_uses_previous_attempts_resolved_filename() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let mock_server = MockServer::start().await;
        let full_data = b"complete file contents";

        Mock::given(method("HEAD"))
            .and(path("/file.bin"))
            .respond_with(
                ResponseTemplate::new(200)
                    .append_header("Content-Length", full_data.len().to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v1\""),
            )
            .mount(&mock_server)
            .await;

        // First attempt fails outright, before any bytes are written.
        Mock::given(method("GET"))
            .and(path("/file.bin"))
            .respond_with(ResponseTemplate::new(500))
            .up_to_n_times(1)
            .mount(&mock_server)
            .await;

        // The retry: a plain 200 (as if the server ignored any Range sent),
        // which is what would splice into / truncate whatever file the
        // request ends up naming.
        Mock::given(method("GET"))
            .and(path("/file.bin"))
            .respond_with(
                ResponseTemplate::new(200)
                    .set_body_bytes(full_data.to_vec())
                    .append_header("Content-Length", full_data.len().to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v1\""),
            )
            .mount(&mock_server)
            .await;

        let temp_dir = tempfile::tempdir().unwrap();
        // An unrelated file that happens to have the name this download
        // would get before the first attempt's unique-name dedupe renames
        // it out of the way.
        std::fs::write(
            temp_dir.path().join("file.bin"),
            b"unrelated existing content",
        )
        .unwrap();

        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 0));
        let mut task = DownloadTask::new(
            format!("{}/file.bin", mock_server.uri()),
            temp_dir.path().to_path_buf(),
        );
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let mut events = manager.subscribe();
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager
                .start_download(id, None, config)
                .await
                .expect("start must succeed"),
            StartOutcome::Started
        );

        let wait_for_completed = async {
            loop {
                match events.recv().await {
                    Ok(DownloadEvent::Completed { task_id }) if task_id == id => return,
                    Ok(_) => continue,
                    Err(e) => panic!("event channel closed before Completed: {e}"),
                }
            }
        };
        tokio::time::timeout(tokio::time::Duration::from_secs(10), wait_for_completed)
            .await
            .expect("did not observe Completed within timeout");

        let unrelated =
            std::fs::read(temp_dir.path().join("file.bin")).expect("unrelated file exists");
        assert_eq!(
            unrelated, b"unrelated existing content",
            "the retry must not touch the unrelated file its pre-dedupe name collided with"
        );

        let siblings: Vec<_> = std::fs::read_dir(temp_dir.path())
            .unwrap()
            .filter_map(|e| e.ok())
            .map(|e| e.file_name().to_string_lossy().to_string())
            .filter(|name| name != "file.bin")
            .collect();
        assert_eq!(
            siblings.len(),
            1,
            "expected exactly one deduped sibling holding the download, got {siblings:?}"
        );
        let content = std::fs::read(temp_dir.path().join(&siblings[0])).unwrap();
        assert_eq!(content, full_data);

        let requests = mock_server
            .received_requests()
            .await
            .expect("request recording enabled");
        let get_count = requests
            .iter()
            .filter(|r| r.method == wiremock::http::Method::GET)
            .count();
        assert_eq!(
            get_count, 2,
            "expected a failed first attempt and one retry"
        );
    }

    /// The other route into the same hazard: an earlier attempt fails before
    /// it ever resolves a filename for this task (e.g. `get_info` erroring
    /// on a DNS/timeout/connection failure, which happens before any
    /// `queue.update`). `retry_count` is already nonzero, but
    /// `filename_settled` never became true. A live connection failure
    /// isn't reproducible against wiremock (there is no matched-but-broken
    /// state to mount), so this presets the task fields a real attempt in
    /// that situation would have left behind -- the same kind of
    /// state-preset simulation already used for the mid-stream-failure
    /// tests above.
    #[tokio::test]
    async fn retry_without_settled_filename_does_not_adopt_unrelated_file() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let mock_server = MockServer::start().await;
        let full_data = b"complete file contents";

        Mock::given(method("HEAD"))
            .and(path("/file.bin"))
            .respond_with(
                ResponseTemplate::new(200)
                    .append_header("Content-Length", full_data.len().to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v1\""),
            )
            .mount(&mock_server)
            .await;

        Mock::given(method("GET"))
            .and(path("/file.bin"))
            .respond_with(
                ResponseTemplate::new(200)
                    .set_body_bytes(full_data.to_vec())
                    .append_header("Content-Length", full_data.len().to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v1\""),
            )
            .mount(&mock_server)
            .await;

        let temp_dir = tempfile::tempdir().unwrap();
        std::fs::write(
            temp_dir.path().join("file.bin"),
            b"unrelated existing content",
        )
        .unwrap();

        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 0));
        let mut task = DownloadTask::new(
            format!("{}/file.bin", mock_server.uri()),
            temp_dir.path().to_path_buf(),
        );
        task.folder_id = "folder1".to_string();
        // Left behind by an earlier attempt that failed before resolving a
        // filename: `retry_count` advanced, `filename_settled` did not.
        task.retry_count = 2;
        let id = task.id;
        manager.add_download(task).await;

        let mut events = manager.subscribe();
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager
                .start_download(id, None, config)
                .await
                .expect("start must succeed"),
            StartOutcome::Started
        );

        let wait_for_completed = async {
            loop {
                match events.recv().await {
                    Ok(DownloadEvent::Completed { task_id }) if task_id == id => return,
                    Ok(_) => continue,
                    Err(e) => panic!("event channel closed before Completed: {e}"),
                }
            }
        };
        tokio::time::timeout(tokio::time::Duration::from_secs(10), wait_for_completed)
            .await
            .expect("did not observe Completed within timeout");

        let unrelated =
            std::fs::read(temp_dir.path().join("file.bin")).expect("unrelated file exists");
        assert_eq!(
            unrelated, b"unrelated existing content",
            "a retry whose earlier attempt never settled a filename must not adopt the unrelated file as its partial"
        );

        let siblings: Vec<_> = std::fs::read_dir(temp_dir.path())
            .unwrap()
            .filter_map(|e| e.ok())
            .map(|e| e.file_name().to_string_lossy().to_string())
            .filter(|name| name != "file.bin")
            .collect();
        assert_eq!(
            siblings.len(),
            1,
            "expected exactly one deduped sibling holding the download, got {siblings:?}"
        );
        let content = std::fs::read(temp_dir.path().join(&siblings[0])).unwrap();
        assert_eq!(content, full_data);

        let requests = mock_server
            .received_requests()
            .await
            .expect("request recording enabled");
        let get_request = requests
            .iter()
            .find(|r| r.method == wiremock::http::Method::GET)
            .expect("GET request recorded");
        assert!(
            get_request.headers.get("range").is_none(),
            "an unsettled retry must not send a ranged resume against the unrelated file"
        );
    }

    #[tokio::test]
    async fn start_download_noop_while_handle_running() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let queue = manager.get_folder_queue("folder1").await.expect("queue");
        let mut paused_task = manager.get_by_id(id).await.expect("task exists");
        paused_task.status = DownloadStatus::Paused;
        queue.update(paused_task).await;

        // Simulate a task still in retry backoff: status is `Paused` but a
        // handle is still alive in `active_downloads`.
        let handle = tokio::spawn(std::future::pending::<()>());
        manager.insert_active_handle_for_test(id, handle).await;

        let mut events = manager.subscribe();
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        let result = manager.start_download(id, None, config).await;
        assert_eq!(result.unwrap(), StartOutcome::AlreadyRunning);
        assert!(
            events.try_recv().is_err(),
            "no Started event must be emitted"
        );

        let task = manager.get_by_id(id).await.expect("task exists");
        assert_eq!(task.status, DownloadStatus::Paused);

        manager.abort_active_handle_for_test(id).await;
    }

    #[tokio::test]
    async fn start_rejected_by_folder_limit_logs_once_on_task() {
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 5));
        assert!(manager.try_activate_folder("folder1").await);

        let mut task = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        task.folder_id = "folder2".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        for _ in 0..2 {
            assert!(
                manager
                    .start_download(id, None, config.clone())
                    .await
                    .is_err()
            );
        }

        let task = manager.get_by_id(id).await.expect("task still exists");
        assert_eq!(task.status, DownloadStatus::Pending);
        let limit_lines: Vec<_> = task
            .logs
            .iter()
            .filter(|e| e.message.starts_with(FOLDER_LIMIT_LOG_PREFIX))
            .collect();
        assert_eq!(
            limit_lines.len(),
            1,
            "repeated rejections must not repeat the line"
        );
        assert!(limit_lines[0].message.contains("(1/1)"));
    }

    /// A pause during retry backoff leaves the task `Paused`: no error hook is
    /// queued, no circuit failure is recorded, and nothing later turns the
    /// status into `Error`.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn pause_during_backoff_sends_no_error_hook_and_records_no_circuit_failure() {
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 60));
        let task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        let id = task.id;
        manager.add_download(task).await;

        let (script_tx, script_rx) = mpsc::channel::<ScriptRequest>();
        let responder = tokio::task::spawn_blocking(move || {
            if let Ok(ScriptRequest::BeforeRequest { ctx, response, .. }) = script_rx.recv() {
                let _ = response.send((ctx, Ok(())));
            }
            script_rx
        });
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager
                .start_download(id, Some(script_tx), config)
                .await
                .unwrap(),
            StartOutcome::Started
        );
        let script_rx = responder.await.unwrap();

        let deadline = tokio::time::Instant::now() + tokio::time::Duration::from_secs(10);
        while manager.run_state(id).await != RunState::RetryBackoff {
            assert!(
                tokio::time::Instant::now() < deadline,
                "download did not reach RetryBackoff within 10s"
            );
            tokio::time::sleep(tokio::time::Duration::from_millis(20)).await;
        }
        manager
            .pause_download(id)
            .await
            .expect("pause must succeed");

        // Give a late writer from the aborted download time to show itself.
        tokio::time::sleep(tokio::time::Duration::from_millis(300)).await;

        let task = manager.get_by_id(id).await.unwrap();
        assert_eq!(task.status, DownloadStatus::Paused);
        assert_eq!(manager.run_state(id).await, RunState::Idle);
        while let Ok(request) = script_rx.try_recv() {
            assert!(
                !matches!(request, ScriptRequest::Error { .. }),
                "pause must not queue the error hook"
            );
        }
        assert_eq!(
            manager.circuit_breaker().get_status("127.0.0.1"),
            (CircuitState::Closed, 0)
        );
    }

    /// Five consecutive failures open the circuit, and a start for that host
    /// is then refused without touching the task.
    #[tokio::test]
    async fn start_refused_while_circuit_open() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let task = DownloadTask::new("http://blocked.test/x".to_string(), "/tmp".into());
        let id = task.id;
        manager.add_download(task).await;
        for _ in 0..5 {
            manager.circuit_breaker().record_failure("blocked.test");
        }

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        let err = manager.start_download(id, None, config).await.unwrap_err();

        assert!(err.to_string().contains("Circuit breaker open"), "{err}");
        assert_eq!(
            manager.get_by_id(id).await.unwrap().status,
            DownloadStatus::Pending
        );
        assert!(!manager.is_running(id).await);
    }

    /// A breaker that is open and lets the next request through at once.
    fn instantly_recovering_breaker(domain: &str) -> CircuitBreaker {
        let breaker = CircuitBreaker::with_config(CircuitBreakerConfig {
            failure_threshold: 1,
            cooldown_duration: std::time::Duration::ZERO,
            ..CircuitBreakerConfig::default()
        });
        breaker.record_failure(domain);
        breaker
    }

    /// A start admitted as the half-open probe but refused by the active
    /// folder limit reaches no verdict, so the probe slot must be given back.
    #[tokio::test]
    async fn refused_start_releases_half_open_probe() {
        let env = TestEnv::new();
        let manager =
            test_manager(&env).with_circuit_breaker(instantly_recovering_breaker("probe.test"));
        assert!(manager.try_activate_folder("busy-folder").await);
        let mut task = DownloadTask::new("http://probe.test/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        let err = manager.start_download(id, None, config).await.unwrap_err();
        assert!(err.to_string().contains("cannot be activated"), "{err}");

        assert_eq!(
            manager.circuit_breaker().can_request("probe.test"),
            CircuitState::HalfOpen,
            "the probe slot stayed taken by the refused start"
        );
    }

    /// A probe download that is paused before it finishes reaches no verdict
    /// either.
    #[tokio::test]
    async fn paused_probe_download_releases_half_open_probe() {
        use wiremock::matchers::any;
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let server = MockServer::start().await;
        Mock::given(any())
            .respond_with(ResponseTemplate::new(200).set_delay(std::time::Duration::from_secs(30)))
            .mount(&server)
            .await;

        let env = TestEnv::new();
        let manager =
            test_manager(&env).with_circuit_breaker(instantly_recovering_breaker("127.0.0.1"));
        let task = DownloadTask::new(format!("{}/slow", server.uri()), "/tmp".into());
        let id = task.id;
        manager.add_download(task).await;

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager.start_download(id, None, config).await.unwrap(),
            StartOutcome::Started
        );
        manager
            .pause_download(id)
            .await
            .expect("pause must succeed");

        assert_eq!(
            manager.circuit_breaker().can_request("127.0.0.1"),
            CircuitState::HalfOpen,
            "the probe slot stayed taken by the paused download"
        );
    }

    /// A beforeRequest hook can rewrite the URL to another host. The verdict
    /// then lands on that host, and the probe taken for the original host
    /// must be given back instead of staying taken forever.
    #[tokio::test]
    async fn probe_is_released_when_hook_moves_download_to_another_domain() {
        let server = wiremock::MockServer::start().await;
        mount_user_filename_server(&server, "/download", None).await;
        let target_url = format!("{}/download", server.uri());

        let temp_dir = tempfile::tempdir().unwrap();
        let env = TestEnv::new();
        let manager =
            test_manager(&env).with_circuit_breaker(instantly_recovering_breaker("probe.test"));
        let task = DownloadTask::new(
            "http://probe.test/x".to_string(),
            temp_dir.path().to_path_buf(),
        );
        let id = task.id;
        manager.add_download(task).await;

        let (script_tx, script_rx) = mpsc::channel::<ScriptRequest>();
        // Answers every request that expects a reply; ends when the download's
        // senders are all dropped.
        std::thread::spawn(move || {
            while let Ok(request) = script_rx.recv() {
                match request {
                    ScriptRequest::BeforeRequest {
                        mut ctx, response, ..
                    } => {
                        ctx.url = target_url.clone();
                        let _ = response.send((ctx, Ok(())));
                    }
                    ScriptRequest::HeadersReceived { response, .. } => {
                        let _ = response.send(Ok(()));
                    }
                    ScriptRequest::Completed { ctx, response, .. } => {
                        let _ = response.send((ctx, Ok(())));
                    }
                    _ => {}
                }
            }
        });

        let mut events = manager.subscribe();
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager
                .start_download(id, Some(script_tx), config)
                .await
                .unwrap(),
            StartOutcome::Started
        );
        let wait_for_completed = async {
            loop {
                match events.recv().await {
                    Ok(DownloadEvent::Completed { task_id }) if task_id == id => return,
                    Ok(_) => continue,
                    Err(e) => panic!("event channel closed before Completed: {e}"),
                }
            }
        };
        tokio::time::timeout(tokio::time::Duration::from_secs(10), wait_for_completed)
            .await
            .expect("did not observe Completed within timeout");

        assert_eq!(
            manager.circuit_breaker().can_request("probe.test"),
            CircuitState::HalfOpen,
            "the probe slot of the original domain stayed taken"
        );
    }

    /// A task in retry backoff (`Paused` with a live handle) must not be
    /// double-counted by `resume_all`: `start_download` reports it as
    /// `AlreadyRunning`, not `Started`.
    #[tokio::test]
    async fn resume_all_does_not_count_running_task() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        task.status = DownloadStatus::Paused;
        let id = task.id;
        manager.add_download(task).await;

        let handle = tokio::spawn(std::future::pending::<()>());
        manager.insert_active_handle_for_test(id, handle).await;

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        let resumed = manager.resume_all(None, config).await;
        assert_eq!(
            resumed, 0,
            "a task with a live handle must not be counted as resumed"
        );

        manager.abort_active_handle_for_test(id).await;
    }

    /// With one folder slot, a listener reacting to `Completed` (the daemon's
    /// auto-start sweep) must already be able to activate another folder.
    #[tokio::test]
    async fn completed_is_emitted_after_the_folder_slot_is_released() {
        let mock_server = wiremock::MockServer::start().await;
        mount_user_filename_server(&mock_server, "/file.bin", None).await;
        let temp_dir = tempfile::tempdir().unwrap();

        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(1, 1, 1, 1, 0));
        let mut task = DownloadTask::new(
            format!("{}/file.bin", mock_server.uri()),
            temp_dir.path().to_path_buf(),
        );
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let mut events = manager.subscribe();
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager.start_download(id, None, config).await.unwrap(),
            StartOutcome::Started
        );

        let wait_for_completed = async {
            loop {
                match events.recv().await {
                    Ok(DownloadEvent::Completed { task_id }) if task_id == id => return,
                    Ok(_) => continue,
                    Err(e) => panic!("event channel closed before Completed: {e}"),
                }
            }
        };
        tokio::time::timeout(tokio::time::Duration::from_secs(10), wait_for_completed)
            .await
            .expect("did not observe Completed within timeout");

        assert!(manager.try_activate_folder("folder2").await);
    }
}
