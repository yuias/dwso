use super::claims::StartClaim;
use super::{
    ChangeSavePathError, DownloadEvent, DownloadManager, EditHeadersError, SetFilenameError,
    TaskBusy,
};
use crate::app::config::Config;
use crate::download::folder_queue::FolderQueue;
use crate::download::task::{DownloadStatus, DownloadTask};
use anyhow::Result;
use uuid::Uuid;

impl DownloadManager {
    /// Removes `id`: stops its live handle (downloading or retry backoff)
    /// and removes it from its folder queue. A caller already holding the
    /// claim must call this, not `remove_download`, which would wait on its
    /// own claim. A missing task returns `None`.
    async fn remove_claimed(&self, id: Uuid, _claim: &StartClaim) -> Option<DownloadTask> {
        self.stop_handle(id).await;

        // Snapshot the folder queues (cheap Arc clones) and drop the outer lock
        // before awaiting on individual queues, so a concurrent writer to
        // `folder_queues` can't be blocked behind this read guard.
        let queues: Vec<FolderQueue> = {
            let guard = self.folder_queues.read().await;
            guard.values().cloned().collect()
        };
        let mut removed = None;
        for queue in queues {
            if let Some(task) = queue.remove(id).await {
                removed = Some(task);
                break;
            }
        }

        if let Some(task) = &removed {
            // queue.remove() already adjusted the per-folder count; release the
            // folder activation slot if the folder is now empty.
            self.deactivate_folder_if_empty(&task.folder_id).await;
            self.emit(DownloadEvent::Removed { task_id: id });
        }
        removed
    }

    /// Waits up to the claim-wait budget for another operation holding
    /// `id`'s claim (typically a start still running its beforeRequest
    /// script) before giving up with `TaskBusy`, in which case nothing is
    /// changed. Otherwise removes the task as `remove_claimed` does; see
    /// that method for what removal itself covers.
    pub async fn remove_download(&self, id: Uuid) -> Result<Option<DownloadTask>, TaskBusy> {
        let claim = self
            .acquire_claim_waiting(id, self.claim_wait_budget)
            .await?;
        Ok(self.remove_claimed(id, &claim).await)
    }

    /// Batch version of `remove_download`: removes every id concurrently
    /// instead of paying the claim-wait budget once per id, for the same
    /// reason `pause_in_flight` does (see its comment). Results are in `ids`
    /// order.
    pub async fn remove_many(&self, ids: &[Uuid]) -> Vec<Result<Option<DownloadTask>, TaskBusy>> {
        futures_util::future::join_all(ids.iter().map(|&id| self.remove_download(id))).await
    }

    /// Removes and stops `id`'s download, waiting for it to actually end so
    /// no late queue write from it can land after the caller's own write.
    /// Returns whether a live entry was actually found (and stopped).
    async fn stop_handle(&self, id: Uuid) -> bool {
        let entry = self.active_downloads.write().await.remove(&id); // lock dropped here
        let found = entry.is_some();
        if let Some(entry) = entry {
            entry.handle.abort();
            // Bounded: the completion path has a synchronous file rename.
            if tokio::time::timeout(std::time::Duration::from_secs(5), entry.handle)
                .await
                .is_err()
            {
                tracing::warn!("download {id} did not stop within 5s after abort");
            }
        }
        found
    }

    /// Marks `id` `Paused` and updates counts/events. A missing task is a
    /// no-op. Returns whether a task was actually found and written, so a
    /// caller can tell an applied pause from one that found nothing to do.
    async fn write_paused_status(&self, id: Uuid) -> bool {
        if let Some(mut task) = self.get_by_id(id).await {
            let folder_id = task.folder_id.clone();
            task.status = DownloadStatus::Paused;
            if let Some(queue) = self.get_folder_queue(&folder_id).await {
                // `update()` owns the count: a Downloading/Pending -> Paused
                // transition decrements the corresponding count exactly once.
                queue.update(task).await;
            }
            // Release the folder activation slot if nothing else is active.
            self.deactivate_folder_if_empty(&folder_id).await;
            self.emit(DownloadEvent::Paused { task_id: id });
            true
        } else {
            false
        }
    }

    /// Stops `id`'s live handle (including retry backoff) and marks it
    /// `Paused`. A caller already holding the claim must call this, not
    /// `pause_download`, which would wait on its own claim. A missing task
    /// is a no-op. Returns whether the task was found and actually written
    /// `Paused` (see `write_paused_status`).
    async fn pause_claimed(&self, id: Uuid, _claim: &StartClaim) -> bool {
        self.stop_handle(id).await;
        self.write_paused_status(id).await
    }

    /// Pauses `id`: stops its live handle (downloading or retry backoff) and
    /// marks it `Paused`. Waits up to the claim-wait budget for another
    /// operation holding `id`'s claim (typically a start still running its
    /// beforeRequest script) before giving up with `TaskBusy`, in which case
    /// nothing is changed. A missing task is `Ok` -- there is nothing to
    /// pause.
    pub async fn pause_download(&self, id: Uuid) -> Result<(), TaskBusy> {
        let claim = self
            .acquire_claim_waiting(id, self.claim_wait_budget)
            .await?;
        self.pause_claimed(id, &claim).await;
        Ok(())
    }

    /// Batch-pause version of `pause_download`/`pause_claimed`: takes `id`'s
    /// claim, then re-checks whether the task is still in flight if no live
    /// handle was found before touching it. A candidate can leave the
    /// in-flight set between the batch's snapshot and this call taking the
    /// claim -- for example a backoff task whose retries were just
    /// exhausted and became `Error` -- and without the re-check this would
    /// overwrite that terminal status with `Paused`. Returns `Ok(true)` if
    /// the task was paused, `Ok(false)` if it was skipped as no longer in
    /// flight.
    async fn pause_if_in_flight(&self, id: Uuid) -> Result<bool, TaskBusy> {
        let claim = self
            .acquire_claim_waiting(id, self.claim_wait_budget)
            .await?;
        let had_handle = self.stop_handle(id).await;
        // Can't use `task_in_flight`/`run_state` here: this call itself holds
        // `id`'s only claim, so `is_start_in_progress` would always report
        // `Claimed`. Decide from the persisted status instead. A handle can
        // still be found after its body wrote a final `Error` and before it
        // released its entry, so a handle alone doesn't make the task
        // pausable: only `Downloading`, or `Paused` with a handle (retry
        // backoff), is.
        let pausable = match self.get_by_id(id).await {
            Some(task) => {
                task.status == DownloadStatus::Downloading
                    || (had_handle && task.status == DownloadStatus::Paused)
            }
            None => false,
        };
        if !pausable {
            return Ok(false);
        }
        self.write_paused_status(id).await;
        drop(claim);
        Ok(true)
    }

