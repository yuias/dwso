//! What a front end does to the queue, in one place: run the operation, keep
//! the undo stack, and save. A front end turns its input into calls on a
//! [`Session`] and turns the returned reports into its own messages; it holds
//! no queue logic itself.

use crate::app::state::AppState;
use crate::download::manager::{DownloadManager, TaskBusy};
use crate::download::task::DownloadTask;
use crate::ui::item_edit::{ItemEditReport, ItemEditorState, apply_item_edit};
use crate::ui::queue_ops::{self, OpReport};
use anyhow::Result;
use std::sync::{Arc, Mutex};
use uuid::Uuid;

/// How many delete batches are kept for undo.
pub const MAX_UNDO_BATCHES: usize = 10;

/// What an operation did, and whether the queue was written afterwards.
///
/// The queue has already changed in memory when the save fails, so the report
/// is kept next to the save result instead of being lost with an `Err`.
#[must_use]
pub struct Outcome<T> {
    pub report: T,
    pub saved: Result<()>,
}

impl<T> Outcome<T> {
    /// The report, or the error of the save.
    pub fn into_result(self) -> Result<T> {
        self.saved.map(|()| self.report)
    }
}

/// The engine of a front end plus its undo stack. Clones share both.
#[derive(Clone)]
pub struct Session {
    pub state: AppState,
    pub manager: DownloadManager,
    /// Deleted batches, newest last, at most [`MAX_UNDO_BATCHES`]. Never held
    /// across an await.
    undo: Arc<Mutex<Vec<Vec<DownloadTask>>>>,
}

impl Session {
    pub fn new(state: AppState, manager: DownloadManager) -> Self {
        Self {
            state,
            manager,
            undo: Arc::default(),
        }
    }

    async fn save_if(&self, needed: bool) -> Result<()> {
        if needed {
            self.manager.save_to_store().await
        } else {
            Ok(())
        }
    }

    /// Starts or pauses `targets`, decided by `reference` (see
    /// [`queue_ops::toggle_tasks`]). Saves whenever there was a target: a
    /// refused start writes a log line into the task without being counted.
    pub async fn toggle(&self, reference: Option<Uuid>, targets: &[Uuid]) -> Outcome<OpReport> {
        let report = queue_ops::toggle_tasks(&self.manager, &self.state, reference, targets).await;
        let saved = self.save_if(!targets.is_empty()).await;
        Outcome { report, saved }
    }

    /// Starts the targets that are in Error. Saves whenever there was a target,
    /// for the same reason as [`Session::toggle`].
    pub async fn retry(&self, targets: &[Uuid]) -> Outcome<OpReport> {
        let report = queue_ops::retry_tasks(&self.manager, &self.state, targets).await;
        let saved = self.save_if(!targets.is_empty()).await;
        Outcome { report, saved }
    }

    /// Removes `targets` as one batch that [`Session::undo_delete`] restores.
    pub async fn delete(&self, targets: &[Uuid]) -> Outcome<OpReport> {
        let (batch, report) = queue_ops::delete_tasks(&self.manager, targets).await;
        if !batch.is_empty() {
            let mut undo = self.undo.lock().unwrap();
            undo.push(batch);
            let overflow = undo.len().saturating_sub(MAX_UNDO_BATCHES);
            undo.drain(..overflow);
        }
        let saved = self.save_if(!targets.is_empty()).await;
        Outcome { report, saved }
    }

    /// Restores the newest deleted batch. `None`: there was nothing to undo.
    /// The batch is off the stack before it is restored, so a task refused as
    /// a duplicate, or a failed save, does not bring it back.
    pub async fn undo_delete(&self) -> Outcome<Option<OpReport>> {
        let batch = self.undo.lock().unwrap().pop();
        let Some(batch) = batch else {
            return Outcome {
                report: None,
                saved: Ok(()),
            };
        };
        let count = batch.len();
        let report = queue_ops::restore_tasks(&self.manager, &self.state, batch).await;
        tracing::info!("Undid delete of {} download(s)", count);
        let saved = self.save_if(report.affected > 0).await;
        Outcome {
            report: Some(report),
            saved,
        }
    }

