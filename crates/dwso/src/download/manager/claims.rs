use super::{DownloadManager, RunState, TaskBusy};
use crate::download::task::{DownloadStatus, DownloadTask};
use std::collections::HashSet;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use tokio::task::JoinHandle;
use uuid::Uuid;

/// One running (or finished but not yet released) download.
pub(super) struct ActiveEntry {
    pub(super) handle: JoinHandle<()>,
    /// Distinguishes this spawn from a later one for the same id, so a
    /// finishing body never removes a newer entry.
    pub(super) generation: u64,
    /// True while the retry loop sleeps between attempts.
    pub(super) in_backoff: Arc<AtomicBool>,
}

/// Claim ids plus a wake-up for waiters. Keeping both behind one `Arc` keeps
/// `StartClaim::try_acquire(&manager.start_claims, id)` source-compatible.
pub(super) struct ClaimSet {
    pub(super) ids: Mutex<HashSet<Uuid>>,
    pub(super) released: tokio::sync::Notify,
}

/// RAII guard for an in-flight `start_download` call. Removes its id from the
/// claim set on drop, so every return path out of `start_download` (`Ok` or
/// `Err`) releases the claim without dedicated cleanup code.
pub(super) struct StartClaim {
    set: Arc<ClaimSet>,
    id: Uuid,
}

impl StartClaim {
    /// `None` if `id` is already claimed by another in-flight call. Never
    /// held across an `.await`; the lock is released as soon as the set is
    /// updated.
    pub(super) fn try_acquire(set: &Arc<ClaimSet>, id: Uuid) -> Option<StartClaim> {
        let mut claims = set.ids.lock().unwrap_or_else(|e| e.into_inner());
        if claims.insert(id) {
            Some(StartClaim {
                set: set.clone(),
                id,
            })
        } else {
            None
        }
    }
}

impl Drop for StartClaim {
    fn drop(&mut self) {
        self.set
            .ids
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .remove(&self.id);
        self.set.released.notify_waiters();
    }
}

impl DownloadManager {
    /// Takes `id`'s claim, waiting up to `budget` for the current holder to
    /// release it (a start's beforeRequest script, or another pause/remove/
    /// move/header edit). `Err(TaskBusy)` if `budget` elapses first; nothing
    /// is changed in that case.
    pub(super) async fn acquire_claim_waiting(
        &self,
        id: Uuid,
        budget: std::time::Duration,
    ) -> Result<StartClaim, TaskBusy> {
        let deadline = tokio::time::Instant::now() + budget;
        loop {
            let notified = self.start_claims.released.notified();
            tokio::pin!(notified);
            // Register before checking, so a release between the check and
            // the await is not missed.
            notified.as_mut().enable();
            if let Some(claim) = StartClaim::try_acquire(&self.start_claims, id) {
                return Ok(claim);
            }
            if tokio::time::timeout_at(deadline, notified).await.is_err() {
                return Err(TaskBusy(id));
            }
        }
    }

    /// Overrides how long `pause_download`/`remove_download`/`change_folder`
    /// wait for another operation's claim (default `CLAIM_WAIT_BUDGET`).
    /// Applied once at startup from `download.claim_wait_ms`; tests use a
    /// short budget instead of waiting out the real default.
    pub fn set_claim_wait_budget(&mut self, budget: std::time::Duration) {
        self.claim_wait_budget = budget;
    }

    /// True if a download handle exists for `id` and has not finished yet.
    /// Release happens on a normal exit (`release_active_entry`) or when
    /// pause/remove take the entry out of the map; `is_finished()` is kept as
    /// a filter for the case a panic in the spawned body skips that release.
    pub async fn is_running(&self, id: Uuid) -> bool {
        match self.active_downloads.read().await.get(&id) {
            Some(entry) => !entry.handle.is_finished(),
            None => false,
        }
    }

    /// Removes `id`'s entry from `active_downloads` if it still has the
    /// generation this call spawned -- a pause/remove that already took the
    /// entry out (and possibly let a later `start_download` insert a new one)
    /// must not have its replacement deleted from under it.
    pub(super) async fn release_active_entry(&self, id: Uuid, generation: u64) {
        let mut active = self.active_downloads.write().await;
        if active.get(&id).is_some_and(|e| e.generation == generation) {
            active.remove(&id);
        }
    }