    /// Batch version of `pause_if_in_flight`: pauses every id concurrently
    /// instead of paying the claim-wait budget once per id, for the same
    /// reason `pause_in_flight` does (see its comment). Results are in `ids`
    /// order.
    pub async fn pause_many_if_in_flight(&self, ids: &[Uuid]) -> Vec<Result<bool, TaskBusy>> {
        futures_util::future::join_all(ids.iter().map(|&id| self.pause_if_in_flight(id))).await
    }

    /// Applies a header edit to a queued task. Takes the same start claim
    /// `start_download` uses -- for the whole call, not just a point-in-time
    /// check -- and finds+checks+applies the edit under one `FolderQueue`
    /// write lock (`FolderQueue::modify`). Together these close the races a
    /// separate read-then-write would have: a concurrent `start_download`
    /// can't take the claim mid-edit and write back its own pre-edit
    /// snapshot, and no other same-task mutation (a pause, `set_priority`,
    /// `change_folder`) can land between this call's own check and apply.
    ///
    /// A `start_download` call for `id` that arrives while this call holds
    /// the claim returns `Ok(StartOutcome::Busy)` without starting -- the
    /// same collapse two concurrent `start_download` calls already get. The
    /// window is only a few in-memory lock operations, not the beforeRequest
    /// script round trip `start_download` itself awaits while holding its
    /// own claim.
    pub async fn edit_task_headers(
        &self,
        id: Uuid,
        edit: impl FnOnce(&mut DownloadTask) + Send,
    ) -> Result<DownloadTask, EditHeadersError> {
        let Some(_claim) = StartClaim::try_acquire(&self.start_claims, id) else {
            return Err(EditHeadersError::Busy(id, "starting"));
        };
        // Covers a genuinely `Downloading` task and one in retry backoff
        // (status `Paused`, handle still alive, no claim held): either would
        // otherwise overwrite this edit once it settles or writes back.
        if self.is_running(id).await {
            return Err(EditHeadersError::Busy(id, "downloading"));
        }

        // Locate the queue fresh, the way `get_by_id` does, instead of
        // trusting a `folder_id` read earlier in this call: a concurrent
        // `change_folder` could have moved the task since.
        let queues: Vec<FolderQueue> = {
            let guard = self.folder_queues.read().await;
            guard.values().cloned().collect()
        };
        for queue in &queues {
            if queue.get_by_id(id).await.is_some() {
                return queue
                    .modify(id, edit)
                    .await
                    .ok_or(EditHeadersError::NotFound);
            }
        }
        Err(EditHeadersError::NotFound)
    }

