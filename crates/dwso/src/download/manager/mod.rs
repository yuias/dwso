mod attempt;
mod claims;
mod edit;
mod start;

use super::circuit_breaker::CircuitBreaker;
use super::folder_queue::FolderQueue;
use super::history::DownloadHistory;
use super::http_client::{HttpClient, HttpOptions};
use super::store;
use super::task::{DownloadStatus, DownloadTask};
use crate::app::config::{Config, DEFAULT_CLAIM_WAIT_MS};
use crate::file::naming::sanitize_filename;
use crate::paths::ConfigDir;
use anyhow::{Context, Result};
use claims::{ActiveEntry, ClaimSet};
use std::collections::{BTreeMap, HashMap, HashSet};
#[cfg(test)]
use std::future::Future;
#[cfg(test)]
use std::pin::Pin;
use std::sync::atomic::AtomicU64;
use std::sync::{Arc, Mutex};
use tokio::sync::{RwLock, Semaphore, broadcast};
use uuid::Uuid;

/// Lifecycle events broadcast by the [`DownloadManager`].
///
/// Consumers (the TUI, the host's wait logic) can `subscribe()` to react to state changes without
/// polling `get_all_downloads()`. Polling still works and remains the source of
/// truth; this stream is an optional, lossy notification layer. A lagging
/// receiver observes `RecvError::Lagged` and should re-sync via a full poll.
#[derive(Debug, Clone)]
pub enum DownloadEvent {
    /// A task was enqueued.
    Added { task_id: Uuid, folder_id: String },
    /// A task entered the `Downloading` state (fresh start or resume).
    Started { task_id: Uuid },
    /// Progress tick. Coalesced and throttled — only the latest per task is meaningful.
    Progress {
        task_id: Uuid,
        downloaded: u64,
        total: Option<u64>,
        speed: f64, // bytes per second
    },
    /// A task finished successfully.
    Completed { task_id: Uuid },
    /// A task failed after exhausting its retries.
    Failed { task_id: Uuid, error: String },
    /// A task was paused (manually or as the result of a stop request).
    Paused { task_id: Uuid },
    /// A task was removed from its queue.
    Removed { task_id: Uuid },
}

/// Capacity of the lifecycle event broadcast buffer. Sized generously so a
/// briefly-stalled subscriber doesn't immediately lag; progress events are the
/// only high-frequency variant and are throttled at the source.
const EVENT_CHANNEL_CAPACITY: usize = 256;

/// Per-folder task counts for O(1) folder status checks.
pub use super::folder_queue::FolderTaskCounts;

/// Failure modes for [`DownloadManager::edit_task_headers`].
#[derive(Debug, thiserror::Error)]
pub enum EditHeadersError {
    #[error("Download not found")]
    NotFound,
    /// `&'static str` is the reason folded into the message ("starting" or
    /// "downloading"); both map to exit 3 ("pause the download first") at
    /// the CLI layer.
    #[error("download {0} is {1}; pause the download first")]
    Busy(Uuid, &'static str),
}

/// Failure modes for [`DownloadManager::change_save_path`].
#[derive(Debug, thiserror::Error)]
pub enum ChangeSavePathError {
    #[error("Download not found")]
    NotFound,
    /// Same rule `edit_task_headers` uses: a live handle (including retry
    /// backoff, where the persisted status is `Paused`) or another operation
    /// holds the start claim.
    #[error("download {0} is busy; pause the download first")]
    Busy(Uuid),
    /// The task exists and is idle, but its persisted status (e.g. Completed,
    /// Cancelled) doesn't allow a path change.
    #[error("cannot change path of an active or completed download")]
    InvalidStatus,
}

/// Failure modes for [`DownloadManager::set_user_filename`].
#[derive(Debug, thiserror::Error, PartialEq, Eq)]
pub enum SetFilenameError {
    #[error("Download not found")]
    NotFound,
    /// Another operation holds the start claim or a live handle exists.
    #[error("download {0} is busy; pause the download first")]
    Busy(Uuid),
    /// The download has already started, so a name may be on disk.
    #[error("the file name cannot be changed once the download has started")]
    AlreadyStarted,
    /// Empty, or not a bare file name (`sanitize_filename` would change it).
    #[error("invalid file name")]
    InvalidName,
}

/// Point-in-time view of a task's live work in this process.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RunState {
    /// No claim and no live handle.
    Idle,
    /// Some operation (start, pause, remove, move, header edit, save-path edit) holds the claim.
    Claimed,
    /// Live handle, not in backoff (downloading or waiting for a permit).
    Active,
    /// Live handle sleeping between retry attempts; persisted status is Paused.
    RetryBackoff,
}