    /// Claim held -> `Claimed`; else a live handle -> `RetryBackoff` if
    /// sleeping between retry attempts, else `Active`; else `Idle`.
    pub async fn run_state(&self, id: Uuid) -> RunState {
        if self.is_start_in_progress(id) {
            return RunState::Claimed;
        }
        match self.active_downloads.read().await.get(&id) {
            Some(entry) if !entry.handle.is_finished() => {
                if entry.in_backoff.load(Ordering::Relaxed) {
                    RunState::RetryBackoff
                } else {
                    RunState::Active
                }
            }
            _ => RunState::Idle,
        }
    }

    /// True if `id` has live work in this process: a claim held, a live
    /// handle (including retry backoff), or a persisted status of
    /// `Downloading` (a safety net for a stale status with no handle --
    /// pausing such a task repairs it).
    pub async fn is_in_flight(&self, id: Uuid) -> bool {
        if self.run_state(id).await != RunState::Idle {
            return true;
        }
        matches!(self.get_by_id(id).await, Some(task) if task.status == DownloadStatus::Downloading)
    }

    /// Same rule as `is_in_flight`, for a caller that already has the task in
    /// hand (snapshot loops) and wants to avoid a second `get_by_id`.
    pub(super) async fn task_in_flight(&self, task: &DownloadTask) -> bool {
        task.status == DownloadStatus::Downloading
            || self.run_state(task.id).await != RunState::Idle
    }

    /// Inserts a handle into `active_downloads` for `id` without going
    /// through `start_download`, so a test can make `is_running(id)` true for
    /// an id that is in no folder queue -- simulating the window between a
    /// completing download's `queue.remove` and its `history.add` (see
    /// the completion path in `attempt.rs` and `start.rs`), which a caller outside this module
    /// (the host) otherwise has no way to construct.
    #[cfg(test)]
    pub(crate) async fn insert_active_handle_for_test(&self, id: Uuid, handle: JoinHandle<()>) {
        let generation = self.next_generation.fetch_add(1, Ordering::Relaxed);
        self.active_downloads.write().await.insert(
            id,
            ActiveEntry {
                handle,
                generation,
                in_backoff: Arc::new(AtomicBool::new(false)),
            },
        );
    }

    /// Aborts and drops a handle inserted by `insert_active_handle_for_test`,
    /// so a test doesn't leak a pending task for the life of the process.
    #[cfg(test)]
    pub(crate) async fn abort_active_handle_for_test(&self, id: Uuid) {
        if let Some(entry) = self.active_downloads.write().await.remove(&id) {
            entry.handle.abort();
        }
    }

    /// Holds `id`'s claim until the returned guard is dropped, so a test
    /// outside this module can make pause/remove report `TaskBusy` (a live
    /// handle alone does not: those operations stop it).
    #[cfg(test)]
    pub(crate) fn hold_claim_for_test(&self, id: Uuid) -> impl Drop + use<> {
        StartClaim::try_acquire(&self.start_claims, id).expect("claim must be free")
    }

    /// Sets or clears the in-memory retry-backoff flag for `id`'s active
    /// entry, for tests that need `run_state` to report `RetryBackoff`
    /// without waiting out a real backoff sleep. No-op if `id` has no entry.
    /// Used by the host's wait tests, which are not part of this module.
    #[cfg(test)]
    #[allow(dead_code)]
    pub(crate) async fn mark_backoff_for_test(&self, id: Uuid, on: bool) {
        if let Some(entry) = self.active_downloads.read().await.get(&id) {
            entry.in_backoff.store(on, Ordering::Relaxed);
        }
    }

    /// True while some operation holds `id`'s claim: a `start_download` call
    /// still running its beforeRequest script, or a pause/remove/move/header
    /// edit in progress.
    pub(crate) fn is_start_in_progress(&self, id: Uuid) -> bool {
        self.start_claims
            .ids
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .contains(&id)
    }