    /// Move a task to another folder queue, adopting the destination folder's
    /// settings for every value the task had inherited from its old folder.
    ///
    /// A task that was downloading or sleeping in retry backoff is re-queued
    /// as `Pending`, not `Paused`: it has to start over anyway, and only
    /// `Pending` tasks are picked up by the folder-scoped start actions. The
    /// destination folder's `auto_start_downloads` is deliberately not
    /// consulted — a move never starts a download on its own.
    ///
    /// Held for the whole move: `id`'s claim, so a concurrent start cannot
    /// write this task back into the source queue after it is gone, and no
    /// other pause/remove/move can interleave with this one. `Err` downcasts
    /// to `TaskBusy` when another operation still holds the claim after the
    /// wait budget; nothing is changed in that case.
    ///
    /// `config` may be `None`, which skips both the settings adoption and the
    /// destination-folder check.
    pub async fn change_folder(
        &self,
        id: Uuid,
        new_folder_id: String,
        config: Option<&tokio::sync::RwLock<Config>>,
    ) -> Result<()> {
        let current = self
            .get_by_id(id)
            .await
            .ok_or_else(|| anyhow::anyhow!("Task not found"))?;

        // A task already in the destination folder has nothing to move, and the
        // stop below would interrupt its download for no reason.
        if current.folder_id == new_folder_id {
            return Ok(());
        }

        // Reject an unknown destination rather than letting the queue creation
        // below invent a folder that no config entry backs: such a queue is
        // reachable by task id only, so its tasks disappear from the folder
        // tree and from every folder-scoped operation.
        if let Some(config_lock) = config {
            let cfg = config_lock.read().await;
            if !cfg.folders.contains_key(&new_folder_id) {
                return Err(anyhow::anyhow!("Folder '{}' not found", new_folder_id));
            }
        }

        let claim = self
            .acquire_claim_waiting(id, self.claim_wait_budget)
            .await?;

        // Re-read under the claim: `current` above may be stale by the time
        // the claim was granted, e.g. a concurrent move already landed it in
        // the destination.
        let current = self
            .get_by_id(id)
            .await
            .ok_or_else(|| anyhow::anyhow!("Task not found"))?;
        if current.folder_id == new_folder_id {
            return Ok(());
        }

        // An in-flight download (downloading, or sleeping in retry backoff)
        // holds a clone of its source folder's queue, so moving it would send
        // every later count update to the wrong queue and leave it stuck.
        // Stop it first: that aborts the spawned future (or the retry sleep)
        // and settles the source queue's counts before the move.
        let must_stop = current.status == DownloadStatus::Downloading || self.is_running(id).await;
        // Whether `pause_claimed` actually found the task and wrote `Paused`
        // -- i.e. whether this call has already changed persisted state by
        // the time the lookup below runs. Used to pick the right response if
        // that lookup then finds nothing (see the comment on that branch).
        let paused = must_stop && self.pause_claimed(id, &claim).await;

        #[cfg(test)]
        {
            let hook = self
                .move_hook
                .lock()
                .unwrap_or_else(|e| e.into_inner())
                .take();
            if let Some(hook) = hook {
                hook.await;
            }
        }

        // Find and remove from old folder queue. Snapshot the queues (cheap Arc
        // clones) and drop the outer lock before awaiting on individual queues,
        // so a concurrent writer to `folder_queues` can't be blocked behind
        // this read guard.
        let queues: Vec<FolderQueue> = {
            let guard = self.folder_queues.read().await;
            guard.values().cloned().collect()
        };
        let mut task = None;
        for queue in queues {
            if let Some(t) = queue.remove(id).await {
                task = Some(t);
                break;
            }
        }

        if let Some(mut task) = task {
            let old_folder_id = task.folder_id.clone();
            task.folder_id = new_folder_id.clone();

            // Propagate new folder settings to the task
            if let Some(config_lock) = config {
                let cfg = config_lock.read().await;
                let old_folder = cfg.folders.get(&old_folder_id);
                let new_folder = cfg.folders.get(&new_folder_id);

                // Reset save_path: if it matches the old folder's (or app default),
                // update to the new folder's save_path so ResolvedSettings won't
                // treat it as a manual override.
                let old_base = old_folder
                    .map(|f| f.save_path.clone())
                    .unwrap_or_else(|| cfg.download.default_directory.clone());
                if task.save_path == old_base || task.save_path == cfg.download.default_directory {
                    task.save_path = new_folder
                        .map(|f| f.save_path.clone())
                        .unwrap_or_else(|| cfg.download.default_directory.clone());
                }

                // Reset user_agent: clear if it came from the old folder config
                if let Some(old_ua) = old_folder.and_then(|f| f.user_agent.as_ref())
                    && task.user_agent.as_ref() == Some(old_ua)
                {
                    task.user_agent = new_folder.and_then(|f| f.user_agent.clone());
                }

                // Reset headers: remove old folder's default_headers, add new ones
                if let Some(old_f) = old_folder {
                    for key in old_f.default_headers.keys() {
                        // Only remove if the value still matches the old folder default
                        if task.headers.get(key) == old_f.default_headers.get(key) {
                            task.headers.remove(key);
                        }
                    }
                }
                if let Some(new_f) = new_folder {
                    for (k, v) in &new_f.default_headers {
                        // Insert new folder defaults (task-level overrides will win at resolve time)
                        task.headers.entry(k.clone()).or_insert_with(|| v.clone());
                    }
                }
            }

            // An interrupted download cannot be resumed across the move:
            // `start_download` only sends a Range request for a `Paused`/`Error`
            // task, and the partial file may not even live under the destination
            // folder's save_path. Re-queue it as `Pending` — that is the state
            // the folder-scoped start actions look for — and drop the progress
            // that no longer describes anything on disk.
            if must_stop {
                task.status = DownloadStatus::Pending;
                task.downloaded = 0;
                // The destination folder's save_path may differ, so whatever
                // filename resolution/dedup an earlier attempt settled on no
                // longer applies.
                task.filename_settled = false;
                task.log_info(format!(
                    "Re-queued as pending after moving to folder '{}'",
                    new_folder_id
                ));
            }

            // Add to new folder queue
            let new_queue = self.get_or_create_folder_queue(&new_folder_id).await;
            new_queue.add(task).await;

            // The source folder may have just been drained. Release its
            // activation slot, otherwise `parallel_folder_count` keeps the
            // destination folder from ever being activated and its tasks stay
            // `Pending`.
            self.deactivate_folder_if_empty(&old_folder_id).await;
            Ok(())
        } else if paused {
            // `pause_claimed` above found the task and wrote it `Paused` into
            // its source queue, yet the queue lookup just above found no
            // queue holding `id` at all. That combination should be
            // unreachable through the public API: every mutator that can
            // remove a task from a queue without going through this call's
            // claim is gated the same way, except the download body's own
            // completion path -- and that path removes the handle before
            // pausing here could observe it, so `paused` would be `false` in
            // that race, not `true` (see `write_paused_status`). Treat this
            // as a bug rather than "nothing changed": returning the same
            // not-found error as the truly-missing case below would make
            // `dispatch`'s caller skip the queue save even though the pause
            // above was in fact persisted, breaking the "Error means nothing
            // changed" contract that save relies on.
            tracing::warn!(
                "change_folder: task {id} was paused for a move to folder '{new_folder_id}' but is now in no folder queue; nothing left to move"
            );
            Ok(())
        } else {
            Err(anyhow::anyhow!("Task not found"))
        }
    }

    /// Rename a folder: update folder_id on all tasks in the old folder queue,
    /// then move the queue entry to the new key.
    pub async fn rename_folder(&self, old_id: &str, new_id: &str) -> Result<()> {
        let mut queues = self.folder_queues.write().await;
        if let Some(queue) = queues.remove(old_id) {
            // Update folder_id on every task in the queue
            let tasks = queue.get_all().await;
            for mut task in tasks {
                task.folder_id = new_id.to_string();
                queue.update(task).await;
            }
            queues.insert(new_id.to_string(), queue);
        }
        Ok(())
    }

    /// Changes a task's save path, mirroring `edit_task_headers`'s claim +
    /// in-flight check: a task in retry backoff is `Paused` with a live
    /// handle, and without this check the edit would be accepted only for
    /// the retry loop's next `queue.update` to overwrite it with the old
    /// path. The claim is held across the read and the write (via
    /// `FolderQueue::modify`), closing the same race `edit_task_headers`
    /// closes against a concurrent `start_download`.
    pub async fn change_save_path(
        &self,
        id: Uuid,
        new_path: std::path::PathBuf,
    ) -> Result<(), ChangeSavePathError> {
        let Some(_claim) = StartClaim::try_acquire(&self.start_claims, id) else {
            return Err(ChangeSavePathError::Busy(id));
        };
        if self.is_running(id).await {
            return Err(ChangeSavePathError::Busy(id));
        }

        let queues: Vec<FolderQueue> = {
            let guard = self.folder_queues.read().await;
            guard.values().cloned().collect()
        };
        for queue in &queues {
            let Some(task) = queue.get_by_id(id).await else {
                continue;
            };
            // Only allow changing path if the download hasn't started or is paused.
            if !matches!(
                task.status,
                DownloadStatus::Pending | DownloadStatus::Paused | DownloadStatus::Error
            ) {
                return Err(ChangeSavePathError::InvalidStatus);
            }
            return queue
                .modify(id, move |task| {
                    task.save_path = new_path;
                    // A resolved/deduped filename was only verified against
                    // the old save_path.
                    task.filename_settled = false;
                })
                .await
                .map(|_| ())
                .ok_or(ChangeSavePathError::NotFound);
        }
        Err(ChangeSavePathError::NotFound)
    }