/// Result of a `start_download` call that did not fail.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[must_use]
pub enum StartOutcome {
    /// This call spawned a new download.
    Started,
    /// Nothing done: a live handle exists (including retry backoff) or the
    /// status is already Downloading.
    AlreadyRunning,
    /// Nothing done: another operation holds the task's claim (a concurrent
    /// start, or a pause/remove/move/header edit/save-path edit).
    Busy,
}

impl StartOutcome {
    pub fn is_started(self) -> bool {
        matches!(self, StartOutcome::Started)
    }
}

/// Returned when a pause/remove/move could not take the task's claim within
/// the wait budget. Nothing was changed.
#[derive(Debug, thiserror::Error)]
#[error("download {0} is busy (being started or modified); retry in a moment")]
pub struct TaskBusy(pub Uuid);

/// Limits, retry policy, and timeouts a [`DownloadManager`] is built with.
#[derive(Debug, Clone)]
pub struct ManagerSettings {
    /// Application-wide concurrent downloads.
    pub max_concurrent: usize,
    /// Concurrent downloads within one folder.
    pub max_concurrent_per_folder: usize,
    /// Folders that may download at the same time.
    pub parallel_folder_count: usize,
    pub max_retries: u32,
    /// Base retry delay; the delay doubles with every failed attempt.
    pub retry_delay_secs: u64,
    /// How long pause/remove/move wait for another operation's claim (normally
    /// a start waiting on its beforeRequest script) before giving up.
    pub claim_wait: std::time::Duration,
    pub http: HttpOptions,
}

impl Default for ManagerSettings {
    fn default() -> Self {
        Self {
            max_concurrent: 3,
            max_concurrent_per_folder: 3,
            parallel_folder_count: 1,
            max_retries: 3,
            retry_delay_secs: 5,
            claim_wait: std::time::Duration::from_millis(DEFAULT_CLAIM_WAIT_MS),
            http: HttpOptions::default(),
        }
    }
}

impl ManagerSettings {
    /// Reads the limits from `[download]` and the timeouts from `[network]`.
    /// A `claim_wait_ms` of 0 means the default.
    pub fn from_config(config: &Config) -> Self {
        let download = &config.download;
        let max_concurrent = download.max_concurrent as usize;
        let claim_wait_ms = match download.claim_wait_ms {
            0 => DEFAULT_CLAIM_WAIT_MS,
            ms => ms,
        };
        Self {
            max_concurrent,
            max_concurrent_per_folder: download
                .max_concurrent_per_folder
                .map_or(max_concurrent, |n| n as usize),
            parallel_folder_count: download.parallel_folder_count.map_or(1, |n| n as usize),
            max_retries: download.retry_count,
            retry_delay_secs: download.retry_delay_secs,
            claim_wait: std::time::Duration::from_millis(claim_wait_ms),
            http: HttpOptions::from_network(&config.network),
        }
    }
}

#[cfg(test)]
type MoveHook = Pin<Box<dyn Future<Output = ()> + Send>>;

#[derive(Clone)]
pub struct DownloadManager {
    /// Per-folder download queues, ordered by folder id so `queue.json` lists
    /// the tasks in the same order on every save.
    folder_queues: Arc<RwLock<BTreeMap<String, FolderQueue>>>,

    config_dir: ConfigDir,
    /// Serializes snapshot-and-save of the queue, so a save that took its
    /// snapshot earlier can never land after a later one. Shared with the host
    /// (`AppState::save_lock`).
    save_lock: Arc<tokio::sync::Mutex<()>>,