    /// The number of delete batches [`Session::undo_delete`] can restore.
    pub fn undo_len(&self) -> usize {
        self.undo.lock().unwrap().len()
    }

    /// Moves each target to `folder_id`. A target that is already there counts
    /// as affected. Saves if any target moved.
    pub async fn change_folder(&self, targets: &[Uuid], folder_id: &str) -> Outcome<OpReport> {
        let mut report = OpReport::default();
        for &id in targets {
            match self
                .manager
                .change_folder(id, folder_id.to_string(), Some(&self.state.config))
                .await
            {
                Ok(()) => report.affected += 1,
                Err(e) => {
                    tracing::warn!("Failed to change folder for {}: {}", id, e);
                    if e.downcast_ref::<TaskBusy>().is_some() {
                        report.busy += 1;
                    } else {
                        report.failed += 1;
                    }
                }
            }
        }
        let saved = self.save_if(report.affected > 0).await;
        Outcome { report, saved }
    }

    /// Applies the item editor to its targets. The editor must have passed
    /// `validate`. Saves if anything changed.
    pub async fn edit_items(&self, editor: &ItemEditorState) -> Outcome<ItemEditReport> {
        let report = apply_item_edit(
            &self.manager,
            &editor.targets,
            editor.header_edit().as_ref(),
            editor.new_save_path().as_deref(),
            editor.new_filename().as_deref(),
        )
        .await;
        let saved = self.save_if(report.changed > 0).await;
        Outcome { report, saved }
    }

    /// Starts every waiting task of `folder_id`. `affected` counts the started
    /// ones. Saves always, like [`Session::toggle`].
    pub async fn start_folder(&self, folder_id: &str) -> Outcome<OpReport> {
        let affected = self
            .manager
            .start_folder_tasks(
                folder_id,
                self.state.script_sender.clone(),
                self.state.config.clone(),
            )
            .await;
        let saved = self.manager.save_to_store().await;
        Outcome {
            report: OpReport {
                affected,
                ..OpReport::default()
            },
            saved,
        }
    }

    /// Pauses every in-flight task of `folder_id`. Saves always.
    pub async fn stop_folder(&self, folder_id: &str) -> Outcome<OpReport> {
        let affected = self.manager.stop_folder_tasks(folder_id).await;
        let saved = self.manager.save_to_store().await;
        Outcome {
            report: OpReport {
                affected,
                ..OpReport::default()
            },
            saved,
        }
    }

    /// Removes every task of `folder_id` without history and without an undo
    /// batch. Saves always, so the tasks do not return after a crash.
    pub async fn delete_folder_tasks(&self, folder_id: &str) -> Outcome<OpReport> {
        let report = queue_ops::delete_folder_tasks(&self.manager, folder_id).await;
        let saved = self.manager.save_to_store().await;
        Outcome { report, saved }
    }

    /// Starts every Paused and Error task. Saves always.
    pub async fn resume_all(&self) -> Outcome<OpReport> {
        let affected = self
            .manager
            .resume_all(self.state.script_sender.clone(), self.state.config.clone())
            .await;
        if affected > 0 {
            tracing::info!("Resumed {} downloads", affected);
        }
        let saved = self.manager.save_to_store().await;
        Outcome {
            report: OpReport {
                affected,
                ..OpReport::default()
            },
            saved,
        }
    }

    /// Pauses every in-flight task. Saves always.
    pub async fn pause_all(&self) -> Outcome<OpReport> {
        let affected = self.manager.pause_all().await;
        if affected > 0 {
            tracing::info!("Paused {} downloads", affected);
        }
        let saved = self.manager.save_to_store().await;
        Outcome {
            report: OpReport {
                affected,
                ..OpReport::default()
            },
            saved,
        }
    }