    /// Sets the user-chosen file name of a task that has never started.
    ///
    /// Same claim + in-flight check as `change_save_path`. The never-started
    /// test runs again inside `FolderQueue::modify`, under the queue write
    /// lock: a caller's earlier read (a dialog opened on a stale snapshot) says
    /// nothing about a start that happened since, and renaming a task whose
    /// file is already being written would orphan the partial file.
    pub async fn set_user_filename(&self, id: Uuid, name: &str) -> Result<(), SetFilenameError> {
        if name.is_empty() || crate::file::naming::sanitize_filename(name) != name {
            return Err(SetFilenameError::InvalidName);
        }
        let Some(_claim) = StartClaim::try_acquire(&self.start_claims, id) else {
            return Err(SetFilenameError::Busy(id));
        };
        if self.is_running(id).await {
            return Err(SetFilenameError::Busy(id));
        }

        let queues: Vec<FolderQueue> = {
            let guard = self.folder_queues.read().await;
            guard.values().cloned().collect()
        };
        for queue in &queues {
            if queue.get_by_id(id).await.is_none() {
                continue;
            }
            let mut started = false;
            let modified = queue
                .modify(id, |task| {
                    if task.never_started() {
                        task.set_user_filename(name.to_string());
                    } else {
                        started = true;
                    }
                })
                .await;
            return match modified {
                Some(_) if !started => Ok(()),
                Some(_) => Err(SetFilenameError::AlreadyStarted),
                // `modify` refuses a Downloading task; None for a vanished one.
                None if queue.get_by_id(id).await.is_some() => {
                    Err(SetFilenameError::AlreadyStarted)
                }
                None => Err(SetFilenameError::NotFound),
            };
        }
        Err(SetFilenameError::NotFound)
    }

    /// Pause every task that is in flight (downloading, waiting for a
    /// permit, in retry backoff, or mid-start).
    /// Returns the number of downloads paused
    pub async fn pause_all(&self) -> usize {
        self.pause_in_flight(None).await
    }

    /// Pauses every in-flight task, optionally limited to one folder.
    /// Returns how many pauses succeeded; a task whose claim stays busy is
    /// logged and skipped.
    async fn pause_in_flight(&self, folder_id: Option<&str>) -> usize {
        let candidates = match folder_id {
            Some(folder_id) => match self.get_folder_queue(folder_id).await {
                Some(queue) => queue.get_all().await,
                None => return 0,
            },
            None => self.get_all_downloads().await,
        };

        let mut in_flight = Vec::new();
        for task in &candidates {
            if self.task_in_flight(task).await {
                in_flight.push(task.id);
            }
        }

        // Different ids use different claims, so pausing them concurrently is
        // safe -- and required: sequentially, N busy tasks would each pay the
        // claim-wait budget plus up to 5s for the handle to stop, easily
        // exceeding the daemon client's request timeout.
        let results = futures_util::future::join_all(
            in_flight.into_iter().map(|id| self.pause_if_in_flight(id)),
        )
        .await;

        let mut paused = 0;
        for result in results {
            match result {
                Ok(true) => paused += 1,
                Ok(false) => {}
                Err(e) => tracing::warn!("skipped during a batch pause: {e}"),
            }
        }
        paused
    }

    /// Arms `change_folder`'s test-only hook: `fut` runs once, right after
    /// the pause step and before the queue-removal lookup, so a test can
    /// remove `id` from its queue at that exact point -- a window no caller
    /// outside this module can otherwise hit (see the field doc on
    /// `move_hook`).
    #[cfg(test)]
    pub(crate) fn set_move_hook_for_test(&self, fut: impl Future<Output = ()> + Send + 'static) {
        *self.move_hook.lock().unwrap_or_else(|e| e.into_inner()) = Some(Box::pin(fut));
    }

    /// Set priority for a download task
    pub async fn set_priority(&self, id: Uuid, priority: u8) -> Result<()> {
        let queues = self.folder_queues.read().await;
        for queue in queues.values() {
            if queue.set_priority(id, priority as i32).await {
                return Ok(());
            }
        }
        Err(anyhow::anyhow!("Download not found"))
    }

    /// Move download to top of queue
    pub async fn move_to_top(&self, id: Uuid) -> Result<()> {
        let queues = self.folder_queues.read().await;
        for queue in queues.values() {
            if queue.move_to_top(id).await {
                return Ok(());
            }
        }
        Err(anyhow::anyhow!("Download not found"))
    }

    /// Move download to bottom of queue
    pub async fn move_to_bottom(&self, id: Uuid) -> Result<()> {
        let queues = self.folder_queues.read().await;
        for queue in queues.values() {
            if queue.move_to_bottom(id).await {
                return Ok(());
            }
        }
        Err(anyhow::anyhow!("Download not found"))
    }

    /// Move download before another download in queue
    pub async fn move_before(&self, id: Uuid, before_id: Uuid) -> Result<()> {
        let queues = self.folder_queues.read().await;
        for queue in queues.values() {
            if queue.move_before(id, before_id).await {
                return Ok(());
            }
        }
        Err(anyhow::anyhow!("Download not found"))
    }

    /// Stop (pause) every in-flight task in a specific folder (downloading,
    /// waiting for a permit, in retry backoff, or mid-start).
    /// Returns the number of tasks stopped
    pub async fn stop_folder_tasks(&self, folder_id: &str) -> usize {
        self.pause_in_flight(Some(folder_id)).await
    }