    http_client: Arc<HttpClient>,
    active_downloads: Arc<RwLock<HashMap<Uuid, ActiveEntry>>>,
    /// Source of `ActiveEntry::generation`. See `release_active_entry`.
    next_generation: Arc<AtomicU64>,

    // Application-wide concurrent download limit
    max_concurrent: Arc<RwLock<usize>>,
    global_semaphore: Arc<Semaphore>,

    // Per-folder concurrent download limits
    max_concurrent_per_folder: usize, // Maximum downloads per folder
    parallel_folder_count: usize,     // Maximum folders active simultaneously
    active_folders: Arc<RwLock<HashSet<String>>>,

    // Retry settings
    max_retries: u32,
    retry_delay_secs: u64,

    // Download history (completed, failed, deleted); in memory only
    history: Arc<RwLock<DownloadHistory>>,

    // Circuit breaker for failing domains
    circuit_breaker: Arc<CircuitBreaker>,

    // Optional push channel for lifecycle events (see `DownloadEvent`).
    event_tx: broadcast::Sender<DownloadEvent>,

    /// Ids with a `start_download` call currently in flight. See `StartClaim`.
    start_claims: Arc<ClaimSet>,
    /// How long `pause_download`/`remove_download`/`change_folder` wait for
    /// another operation's claim before giving up as `TaskBusy`. Overridden
    /// at startup from `download.claim_wait_ms` (see `ManagerSettings`).
    claim_wait_budget: std::time::Duration,
    /// Test-only injection point in `change_folder`, run once (if set) right
    /// after the pause step and before the queue-removal lookup. Lets a test
    /// construct the "paused, then missing from every queue" race that the
    /// public API cannot produce on its own -- see
    /// `change_folder_reports_ok_when_task_vanishes_after_pause`.
    #[cfg(test)]
    move_hook: Arc<Mutex<Option<MoveHook>>>,
}

impl DownloadManager {
    /// Creates a manager that saves the queue and the completion log under
    /// `config_dir`. `save_lock` is the host's save lock; every queue save,
    /// including the one after a completion, takes it.
    ///
    /// # Constraints
    ///
    /// `max_concurrent_per_folder * parallel_folder_count` must not exceed
    /// `max_concurrent`; when it does, the per-folder limit is lowered to fit.
    /// Limits below 1 are raised to 1: a zero limit would create a
    /// `Semaphore::new(0)` whose `acquire()` never resolves, permanently
    /// wedging every spawned download task.
    pub fn new(
        config_dir: ConfigDir,
        save_lock: Arc<tokio::sync::Mutex<()>>,
        settings: ManagerSettings,
    ) -> Result<Self> {
        let max_concurrent = settings.max_concurrent.max(1);
        let max_concurrent_per_folder = settings.max_concurrent_per_folder.max(1);
        let parallel_folder_count = settings.parallel_folder_count.max(1);

        // Validate and adjust constraint: (folder_limit * active_folder_limit) <= global_limit
        let (adjusted_folder_limit, adjusted_active_limit) = if max_concurrent_per_folder
            * parallel_folder_count
            > max_concurrent
        {
            tracing::warn!(
                "Constraint violation: (per_folder: {} * active_folders: {}) = {} > global: {}. Adjusting values.",
                max_concurrent_per_folder,
                parallel_folder_count,
                max_concurrent_per_folder * parallel_folder_count,
                max_concurrent
            );
            // Prioritize parallel_folder_count, adjust max_concurrent_per_folder to fit
            let adjusted_folder_limit = max_concurrent / parallel_folder_count.max(1);
            tracing::info!(
                "Adjusted: per_folder_limit={} (was {}), active_folders={} to satisfy constraint",
                adjusted_folder_limit,
                max_concurrent_per_folder,
                parallel_folder_count
            );
            (adjusted_folder_limit, parallel_folder_count)
        } else {
            (max_concurrent_per_folder, parallel_folder_count)
        };

        Ok(Self {
            folder_queues: Arc::new(RwLock::new(BTreeMap::new())),
            config_dir,
            save_lock,
            http_client: Arc::new(HttpClient::new(&settings.http)?),
            active_downloads: Arc::new(RwLock::new(HashMap::new())),
            next_generation: Arc::new(AtomicU64::new(0)),
            max_concurrent: Arc::new(RwLock::new(max_concurrent)),
            global_semaphore: Arc::new(Semaphore::new(max_concurrent)),
            max_concurrent_per_folder: adjusted_folder_limit,
            parallel_folder_count: adjusted_active_limit,
            active_folders: Arc::new(RwLock::new(HashSet::new())),
            max_retries: settings.max_retries,
            retry_delay_secs: settings.retry_delay_secs,
            history: Arc::new(RwLock::new(DownloadHistory::new())),
            circuit_breaker: Arc::new(CircuitBreaker::new()),
            event_tx: broadcast::channel(EVENT_CHANNEL_CAPACITY).0,
            start_claims: Arc::new(ClaimSet {
                ids: Mutex::new(HashSet::new()),
                released: tokio::sync::Notify::new(),
            }),
            claim_wait_budget: settings.claim_wait,
            #[cfg(test)]
            move_hook: Arc::new(Mutex::new(None)),
        })
    }