    /// True if any task has live work in this process: a live handle
    /// (including retry backoff and waiting for a slot) or a claim held (a start
    /// or header edit in progress).
    pub async fn has_active_downloads(&self) -> bool {
        let any_live_handle = self
            .active_downloads
            .read()
            .await
            .values()
            .any(|e| !e.handle.is_finished());
        any_live_handle
            || !self
                .start_claims
                .ids
                .lock()
                .unwrap_or_else(|e| e.into_inner())
                .is_empty()
    }

    /// Number of live handles (downloading, waiting for a slot, or in
    /// retry backoff). A finished-but-not-yet-released entry (see
    /// `release_active_entry`) does not count.
    pub async fn get_active_count(&self) -> usize {
        self.active_downloads
            .read()
            .await
            .values()
            .filter(|e| !e.handle.is_finished())
            .count()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::Config;
    use crate::download::manager::test_support::{
        TestEnv, limits, test_manager, test_manager_with,
    };
    use crate::download::manager::{DownloadEvent, RunState, StartOutcome};
    use crate::download::task::{DownloadStatus, DownloadTask};
    use crate::script::executor::ScriptRequest;
    use std::sync::{Arc, mpsc};

    #[tokio::test]
    async fn active_entry_released_after_failure() {
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 1, 0));
        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager
                .start_download(id, None, config)
                .await
                .expect("start must succeed"),
            StartOutcome::Started
        );

        let deadline = tokio::time::Instant::now() + tokio::time::Duration::from_secs(10);
        loop {
            let task = manager.get_by_id(id).await.expect("task exists");
            if task.status == DownloadStatus::Error && manager.get_active_count().await == 0 {
                break;
            }
            assert!(
                tokio::time::Instant::now() < deadline,
                "download did not reach Error with a released entry within 10s"
            );
            tokio::time::sleep(tokio::time::Duration::from_millis(50)).await;
        }

        assert!(!manager.has_active_downloads().await);
        assert_eq!(manager.run_state(id).await, RunState::Idle);
    }

    #[tokio::test]
    async fn release_ignores_older_generation() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let id = Uuid::new_v4();
        let handle = tokio::spawn(std::future::pending::<()>());
        manager.insert_active_handle_for_test(id, handle).await;

        // The real generation starts at 0 for a fresh manager; any other
        // value simulates a release racing a newer spawn for the same id.
        manager.release_active_entry(id, u64::MAX).await;

        assert!(
            manager.is_running(id).await,
            "an entry with a non-matching generation must not be removed"
        );

        manager.abort_active_handle_for_test(id).await;
    }

    #[tokio::test]
    async fn run_state_claimed_while_claim_held() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let id = Uuid::new_v4();
        let claim = StartClaim::try_acquire(&manager.start_claims, id).expect("claim acquired");

        assert_eq!(manager.run_state(id).await, RunState::Claimed);
        assert!(manager.has_active_downloads().await);

        drop(claim);
    }

    #[tokio::test]
    async fn run_state_reports_retry_backoff() {
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 60));
        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        assert_eq!(
            manager
                .start_download(id, None, config)
                .await
                .expect("start must succeed"),
            StartOutcome::Started
        );

        let deadline = tokio::time::Instant::now() + tokio::time::Duration::from_secs(10);
        loop {
            if manager.run_state(id).await == RunState::RetryBackoff {
                break;
            }
            assert!(
                tokio::time::Instant::now() < deadline,
                "download did not reach RetryBackoff within 10s"
            );
            tokio::time::sleep(tokio::time::Duration::from_millis(50)).await;
        }

        let task = manager.get_by_id(id).await.expect("task exists");
        assert_eq!(task.status, DownloadStatus::Paused);
        assert!(manager.is_in_flight(id).await);

        manager.abort_active_handle_for_test(id).await;
    }

    #[tokio::test]
    async fn finished_handle_not_counted_active() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let id = Uuid::new_v4();
        let handle = tokio::spawn(async {});
        while !handle.is_finished() {
            tokio::task::yield_now().await;
        }
        manager.insert_active_handle_for_test(id, handle).await;

        assert_eq!(manager.get_active_count().await, 0);
        assert!(!manager.has_active_downloads().await);
    }

    #[tokio::test]
    async fn start_claim_released_on_error() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let id = Uuid::new_v4();
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));

        let result = manager.start_download(id, None, config.clone()).await;
        assert!(result.is_err(), "an unknown id must fail");
        assert!(
            !manager.is_start_in_progress(id),
            "the claim must be released on the error path"
        );

        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.id = id;
        task.folder_id = "folder1".to_string();
        manager.add_download(task).await;

        let result = manager.start_download(id, None, config).await;
        assert_eq!(
            result.unwrap(),
            StartOutcome::Started,
            "a released claim must allow a later start to proceed"
        );

        let task = manager.get_by_id(id).await.expect("task exists");
        assert_eq!(task.status, DownloadStatus::Downloading);
    }

    /// A start that finds the task's claim taken returns `Busy` and leaves
    /// the task untouched.
    #[tokio::test]
    async fn start_returns_busy_while_claim_held() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        let id = task.id;
        manager.add_download(task).await;
        let before = manager.get_by_id(id).await.expect("task exists");

        let claim = manager.hold_claim_for_test(id);
        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        let outcome = manager.start_download(id, None, config).await.unwrap();
        drop(claim);

        assert_eq!(outcome, StartOutcome::Busy);
        assert_eq!(manager.get_by_id(id).await.unwrap(), before);
        assert!(!manager.is_running(id).await);
    }

    /// Two concurrent `start_download` calls for the same id must collapse
    /// into a single start. Uses a multi-threaded runtime and separately
    /// spawned tasks so the two calls genuinely run in parallel.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn concurrent_start_download_starts_once() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let mut events = manager.subscribe();

        let (script_tx, script_rx) = mpsc::channel::<ScriptRequest>();
        let before_request_count = Arc::new(std::sync::atomic::AtomicUsize::new(0));
        let counter = before_request_count.clone();
        let responder = std::thread::spawn(move || {
            while let Ok(req) = script_rx.recv() {
                if let ScriptRequest::BeforeRequest { ctx, response, .. } = req {
                    counter.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
                    std::thread::sleep(std::time::Duration::from_millis(100));
                    let _ = response.send((ctx, Ok(())));
                }
            }
        });

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));

        let manager_a = manager.clone();
        let manager_b = manager.clone();
        let tx_a = script_tx.clone();
        let tx_b = script_tx.clone();
        let config_a = config.clone();
        let config_b = config.clone();

        let handle_a =
            tokio::spawn(async move { manager_a.start_download(id, Some(tx_a), config_a).await });
        let handle_b =
            tokio::spawn(async move { manager_b.start_download(id, Some(tx_b), config_b).await });

        let (r1, r2) = tokio::join!(handle_a, handle_b);
        let outcome_a = r1.unwrap().expect("start must not error");
        let outcome_b = r2.unwrap().expect("start must not error");
        let started_outcomes = [outcome_a, outcome_b]
            .into_iter()
            .filter(|o| o.is_started())
            .count();
        assert_eq!(
            started_outcomes, 1,
            "exactly one of the two concurrent starts must be Started, got {outcome_a:?} and {outcome_b:?}"
        );

        // Both `start_download` calls have returned, so every `BeforeRequest`
        // they could send has already been counted and answered; the count is
        // final. Do not join the responder thread here: the retry loop inside
        // the spawned download task holds its own clone of `script_tx`
        // (`script_sender_for_error`), so the channel does not close, and
        // `recv()` would block until that task exhausts retries against
        // `127.0.0.1:1`.
        let _ = responder;

        assert_eq!(
            before_request_count.load(std::sync::atomic::Ordering::SeqCst),
            1,
            "exactly one BeforeRequest must be sent for two concurrent starts of the same id"
        );

        let mut started_count = 0;
        while let Ok(event) = events.try_recv() {
            if matches!(event, DownloadEvent::Started { task_id } if task_id == id) {
                started_count += 1;
            }
        }
        assert_eq!(
            started_count, 1,
            "exactly one Started event must be emitted"
        );
    }
}