    /// Stop every in-flight task across all folders (downloading, waiting
    /// for a permit, in retry backoff, or mid-start).
    /// Returns the number of tasks stopped
    pub async fn stop_all_tasks(&self) -> usize {
        self.pause_in_flight(None).await
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::{Config, Folder};
    use crate::download::manager::test_support::{
        TestEnv, limits, test_manager, test_manager_with,
    };
    use crate::download::manager::{RunState, StartOutcome};
    use crate::download::task::{DownloadStatus, DownloadTask};
    use crate::script::executor::ScriptRequest;
    use std::sync::{Arc, mpsc};

    #[tokio::test]
    async fn change_folder_busy_leaves_task_in_place() {
        let env = TestEnv::new();
        let mut manager = test_manager(&env);
        manager.set_claim_wait_budget(std::time::Duration::from_millis(100));

        let mut task = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let claim = StartClaim::try_acquire(&manager.start_claims, id).expect("claim must be free");

        let result = manager.change_folder(id, "folder2".to_string(), None).await;
        let err = result.expect_err("a busy claim must block the move");
        assert!(
            err.downcast_ref::<TaskBusy>().is_some(),
            "expected TaskBusy, got {err:?}"
        );

        assert_eq!(
            manager
                .get_by_id(id)
                .await
                .expect("task still exists")
                .folder_id,
            "folder1"
        );

        drop(claim);
    }

    // Reproduces the invariant-violation path `change_folder` must not
    // surface as a plain not-found: the task is found, gets paused (a real
    // state change), and only then goes missing from every folder queue.
    // The public API cannot construct this window on its own (every other
    // claimless remover is gated the same way `change_folder` is), so the
    // test uses `set_move_hook_for_test` to remove the task directly from
    // its queue at that exact point.

    #[tokio::test]
    async fn change_folder_reports_ok_when_task_vanishes_after_pause() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let mut task = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        task.status = DownloadStatus::Downloading;
        let id = task.id;
        manager.add_download(task).await;

        let source_queue = manager
            .get_folder_queue("folder1")
            .await
            .expect("queue must exist");
        manager.set_move_hook_for_test(async move {
            source_queue.remove(id).await;
        });

        let result = manager.change_folder(id, "folder2".to_string(), None).await;
        assert!(result.is_ok(), "expected Ok, got {result:?}");

        // The hook, not some other path, must be what removed the task --
        // otherwise this test would pass without exercising the race at all.
        assert!(
            manager.get_by_id(id).await.is_none(),
            "hook must have removed the task from every queue"
        );
    }

    /// A task in retry backoff has status `Paused` but a live handle; only
    /// checking the persisted status (as a plain read-then-write would)
    /// misses this and lets the retry loop's next `queue.update` overwrite
    /// the new path with the old one.
    #[tokio::test]
    async fn change_save_path_rejects_task_in_retry_backoff() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp/old".into());
        task.status = DownloadStatus::Paused;
        let id = task.id;
        manager.add_download(task).await;

        let handle = tokio::spawn(std::future::pending::<()>());
        manager.insert_active_handle_for_test(id, handle).await;

        let result = manager.change_save_path(id, "/tmp/new".into()).await;
        match result {
            Err(ChangeSavePathError::Busy(busy_id)) => assert_eq!(busy_id, id),
            other => panic!("expected Busy, got {other:?}"),
        }
        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(
            task.save_path,
            std::path::PathBuf::from("/tmp/old"),
            "a rejected edit must not be applied"
        );