    /// Replaces the circuit breaker, so a test can drive its clock. Call before
    /// the manager is cloned.
    #[cfg(test)]
    pub(crate) fn with_circuit_breaker(mut self, breaker: CircuitBreaker) -> Self {
        self.circuit_breaker = Arc::new(breaker);
        self
    }

    // ========== Event Stream ==========

    /// Subscribe to the lifecycle event stream (see [`DownloadEvent`]).
    ///
    /// Each subscriber gets its own receiver. Events are best-effort: if a
    /// receiver falls behind by more than the channel capacity it will observe
    /// `RecvError::Lagged(n)` and should re-sync via `get_all_downloads()`.
    pub fn subscribe(&self) -> broadcast::Receiver<DownloadEvent> {
        self.event_tx.subscribe()
    }

    /// Broadcast a lifecycle event. Send errors (no active subscribers) are
    /// expected and intentionally ignored — the event stream is optional.
    fn emit(&self, event: DownloadEvent) {
        let _ = self.event_tx.send(event);
    }

    // ========== Folder Queue Management ==========

    /// Get or create a folder queue
    async fn get_or_create_folder_queue(&self, folder_id: &str) -> FolderQueue {
        let mut queues = self.folder_queues.write().await;
        queues
            .entry(folder_id.to_string())
            .or_insert_with(|| FolderQueue::new(folder_id, self.max_concurrent_per_folder))
            .clone()
    }

    /// Get folder queue if it exists
    async fn get_folder_queue(&self, folder_id: &str) -> Option<FolderQueue> {
        let queues = self.folder_queues.read().await;
        queues.get(folder_id).cloned()
    }

    /// Check if a folder has active tasks (O(1) operation)
    async fn folder_has_active_tasks(&self, folder_id: &str) -> bool {
        if let Some(queue) = self.get_folder_queue(folder_id).await {
            queue.has_active_tasks().await
        } else {
            false
        }
    }

    // ========== Download Operations ==========

    pub async fn add_download(&self, mut task: DownloadTask) {
        // Sanitize filename
        task.filename = sanitize_filename(&task.filename);
        let task_id = task.id;
        let folder_id = task.folder_id.clone();
        let queue = self.get_or_create_folder_queue(&folder_id).await;
        queue.add(task).await;
        self.emit(DownloadEvent::Added { task_id, folder_id });
    }

    /// Add a download, checking for duplicate URLs in the folder queue.
    /// Returns `true` if the task was added, `false` if a duplicate URL was found.
    pub async fn add_download_if_unique(&self, mut task: DownloadTask) -> bool {
        task.filename = sanitize_filename(&task.filename);
        let folder_id = task.folder_id.clone();
        let queue = self.get_or_create_folder_queue(&folder_id).await;

        if queue.contains_url(&task.url).await {
            tracing::warn!(
                "Duplicate URL rejected in folder '{}': {}",
                folder_id,
                task.url
            );
            return false;
        }

        let task_id = task.id;
        queue.add(task).await;
        self.emit(DownloadEvent::Added { task_id, folder_id });
        true
    }