    /// Clears the history. Nothing is saved: the queue file holds no history.
    pub async fn clear_history(&self) {
        self.manager.clear_history().await;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::{Config, Folder};
    use crate::download::enqueue::{EnqueueOptions, build_task};
    use crate::download::manager::ManagerSettings;
    use crate::download::manager::test_support::TestEnv;
    use crate::download::store;

    const FOLDER: &str = "downloads";

    /// A session over a temporary config directory whose folder does not
    /// auto-start, so nothing here spawns a download.
    async fn session(env: &TestEnv) -> Session {
        let mut config = Config::default();
        let folder = Folder {
            name: FOLDER.to_string(),
            auto_start_downloads: false,
            ..Folder::default()
        };
        config.folders.insert(FOLDER.to_string(), folder);
        let state = env.app_state(config);
        let manager = DownloadManager::new(
            env.dir.clone(),
            state.save_lock.clone(),
            ManagerSettings::default(),
        )
        .unwrap();
        Session::new(state, manager)
    }

    async fn tasks(session: &Session, count: usize) -> Vec<DownloadTask> {
        let config = session.state.config.read().await.clone();
        (0..count)
            .map(|i| {
                build_task(
                    &format!("https://example.com/{i}.bin"),
                    FOLDER,
                    &config,
                    &EnqueueOptions::default(),
                )
            })
            .collect()
    }

    #[tokio::test]
    async fn undo_restores_the_newest_batch_first() {
        let env = TestEnv::new();
        let session = session(&env).await;
        let tasks = tasks(&session, 2).await;
        let (first, second) = (tasks[0].id, tasks[1].id);
        for task in tasks {
            session.manager.add_download(task).await;
        }

        session.delete(&[first]).await.into_result().unwrap();
        session.delete(&[second]).await.into_result().unwrap();
        assert_eq!(session.undo_len(), 2);

        session.undo_delete().await.into_result().unwrap();
        assert!(session.manager.get_by_id(second).await.is_some());
        assert!(session.manager.get_by_id(first).await.is_none());

        session.undo_delete().await.into_result().unwrap();
        assert!(session.manager.get_by_id(first).await.is_some());
        assert_eq!(session.undo_len(), 0);
        assert!(session.undo_delete().await.into_result().unwrap().is_none());
    }

    #[tokio::test]
    async fn a_batch_over_the_limit_drops_the_oldest() {
        let env = TestEnv::new();
        let session = session(&env).await;
        let tasks = tasks(&session, MAX_UNDO_BATCHES + 1).await;
        let ids: Vec<Uuid> = tasks.iter().map(|t| t.id).collect();
        for task in tasks {
            session.manager.add_download(task).await;
        }

        for id in &ids {
            session.delete(&[*id]).await.into_result().unwrap();
        }
        assert_eq!(session.undo_len(), MAX_UNDO_BATCHES);
        while session.undo_len() > 0 {
            session.undo_delete().await.into_result().unwrap();
        }

        assert!(session.manager.get_by_id(ids[0]).await.is_none());
        for id in &ids[1..] {
            assert!(session.manager.get_by_id(*id).await.is_some());
        }
    }

    #[tokio::test]
    async fn deleting_the_tasks_of_a_folder_removes_them_from_the_queue_file() {
        let env = TestEnv::new();
        let session = session(&env).await;
        let tasks = tasks(&session, 2).await;
        store::save(&env.dir, &tasks).unwrap();
        session.manager.load_from_store().await.unwrap();
        assert_eq!(store::load(&env.dir).unwrap().len(), 2);

        let outcome = session.delete_folder_tasks(FOLDER).await;

        assert_eq!(outcome.report.affected, 2);
        outcome.saved.unwrap();
        assert!(store::load(&env.dir).unwrap().is_empty());
    }
}