        manager.abort_active_handle_for_test(id).await;
    }

    /// Holds a `StartClaim` directly (this test lives in the same module, so
    /// it can reach the private type) rather than driving a real
    /// `start_download` call, since only the claim itself -- not the script
    /// round trip -- matters here.
    #[tokio::test]
    async fn change_save_path_rejects_while_start_claim_held() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let task = DownloadTask::new("https://example.com/f".to_string(), "/tmp/old".into());
        let id = task.id;
        manager.add_download(task).await;

        let _claim =
            StartClaim::try_acquire(&manager.start_claims, id).expect("claim must be free");
        assert!(manager.is_start_in_progress(id));

        let result = manager.change_save_path(id, "/tmp/new".into()).await;
        match result {
            Err(ChangeSavePathError::Busy(busy_id)) => assert_eq!(busy_id, id),
            other => panic!("expected Busy, got {other:?}"),
        }
        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(
            task.save_path,
            std::path::PathBuf::from("/tmp/old"),
            "a rejected edit must not be applied"
        );
    }

    /// `edit_task_headers` holds the start claim for its whole call, so a
    /// concurrent `start_download` must collapse into a no-op instead of
    /// reading the pre-edit task and writing it back over the edit. Blocks
    /// the edit closure on a plain (non-tokio) channel so the claim stays
    /// held while `start_download` is attempted from a second worker
    /// thread.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn edit_task_headers_blocks_concurrent_start_until_done() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let (release_tx, release_rx) = mpsc::channel::<()>();
        let manager_edit = manager.clone();
        let edit_handle = tokio::spawn(async move {
            manager_edit
                .edit_task_headers(id, move |task| {
                    // Block synchronously (not `.await`: this closure runs
                    // inside `FolderQueue::modify`'s write-lock scope,
                    // which is not an async fn) until the test signals it
                    // to proceed, keeping the claim held while a concurrent
                    // `start_download` is attempted below.
                    let _ = release_rx.recv();
                    task.set_header("Referer", "https://a.example/");
                })
                .await
        });

        // Give `edit_task_headers` time to acquire the claim before racing it.
        let deadline = tokio::time::Instant::now() + std::time::Duration::from_secs(2);
        while !manager.is_start_in_progress(id) {
            assert!(
                tokio::time::Instant::now() < deadline,
                "edit did not claim the id within 2s"
            );
            tokio::time::sleep(std::time::Duration::from_millis(5)).await;
        }

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        let start_result = manager.start_download(id, None, config).await;
        assert_eq!(
            start_result.unwrap(),
            StartOutcome::Busy,
            "a concurrent start must collapse into a no-op, not error"
        );

        release_tx
            .send(())
            .expect("edit closure must still be waiting");
        let edit_result = edit_handle.await.expect("edit task must not panic");
        assert!(edit_result.is_ok(), "edit must succeed: {edit_result:?}");

        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(
            task.headers.get("Referer").map(String::as_str),
            Some("https://a.example/"),
            "the edit must not be overwritten by the collapsed start"
        );
    }

    #[tokio::test]
    async fn edit_task_headers_rejects_downloading() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut task = DownloadTask::new("https://example.com/f".to_string(), "/tmp".into());
        task.status = DownloadStatus::Downloading;
        let id = task.id;
        manager.add_download(task).await;
        // `edit_task_headers` rejects via `is_running`, which checks the
        // handle map, not just the persisted status -- so a real live
        // handle is needed to exercise that path, not just the status field.
        let handle = tokio::spawn(std::future::pending::<()>());
        manager.insert_active_handle_for_test(id, handle).await;

        let result = manager
            .edit_task_headers(id, |task| task.set_header("Referer", "https://a.example/"))
            .await;
        match result {
            Err(EditHeadersError::Busy(busy_id, _)) => assert_eq!(busy_id, id),
            other => panic!("expected Busy, got {other:?}"),
        }
        let task = manager.get_by_id(id).await.expect("task still queued");
        assert!(
            !task.headers.contains_key("Referer"),
            "a rejected edit must not be applied"
        );

        manager.abort_active_handle_for_test(id).await;
    }

    /// Holds a `StartClaim` directly (this test lives in the same module, so
    /// it can reach the private type) rather than driving a real
    /// `start_download` call, since only the claim itself -- not the script
    /// round trip -- matters here.
    #[tokio::test]
    async fn edit_task_headers_rejects_while_start_in_progress() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let task = DownloadTask::new("https://example.com/f".to_string(), "/tmp".into());
        let id = task.id;
        manager.add_download(task).await;

        let _claim =
            StartClaim::try_acquire(&manager.start_claims, id).expect("claim must be free");
        assert!(manager.is_start_in_progress(id));

        let result = manager
            .edit_task_headers(id, |task| task.set_header("Referer", "https://a.example/"))
            .await;
        assert!(
            result.is_err(),
            "a task with a start in progress must refuse the edit"
        );
        let task = manager.get_by_id(id).await.expect("task still queued");
        assert!(
            !task.headers.contains_key("Referer"),
            "a rejected edit must not be applied"
        );
    }

    /// `pause_all` uses the in-flight rule, so a task sleeping in retry
    /// backoff (persisted status `Paused`, live handle) is paused too.
    #[tokio::test]
    async fn pause_all_pauses_retry_backoff_task() {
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

        assert_eq!(manager.pause_all().await, 1);

        assert_eq!(manager.run_state(id).await, RunState::Idle);
        let task = manager.get_by_id(id).await.expect("task still exists");
        assert_eq!(task.status, DownloadStatus::Paused);
    }

    /// `pause_if_in_flight` re-checks after taking the claim: a task that
    /// left the in-flight set between the batch's snapshot and this call
    /// (e.g. a backoff task whose retries were just exhausted, leaving it
    /// `Error` with no live handle) must not have its terminal status
    /// overwritten with `Paused`, and must not be counted as paused.
    #[tokio::test]
    async fn pause_if_in_flight_skips_task_no_longer_in_flight() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let mut task = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        task.status = DownloadStatus::Error;
        let id = task.id;
        manager.add_download(task).await;

        match manager.pause_if_in_flight(id).await {
            Ok(false) => {}
            other => panic!("expected Ok(false) (not in flight), got {other:?}"),
        }

        assert_eq!(
            manager.get_by_id(id).await.expect("task exists").status,
            DownloadStatus::Error,
            "a stale candidate must not have its terminal status overwritten"
        );
    }

    /// `pause_many_if_in_flight` skips a task that isn't in flight, reporting
    /// `Ok(false)` without changing its status.
    #[tokio::test]
    async fn pause_many_skips_not_in_flight() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let task = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        let id = task.id;
        manager.add_download(task).await;

        let results = manager.pause_many_if_in_flight(&[id]).await;
        match results.as_slice() {
            [Ok(false)] => {}
            other => panic!("expected [Ok(false)], got {other:?}"),
        }

        assert_eq!(
            manager.get_by_id(id).await.expect("task exists").status,
            DownloadStatus::Pending
        );
    }

    /// A pause that cannot take the claim within the budget must leave the
    /// task untouched and report `TaskBusy`.
    #[tokio::test]
    async fn pause_returns_busy_after_budget() {
        let env = TestEnv::new();
        let mut manager = test_manager(&env);
        manager.set_claim_wait_budget(std::time::Duration::from_millis(100));

        let task = DownloadTask::new("https://example.com/f".to_string(), "/tmp".into());
        let id = task.id;
        manager.add_download(task).await;

        let claim = StartClaim::try_acquire(&manager.start_claims, id).expect("claim must be free");

        let result = manager.pause_download(id).await;
        match result {
            Err(TaskBusy(busy_id)) => assert_eq!(busy_id, id),
            other => panic!("expected TaskBusy, got {other:?}"),
        }

        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(
            task.status,
            DownloadStatus::Pending,
            "a busy pause must not change the task"
        );

        drop(claim);
    }

    /// A task in retry backoff (`Paused` with a live handle) is paused like
    /// a downloading one: the handle is stopped and the status stays
    /// `Paused`, but the handle -- and thus `RetryBackoff` -- is gone.
    #[tokio::test]
    async fn pause_stops_retry_backoff() {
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

        manager
            .pause_download(id)
            .await
            .expect("pause must succeed");

        assert_eq!(manager.run_state(id).await, RunState::Idle);
        let task = manager.get_by_id(id).await.expect("task still exists");
        assert_eq!(task.status, DownloadStatus::Paused);
        assert_eq!(manager.get_active_count().await, 0);
    }

    /// `pause_download` must wait out a concurrent `start_download`'s
    /// beforeRequest script round trip instead of racing it, then win: the
    /// download it just spawned is stopped and the task ends up `Paused`.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn pause_waits_for_in_flight_start_and_wins() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let (script_tx, script_rx) = mpsc::channel::<ScriptRequest>();
        // Never join this thread: nothing else drains the channel after the
        // test's assertions run, and the retry loop's own clone would keep
        // it open, so joining would hang.
        let _responder = std::thread::spawn(move || {
            while let Ok(req) = script_rx.recv() {
                if let ScriptRequest::BeforeRequest { ctx, response, .. } = req {
                    std::thread::sleep(std::time::Duration::from_millis(300));
                    let _ = response.send((ctx, Ok(())));
                }
            }
        });

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        let manager_start = manager.clone();
        let start_handle = tokio::spawn(async move {
            manager_start
                .start_download(id, Some(script_tx), config)
                .await
        });

        // Let `start_download` acquire the claim before racing it.
        let deadline = tokio::time::Instant::now() + std::time::Duration::from_secs(2);
        while !manager.is_start_in_progress(id) {
            assert!(
                tokio::time::Instant::now() < deadline,
                "start did not claim the id within 2s"
            );
            tokio::time::sleep(std::time::Duration::from_millis(5)).await;
        }

        let pause_result = manager.pause_download(id).await;
        assert!(
            pause_result.is_ok(),
            "pause must wait out the claim and then succeed"
        );

        let start_outcome = start_handle.await.unwrap().expect("start must not error");
        assert_eq!(start_outcome, StartOutcome::Started);

        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(task.status, DownloadStatus::Paused);
        assert_eq!(manager.run_state(id).await, RunState::Idle);
        assert_eq!(manager.get_active_count().await, 0);
    }

    /// `remove_many` must run its per-id claim waits concurrently: three busy
    /// ids at a 300ms budget must together take well under 3 * 300ms.
    #[tokio::test]
    async fn remove_many_busy_ids_waits_one_budget() {
        let env = TestEnv::new();
        let mut manager = test_manager(&env);
        manager.set_claim_wait_budget(std::time::Duration::from_millis(300));

        let mut ids = Vec::new();
        let mut claims = Vec::new();
        for i in 0..3 {
            let task = DownloadTask::new(format!("https://example.com/{i}.bin"), "/tmp".into());
            let id = task.id;
            manager.add_download(task).await;
            claims.push(
                StartClaim::try_acquire(&manager.start_claims, id).expect("claim must be free"),
            );
            ids.push(id);
        }

        let start = tokio::time::Instant::now();
        let results = manager.remove_many(&ids).await;
        let elapsed = start.elapsed();

        assert_eq!(results.len(), 3);
        for result in results {
            match result {
                Err(TaskBusy(_)) => {}
                other => panic!("expected TaskBusy, got {other:?}"),
            }
        }
        assert!(
            elapsed < std::time::Duration::from_millis(800),
            "batch remove of busy ids took {elapsed:?}, expected one shared claim-wait budget"
        );

        drop(claims);
    }

    /// A remove that cannot take the claim within the budget must leave the
    /// task untouched and report `TaskBusy`.
    #[tokio::test]
    async fn remove_returns_busy_after_budget() {
        let env = TestEnv::new();
        let mut manager = test_manager(&env);
        manager.set_claim_wait_budget(std::time::Duration::from_millis(100));

        let task = DownloadTask::new("https://example.com/f".to_string(), "/tmp".into());
        let id = task.id;
        manager.add_download(task).await;

        let claim = StartClaim::try_acquire(&manager.start_claims, id).expect("claim must be free");

        let result = manager.remove_download(id).await;
        match result {
            Err(TaskBusy(busy_id)) => assert_eq!(busy_id, id),
            other => panic!("expected TaskBusy, got {other:?}"),
        }

        assert!(
            manager.get_by_id(id).await.is_some(),
            "a busy remove must not change the task"
        );

        drop(claim);
    }

    /// `remove_download` must wait out a concurrent `start_download`'s
    /// beforeRequest script round trip instead of racing it, then win: the
    /// download it just spawned is stopped and the task is gone, with no
    /// orphan handle left behind.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn remove_waits_for_in_flight_start() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let (script_tx, script_rx) = mpsc::channel::<ScriptRequest>();
        // Never join this thread: nothing else drains the channel after the
        // test's assertions run, and the retry loop's own clone would keep
        // it open, so joining would hang.
        let _responder = std::thread::spawn(move || {
            while let Ok(req) = script_rx.recv() {
                if let ScriptRequest::BeforeRequest { ctx, response, .. } = req {
                    std::thread::sleep(std::time::Duration::from_millis(300));
                    let _ = response.send((ctx, Ok(())));
                }
            }
        });

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        let manager_start = manager.clone();
        let start_handle = tokio::spawn(async move {
            manager_start
                .start_download(id, Some(script_tx), config)
                .await
        });

        // Let `start_download` acquire the claim before racing it.
        let deadline = tokio::time::Instant::now() + std::time::Duration::from_secs(2);
        while !manager.is_start_in_progress(id) {
            assert!(
                tokio::time::Instant::now() < deadline,
                "start did not claim the id within 2s"
            );
            tokio::time::sleep(std::time::Duration::from_millis(5)).await;
        }

        let remove_result = manager.remove_download(id).await;
        match remove_result {
            Ok(Some(_)) => {}
            other => panic!("expected Ok(Some(_)), got {other:?}"),
        }

        let start_outcome = start_handle.await.unwrap().expect("start must not error");
        assert_eq!(start_outcome, StartOutcome::Started);

        assert!(manager.get_by_id(id).await.is_none(), "task must be gone");
        assert_eq!(manager.run_state(id).await, RunState::Idle);
        assert_eq!(manager.get_active_count().await, 0);
    }

    /// `stop_folder_tasks` counts a task whose claim is currently held by an
    /// in-progress start (its beforeRequest script still running) as in
    /// flight, and pauses the download that start ends up spawning -- the
    /// task's persisted status is still `Pending` at the moment the batch
    /// pause takes its snapshot.
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    async fn stop_folder_tasks_pauses_claim_held_task() {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let (script_tx, script_rx) = mpsc::channel::<ScriptRequest>();
        // Never join this thread: nothing else drains the channel after the
        // test's assertions run, and the retry loop's own clone would keep
        // it open, so joining would hang.
        let _responder = std::thread::spawn(move || {
            while let Ok(req) = script_rx.recv() {
                if let ScriptRequest::BeforeRequest { ctx, response, .. } = req {
                    std::thread::sleep(std::time::Duration::from_millis(300));
                    let _ = response.send((ctx, Ok(())));
                }
            }
        });

        let config = Arc::new(tokio::sync::RwLock::new(Config::default()));
        let manager_start = manager.clone();
        let start_handle = tokio::spawn(async move {
            manager_start
                .start_download(id, Some(script_tx), config)
                .await
        });

        // Let `start_download` acquire the claim before racing it.
        let deadline = tokio::time::Instant::now() + std::time::Duration::from_secs(2);
        while !manager.is_start_in_progress(id) {
            assert!(
                tokio::time::Instant::now() < deadline,
                "start did not claim the id within 2s"
            );
            tokio::time::sleep(std::time::Duration::from_millis(5)).await;
        }

        let stopped = manager.stop_folder_tasks("folder1").await;
        assert_eq!(
            stopped, 1,
            "the claim-held task must be counted as in flight"
        );

        let start_outcome = start_handle.await.unwrap().expect("start must not error");
        assert_eq!(start_outcome, StartOutcome::Started);

        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(task.status, DownloadStatus::Paused);
        assert_eq!(manager.get_active_count().await, 0);
    }

    #[tokio::test]
    async fn test_change_folder_keeps_slot_when_source_still_has_tasks() {
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 2, 3, 5));

        let mut moved = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        moved.folder_id = "folder1".to_string();
        let moved_id = moved.id;
        manager.add_download(moved).await;

        let mut stays = DownloadTask::new("https://example.com/b.bin".to_string(), "/tmp".into());
        stays.folder_id = "folder1".to_string();
        manager.add_download(stays).await;

        assert!(manager.try_activate_folder("folder1").await);

        manager
            .change_folder(moved_id, "folder2".to_string(), None)
            .await
            .expect("move should succeed");

        assert!(
            manager.active_folders.read().await.contains("folder1"),
            "source folder still has a pending task, so it stays active"
        );
    }

    #[tokio::test]
    async fn test_change_folder_releases_source_activation_slot() {
        // parallel_folder_count = 1: the destination folder can only be
        // activated if the move released the source folder's slot.
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 5));

        let mut task = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        assert!(manager.try_activate_folder("folder1").await);

        manager
            .change_folder(id, "folder2".to_string(), None)
            .await
            .expect("move should succeed");

        assert!(
            !manager.active_folders.read().await.contains("folder1"),
            "source folder slot must be released once it is drained"
        );
        assert!(
            manager.try_activate_folder("folder2").await,
            "destination folder must be activatable after the move"
        );
    }

    #[tokio::test]
    async fn remove_download_nonexistent() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let result = manager.remove_download(Uuid::new_v4()).await;

        assert!(matches!(result, Ok(None)));
    }

    #[tokio::test]
    async fn change_folder_nonexistent_task() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let result = manager
            .change_folder(Uuid::new_v4(), "new_folder".to_string(), None)
            .await;

        assert!(result.is_err());
    }

    #[tokio::test]
    async fn set_priority_nonexistent_task() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        assert!(manager.set_priority(Uuid::new_v4(), 100).await.is_err());
    }

    #[tokio::test]
    async fn change_folder_to_same_folder_leaves_task_untouched() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let mut task = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        task.status = DownloadStatus::Downloading;
        task.downloaded = 1234;
        let id = task.id;
        manager.add_download(task).await;

        manager
            .change_folder(id, "folder1".to_string(), None)
            .await
            .expect("same-folder move should succeed");

        let moved = manager.get_by_id(id).await.expect("task still exists");
        assert_eq!(
            moved.status,
            DownloadStatus::Downloading,
            "a same-folder move must not interrupt the download"
        );
        assert_eq!(moved.downloaded, 1234);

        let queue = manager.get_folder_queue("folder1").await.expect("queue");
        assert_eq!(queue.len().await, 1);
        assert_eq!(queue.get_counts().await.downloading, 1);
    }

    #[tokio::test]
    async fn change_folder_rejects_destination_missing_from_config() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let mut task = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        task.folder_id = "folder1".to_string();
        let id = task.id;
        manager.add_download(task).await;

        let mut cfg = Config::default();
        cfg.folders.insert("known".to_string(), Folder::default());
        let config = tokio::sync::RwLock::new(cfg);

        let result = manager
            .change_folder(id, "ghost".to_string(), Some(&config))
            .await;

        assert!(result.is_err(), "an unknown destination must be rejected");
        assert!(
            manager.get_folder_queue("ghost").await.is_none(),
            "a rejected move must not create a queue for the unknown folder"
        );
        assert_eq!(
            manager
                .get_by_id(id)
                .await
                .expect("task still exists")
                .folder_id,
            "folder1"
        );

        manager
            .change_folder(id, "known".to_string(), Some(&config))
            .await
            .expect("a destination present in the config must be accepted");
    }

    /// A task sleeping in retry backoff is stopped by a move and lands in the
    /// destination as `Pending`, with its progress reset.
    #[tokio::test]
    async fn change_folder_moves_backoff_task_as_pending() {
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
        while manager.run_state(id).await != RunState::RetryBackoff {
            assert!(
                tokio::time::Instant::now() < deadline,
                "download did not reach RetryBackoff within 10s"
            );
            tokio::time::sleep(tokio::time::Duration::from_millis(50)).await;
        }

        manager
            .change_folder(id, "folder2".to_string(), None)
            .await
            .expect("move must stop the backoff task and succeed");

        let task = manager.get_by_id(id).await.expect("task still exists");
        assert_eq!(task.folder_id, "folder2");
        assert_eq!(task.status, DownloadStatus::Pending);
        assert_eq!(task.downloaded, 0);
        assert_eq!(manager.run_state(id).await, RunState::Idle);
    }

    /// A batch pause only touches in-flight tasks: a `Pending` task and a
    /// task already `Paused` with no live handle are left alone.
    #[tokio::test]
    async fn stop_all_tasks_skips_idle_tasks() {
        let env = TestEnv::new();
        let manager = test_manager(&env);

        let pending = DownloadTask::new("https://example.com/a.bin".to_string(), "/tmp".into());
        let pending_id = pending.id;
        manager.add_download(pending).await;

        let mut paused = DownloadTask::new("https://example.com/b.bin".to_string(), "/tmp".into());
        paused.status = DownloadStatus::Paused;
        let paused_id = paused.id;
        manager.add_download(paused).await;

        assert_eq!(manager.stop_all_tasks().await, 0);

        assert_eq!(
            manager
                .get_by_id(pending_id)
                .await
                .expect("task exists")
                .status,
            DownloadStatus::Pending
        );
        assert_eq!(
            manager
                .get_by_id(paused_id)
                .await
                .expect("task exists")
                .status,
            DownloadStatus::Paused
        );
    }
}