    /// Get all downloads from all folder queues
    pub async fn get_all_downloads(&self) -> Vec<DownloadTask> {
        let queues = self.folder_queues.read().await;
        let mut all_tasks = Vec::new();
        for queue in queues.values() {
            all_tasks.extend(queue.get_all().await);
        }
        all_tasks
    }

    /// Get all downloads for a specific folder
    pub async fn get_folder_downloads(&self, folder_id: &str) -> Vec<DownloadTask> {
        if let Some(queue) = self.get_folder_queue(folder_id).await {
            queue.get_all().await
        } else {
            Vec::new()
        }
    }

    /// Get count of paused downloads
    pub async fn get_paused_count(&self) -> usize {
        let downloads = self.get_all_downloads().await;
        downloads
            .iter()
            .filter(|t| t.status == DownloadStatus::Paused)
            .count()
    }

    /// Get count of active (downloading) downloads
    pub async fn get_downloading_count(&self) -> usize {
        let downloads = self.get_all_downloads().await;
        downloads
            .iter()
            .filter(|t| t.status == DownloadStatus::Downloading)
            .count()
    }

    // ========== Circuit Breaker ==========

    /// Get the circuit breaker for accessing domain status
    pub fn circuit_breaker(&self) -> &CircuitBreaker {
        &self.circuit_breaker
    }

    /// Reset circuit breaker for a specific domain
    pub fn reset_circuit(&self, domain: &str) {
        self.circuit_breaker.reset(domain);
    }

    /// Reset all circuit breakers
    pub fn reset_all_circuits(&self) {
        self.circuit_breaker.clear_all();
    }

    /// Get list of domains with open circuits
    pub fn get_blocked_domains(&self) -> Vec<String> {
        self.circuit_breaker.get_open_circuits()
    }

    /// Try to activate a folder if active folder limit allows
    ///
    /// Returns true if folder was activated or already active
    async fn try_activate_folder(&self, folder_id: &str) -> bool {
        let mut active = self.active_folders.write().await;

        // Already active
        if active.contains(folder_id) {
            return true;
        }

        // Check if we can activate more folders
        if active.len() < self.parallel_folder_count {
            active.insert(folder_id.to_string());
            tracing::trace!(
                "Activated folder '{}' ({}/{} active folders)",
                folder_id,
                active.len(),
                self.parallel_folder_count
            );
            true
        } else {
            tracing::debug!(
                "Cannot activate folder '{}': {} folders already active (max active folders: {})",
                folder_id,
                active.len(),
                self.parallel_folder_count
            );
            false
        }
    }

    /// Release bookkeeping for a task that was scheduled but failed to acquire a
    /// concurrency permit. This is a defensive path: the semaphores are never
    /// closed in normal operation, so this should be unreachable.
    async fn abort_unstarted(&self, queue: &FolderQueue, mut task: DownloadTask, folder_id: &str) {
        task.status = DownloadStatus::Error;
        task.error_message = Some("Internal error: concurrency semaphore closed".to_string());
        queue.update(task).await; // Downloading -> Error releases the downloading count
        self.deactivate_folder_if_empty(folder_id).await;
    }

    /// Deactivate folder if it has no pending or active downloads (O(1) operation)
    async fn deactivate_folder_if_empty(&self, folder_id: &str) {
        // Use O(1) counter check instead of O(n) queue iteration
        if !self.folder_has_active_tasks(folder_id).await {
            let mut active = self.active_folders.write().await;
            if active.remove(folder_id) {
                tracing::trace!(
                    "Deactivated folder '{}' ({}/{} active folders)",
                    folder_id,
                    active.len(),
                    self.parallel_folder_count
                );
            }
        }
    }

    /// Adjust the application-wide concurrency limit at runtime by growing or
    /// shrinking the global semaphore's permit pool. Clamped to a minimum of 1
    /// (a zero limit would deadlock every acquirer). Shrinking only removes
    /// currently-available permits; permits held by in-flight downloads take
    /// effect as they complete.
    pub async fn set_max_concurrent(&self, max: usize) {
        let max = max.max(1);
        let mut current = self.max_concurrent.write().await;
        match max.cmp(&current) {
            std::cmp::Ordering::Greater => self.global_semaphore.add_permits(max - *current),
            std::cmp::Ordering::Less => {
                self.global_semaphore.forget_permits(*current - max);
            }
            std::cmp::Ordering::Equal => {}
        }
        *current = max;
    }

    /// Current application-wide concurrency limit (see `set_max_concurrent`).
    pub async fn get_max_concurrent(&self) -> usize {
        *self.max_concurrent.read().await
    }

    /// Writes every queued task to `queue.json`. Waits for the save lock, so a
    /// caller must not hold it (`AppState::save_lock`) while calling this.
    pub async fn save_to_store(&self) -> Result<()> {
        let guard = self.save_lock.clone().lock_owned().await;
        let tasks = self.get_all_downloads().await;
        let dir = self.config_dir.clone();
        // The guard moves into the blocking task: if this future is dropped
        // mid-save, the lock is still held until the write has finished, so an
        // older snapshot can never land after a newer one.
        tokio::task::spawn_blocking(move || {
            let _guard = guard;
            store::save(&dir, &tasks)
        })
        .await
        .context("queue save task failed")?
    }

    /// Adds the tasks of `queue.json` to their folder queues. Call once at
    /// startup; the caller then runs [`Self::recover_interrupted`]. When the
    /// file cannot be loaded the error is returned and the store refuses to
    /// overwrite it afterwards.
    pub async fn load_from_store(&self) -> Result<()> {
        let dir = self.config_dir.clone();
        let tasks = tokio::task::spawn_blocking(move || store::load(&dir))
            .await
            .context("queue load task failed")??;
        for task in tasks {
            let queue = self.get_or_create_folder_queue(&task.folder_id).await;
            queue.add(task).await;
        }
        Ok(())
    }

    /// Marks every persisted `Downloading` task as `Paused`. Called once at
    /// process start, before any download handle can exist, so a persisted
    /// `Downloading` status can only mean the previous process was
    /// interrupted (crash or unclean shutdown).
    pub async fn recover_interrupted(&self) -> Vec<Uuid> {
        let queues: Vec<FolderQueue> = {
            let guard = self.folder_queues.read().await;
            guard.values().cloned().collect()
        };

        let mut recovered = Vec::new();
        for queue in queues {
            for mut task in queue.get_all().await {
                if task.status == DownloadStatus::Downloading {
                    recovered.push(task.id);
                    task.status = DownloadStatus::Paused;
                    queue.update(task).await;
                }
            }
        }
        recovered
    }

    /// Get download by ID (searches all folder queues)
    pub async fn get_by_id(&self, id: Uuid) -> Option<DownloadTask> {
        let queues = self.folder_queues.read().await;
        for queue in queues.values() {
            if let Some(task) = queue.get_by_id(id).await {
                return Some(task);
            }
        }
        None
    }

    // ============================================================
    // History Management Methods
    // ============================================================

    /// Add a task to history (for completed/failed/deleted items)
    pub async fn add_to_history(&self, task: DownloadTask) {
        self.history.write().await.add(task);
    }

    /// Remove a task from history by ID
    pub async fn remove_from_history(&self, id: Uuid) -> Option<DownloadTask> {
        self.history.write().await.remove(id)
    }

    /// Get all history items
    pub async fn get_history(&self) -> Vec<DownloadTask> {
        self.history.read().await.all().to_vec()
    }

    /// Number of successful downloads this session
    pub async fn completed_count(&self) -> usize {
        self.history.read().await.completed_count()
    }

    /// Get a task from history by ID
    pub async fn get_history_item(&self, id: Uuid) -> Option<DownloadTask> {
        self.history.read().await.get(id).cloned()
    }

    /// Clear all history items
    pub async fn clear_history(&self) {
        self.history.write().await.clear();
    }

    /// Get the number of history items
    pub async fn history_len(&self) -> usize {
        self.history.read().await.len()
    }

    /// Move a task from history back to the download queue
    /// Resets the task status to Pending for re-download
    pub async fn move_from_history_to_queue(
        &self,
        id: Uuid,
        new_folder_id: Option<String>,
    ) -> Result<()> {
        let mut task = self
            .history
            .write()
            .await
            .remove(id)
            .ok_or_else(|| anyhow::anyhow!("History item not found"))?;

        // Reset task for re-download
        task.status = DownloadStatus::Pending;
        task.downloaded = 0;
        task.error_message = None;
        task.logs.clear();
        task.retry_count = 0;
        task.filename_settled = false;
        task.started_at = None;
        task.completed_at = None;

        // Update folder if specified
        if let Some(folder_id) = new_folder_id {
            task.folder_id = folder_id;
        }

        // Add to the appropriate folder queue
        let folder_id = task.folder_id.clone();
        let queue = self.get_or_create_folder_queue(&folder_id).await;
        queue.add(task).await;
        Ok(())
    }

    /// Get folder queue counts for display
    pub async fn get_folder_counts(&self, folder_id: &str) -> FolderTaskCounts {
        if let Some(queue) = self.get_folder_queue(folder_id).await {
            queue.get_counts().await
        } else {
            FolderTaskCounts::default()
        }
    }
}

/// Fixtures shared by the unit tests of the engine modules.
#[cfg(test)]
pub(crate) mod test_support {
    use super::*;
    use crate::app::state::AppState;
    use crate::paths::{Lookup, resolve};
    use tempfile::TempDir;

    /// A temporary config directory that is removed on drop.
    pub(crate) struct TestEnv {
        _tmp: TempDir,
        pub(crate) dir: ConfigDir,
    }

    impl TestEnv {
        pub(crate) fn new() -> Self {
            let tmp = TempDir::new().unwrap();
            let dir = resolve(&Lookup {
                cli_override: Some(tmp.path()),
                ..Lookup::default()
            })
            .unwrap();
            Self { _tmp: tmp, dir }
        }

        pub(crate) fn app_state(&self, config: Config) -> AppState {
            AppState::new(config, self.dir.clone())
        }
    }

    /// Settings with the given limits, retry count and base retry delay.
    pub(crate) fn limits(
        max_concurrent: usize,
        per_folder: usize,
        parallel_folders: usize,
        max_retries: u32,
        retry_delay_secs: u64,
    ) -> ManagerSettings {
        ManagerSettings {
            max_concurrent,
            max_concurrent_per_folder: per_folder,
            parallel_folder_count: parallel_folders,
            max_retries,
            retry_delay_secs,
            ..ManagerSettings::default()
        }
    }

    pub(crate) fn test_manager(env: &TestEnv) -> DownloadManager {
        test_manager_with(env, ManagerSettings::default())
    }

    pub(crate) fn test_manager_with(env: &TestEnv, settings: ManagerSettings) -> DownloadManager {
        DownloadManager::new(
            env.dir.clone(),
            Arc::new(tokio::sync::Mutex::new(())),
            settings,
        )
        .unwrap()
    }

    pub(crate) const USER_FILENAME_BODY: &[u8] = b"complete file contents";

    /// Mounts a HEAD + GET pair for `request_path`; the HEAD optionally
    /// carries a Content-Disposition header.
    pub(crate) async fn mount_user_filename_server(
        server: &wiremock::MockServer,
        request_path: &str,
        content_disposition: Option<&str>,
    ) {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, ResponseTemplate};

        let mut head = ResponseTemplate::new(200)
            .append_header("Content-Length", USER_FILENAME_BODY.len().to_string())
            .append_header("Accept-Ranges", "bytes")
            .append_header("ETag", "\"v1\"");
        if let Some(value) = content_disposition {
            head = head.append_header("Content-Disposition", value);
        }
        Mock::given(method("HEAD"))
            .and(path(request_path))
            .respond_with(head)
            .mount(server)
            .await;
        Mock::given(method("GET"))
            .and(path(request_path))
            .respond_with(
                ResponseTemplate::new(200)
                    .set_body_bytes(USER_FILENAME_BODY.to_vec())
                    .append_header("Content-Length", USER_FILENAME_BODY.len().to_string())
                    .append_header("Accept-Ranges", "bytes")
                    .append_header("ETag", "\"v1\""),
            )
            .mount(server)
            .await;
    }

    /// Starts `id` and waits for its `Completed` event.
    pub(crate) async fn start_and_wait_completed(manager: &DownloadManager, id: Uuid) {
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
    }

    pub(crate) fn file_names_in(dir: &std::path::Path) -> Vec<String> {
        let mut names: Vec<String> = std::fs::read_dir(dir)
            .unwrap()
            .filter_map(|e| e.ok())
            .map(|e| e.file_name().to_string_lossy().to_string())
            .collect();
        names.sort();
        names
    }
}

#[cfg(test)]
mod tests {
    use super::test_support::{TestEnv, test_manager};
    use super::*;

    #[tokio::test]
    async fn recover_interrupted_marks_downloading_as_paused() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let mut task = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        task.status = DownloadStatus::Downloading;
        let id = task.id;
        manager.add_download(task).await;

        let recovered = manager.recover_interrupted().await;
        assert_eq!(recovered, vec![id]);

        let task = manager.get_by_id(id).await.expect("task still exists");
        assert_eq!(task.status, DownloadStatus::Paused);

        let counts = manager
            .get_folder_queue("folder1")
            .await
            .expect("queue")
            .get_counts()
            .await;
        assert_eq!(counts.downloading, 0);
        let paused = manager
            .get_all_downloads()
            .await
            .into_iter()
            .filter(|t| t.status == DownloadStatus::Paused)
            .count();
        assert_eq!(paused, 1);
    }

    /// A queue written by `save_to_store` is read back by `load_from_store`,
    /// and a persisted `Downloading` task becomes `Paused` on recovery.
    #[tokio::test]
    async fn store_round_trip_restores_tasks_and_recovers_interrupted() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut task = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        task.status = DownloadStatus::Downloading;
        let id = task.id;
        manager.add_download(task).await;
        manager.save_to_store().await.unwrap();

        let restarted = test_manager(&env);
        restarted.load_from_store().await.unwrap();
        assert_eq!(restarted.recover_interrupted().await, vec![id]);
        assert_eq!(
            restarted.get_by_id(id).await.unwrap().status,
            DownloadStatus::Paused
        );
    }

    #[tokio::test]
    async fn set_max_concurrent_zero_is_clamped() {
        // A zero limit would create a semaphore nobody can acquire from.
        let env = TestEnv::new();
        let manager = test_manager(&env);

        manager.set_max_concurrent(0).await;

        assert_eq!(manager.get_max_concurrent().await, 1);
    }

    #[tokio::test]
    async fn set_max_concurrent_large_value() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        manager.set_max_concurrent(100).await;

        assert_eq!(manager.get_max_concurrent().await, 100);
        assert_eq!(manager.global_semaphore.available_permits(), 100);
    }

    #[test]
    fn manager_settings_from_config_maps_limits_and_timeouts() {
        let mut config = Config::default();
        config.download.max_concurrent = 7;
        config.download.max_concurrent_per_folder = None;
        config.download.parallel_folder_count = None;
        config.download.retry_count = 4;
        config.download.retry_delay_secs = 9;
        config.download.claim_wait_ms = 0;
        config.network.connect_timeout_secs = 0;
        config.network.request_timeout_secs = 12;

        let settings = ManagerSettings::from_config(&config);
        assert_eq!(settings.max_concurrent, 7);
        assert_eq!(settings.max_concurrent_per_folder, 7);
        assert_eq!(settings.parallel_folder_count, 1);
        assert_eq!(settings.max_retries, 4);
        assert_eq!(settings.retry_delay_secs, 9);
        assert_eq!(settings.claim_wait, std::time::Duration::from_millis(2000));
        assert_eq!(settings.http.connect_timeout, None);
        assert_eq!(
            settings.http.request_timeout,
            Some(std::time::Duration::from_secs(12))
        );

        config.download.max_concurrent_per_folder = Some(2);
        config.download.parallel_folder_count = Some(3);
        config.download.claim_wait_ms = 150;
        let settings = ManagerSettings::from_config(&config);
        assert_eq!(settings.max_concurrent_per_folder, 2);
        assert_eq!(settings.parallel_folder_count, 3);
        assert_eq!(settings.claim_wait, std::time::Duration::from_millis(150));
    }
}
