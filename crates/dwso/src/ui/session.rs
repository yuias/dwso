//! What a front end does to the queue, in one place: run the operation, keep
//! the undo stack, and save. A front end turns its input into calls on a
//! [`Session`] and turns the returned reports into its own messages; it holds
//! no queue logic itself.

use crate::app::config::Config;
use crate::app::state::AppState;
use crate::download::enqueue::EnqueueOptions;
use crate::download::http_client::{DownloadInfo, HttpClient, HttpOptions};
use crate::download::manager::{DownloadManager, TaskBusy};
use crate::download::task::DownloadTask;
use crate::host::update_config_with;
use crate::script::loader::scan_script_files;
use crate::ui::commands::{Command, CommandError, CommandResponse, handle_command};
use crate::ui::intent::Reorder;
use crate::ui::item_edit::{ItemEditReport, ItemEditorState, apply_item_edit};
use crate::ui::queue_ops::{self, AddRequest, OpReport};
use crate::ui::settings_diff::{
    SettingsError, SettingsTarget, apply_command, check_final_names, settings_commands, target_of,
    validation_target,
};
use crate::ui::settings_fields::ApplicationSettingsField;
use crate::util::i18n;
use crate::util::url_expansion::expand_url;
use crate::util::url_input::MAX_URLS_PER_REGISTRATION;
use anyhow::Result;
use std::collections::{HashMap, HashSet};
use std::sync::{Arc, Mutex};
use uuid::Uuid;

/// How many delete batches are kept for undo.
pub const MAX_UNDO_BATCHES: usize = 10;

/// What an operation did, and whether the queue was written afterwards.
///
/// The queue has already changed in memory when the save fails, so the report
/// is kept next to the save result instead of being lost with an `Err`. For the
/// same reason `AppState::changed` is signalled whether or not the save worked.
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

/// What became of the URLs given to [`Session::add`] or
/// [`Session::register_urls`].
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct AddSummary {
    pub added: usize,
    /// Refused because the folder prevents duplicate URLs.
    pub duplicates: usize,
    /// URLs with an invalid or too large range; they add nothing.
    pub invalid_ranges: usize,
    /// Start failures of added downloads; those stay queued as Pending.
    pub start_errors: Vec<String>,
    /// URLs beyond [`MAX_URLS_PER_REGISTRATION`] were left out.
    pub truncated: bool,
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

    /// Tells the front end to rebuild its view. Called after the save, once the
    /// queue, the history or the undo stack has changed in memory.
    fn changed(&self) {
        self.state.changed.notify_one();
    }

    /// Adds each URL as it is written to `folder_id`, with `referrer` unless it
    /// is blank, and starts it if the folder auto-starts. Saves once if
    /// anything was added. An unknown folder is refused, because no list would
    /// show its queue.
    pub async fn add(
        &self,
        urls: &[String],
        referrer: &str,
        folder_id: &str,
    ) -> Result<Outcome<AddSummary>, CommandError> {
        if !self
            .state
            .config
            .read()
            .await
            .folders
            .contains_key(folder_id)
        {
            return Err(CommandError::FolderNotFound {
                folder: folder_id.to_string(),
            });
        }
        let report = queue_ops::add_urls(
            &self.manager,
            &self.state,
            AddRequest {
                urls: urls
                    .iter()
                    .take(MAX_URLS_PER_REGISTRATION)
                    .cloned()
                    .collect(),
                folder_id: folder_id.to_string(),
                options: EnqueueOptions {
                    referrer: non_blank(referrer).map(str::to_string),
                    ..EnqueueOptions::default()
                },
                immediate: false,
            },
        )
        .await;
        let saved = self.save_if(!report.added.is_empty()).await;
        if !report.added.is_empty() {
            self.changed();
        }
        Ok(Outcome {
            report: AddSummary {
                added: report.added.len(),
                duplicates: report.duplicates,
                invalid_ranges: 0,
                start_errors: report.start_errors,
                truncated: urls.len() > MAX_URLS_PER_REGISTRATION,
            },
            saved,
        })
    }

    /// Adds pasted or dropped URLs to `folder_id`, expanding ranges such as
    /// `[1-10]`.
    pub async fn register_urls(
        &self,
        urls: &[String],
        folder_id: &str,
    ) -> Result<Outcome<AddSummary>, CommandError> {
        let mut expanded = Vec::new();
        let mut invalid_ranges = 0;
        for url in urls {
            let urls = expand_url(url);
            if urls.is_empty() {
                invalid_ranges += 1;
            } else if expanded.len() <= MAX_URLS_PER_REGISTRATION {
                // Past the limit only the invalid ranges are still counted;
                // `add` cuts the list and reports it.
                expanded.extend(urls);
            }
        }
        let mut outcome = self.add(&expanded, "", folder_id).await?;
        outcome.report.invalid_ranges = invalid_ranges;
        Ok(outcome)
    }

    /// Asks the server about `url` without downloading it. `referrer` is sent
    /// unless it is blank, for servers that check it. Any HTTP status gives
    /// `Ok`; an error means the request could not be built or sent.
    pub async fn preview(&self, url: &str, referrer: &str) -> Result<DownloadInfo> {
        let (user_agent, options) = {
            let config = self.state.config.read().await;
            (
                config.download.user_agent.clone(),
                HttpOptions::from_network(&config.network),
            )
        };
        let client = HttpClient::new(&options)?;
        let headers =
            HttpClient::build_headers(Some(&user_agent), non_blank(referrer), &HashMap::new())?;
        client.get_info(url, &headers).await
    }

    /// Starts or pauses `targets`, decided by `reference` (see
    /// [`queue_ops::toggle_tasks`]). Saves whenever there was a target: a
    /// refused start writes a log line into the task without being counted.
    pub async fn toggle(&self, reference: Option<Uuid>, targets: &[Uuid]) -> Outcome<OpReport> {
        let report = queue_ops::toggle_tasks(&self.manager, &self.state, reference, targets).await;
        let saved = self.save_if(!targets.is_empty()).await;
        if !targets.is_empty() {
            self.changed();
        }
        Outcome { report, saved }
    }

    /// Starts the targets that are in Error. Saves whenever there was a target,
    /// for the same reason as [`Session::toggle`].
    pub async fn retry(&self, targets: &[Uuid]) -> Outcome<OpReport> {
        let report = queue_ops::retry_tasks(&self.manager, &self.state, targets).await;
        let saved = self.save_if(!targets.is_empty()).await;
        if !targets.is_empty() {
            self.changed();
        }
        Outcome { report, saved }
    }

    fn push_undo(&self, batch: Vec<DownloadTask>) {
        if batch.is_empty() {
            return;
        }
        let mut undo = self.undo.lock().unwrap();
        undo.push(batch);
        let overflow = undo.len().saturating_sub(MAX_UNDO_BATCHES);
        undo.drain(..overflow);
    }

    /// Removes `targets` as one batch that [`Session::undo_delete`] restores.
    pub async fn delete(&self, targets: &[Uuid]) -> Outcome<OpReport> {
        let (batch, report) = queue_ops::delete_tasks(&self.manager, targets).await;
        self.push_undo(batch);
        let saved = self.save_if(!targets.is_empty()).await;
        if !targets.is_empty() {
            self.changed();
        }
        Outcome { report, saved }
    }

    /// Restores the newest deleted batch. `None`: there was nothing to undo.
    /// `affected` counts the tasks added again and `refused` those that were
    /// not, because the queue holds the same URL.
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
        // The undo stack is shorter even when every task was refused.
        self.changed();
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
        if report.affected > 0 {
            self.changed();
        }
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
        if report.changed > 0 {
            self.changed();
        }
        Outcome { report, saved }
    }

    /// Starts every waiting task of `folder_id`. `affected` counts the started
    /// ones and `failed` the refused starts. Saves always, like
    /// [`Session::toggle`].
    pub async fn start_folder(&self, folder_id: &str) -> Outcome<OpReport> {
        let counts = self
            .manager
            .start_folder_tasks(
                folder_id,
                self.state.script_sender.clone(),
                self.state.config.clone(),
            )
            .await;
        let saved = self.manager.save_to_store().await;
        self.changed();
        Outcome {
            report: OpReport {
                affected: counts.started,
                failed: counts.refused,
                ..OpReport::default()
            },
            saved,
        }
    }

    /// Pauses every in-flight task of `folder_id`. `busy` counts the tasks
    /// that could not be paused in time. Saves always.
    pub async fn stop_folder(&self, folder_id: &str) -> Outcome<OpReport> {
        let counts = self.manager.pause_in_flight(Some(folder_id)).await;
        let saved = self.manager.save_to_store().await;
        self.changed();
        Outcome {
            report: OpReport {
                affected: counts.paused,
                busy: counts.gave_up,
                ..OpReport::default()
            },
            saved,
        }
    }

    /// Removes every task of `folder_id` as one batch that
    /// [`Session::undo_delete`] restores. Saves always, so the tasks do not
    /// return after a crash.
    pub async fn delete_folder_tasks(&self, folder_id: &str) -> Outcome<OpReport> {
        let (batch, report) = queue_ops::delete_folder_tasks(&self.manager, folder_id).await;
        self.push_undo(batch);
        let saved = self.manager.save_to_store().await;
        self.changed();
        Outcome { report, saved }
    }

    /// Deletes `folder_id` and its downloads. The downloads are removed first,
    /// as one batch like [`Session::delete_folder_tasks`], and the folder
    /// follows. The default folder and an unknown one are refused before
    /// anything is touched. A download that cannot be removed because another
    /// operation holds it keeps the folder (`FolderBusy`); the others are
    /// already deleted and can be undone. The report is the error in those
    /// cases, and `saved` is the result of the save that followed whatever
    /// was deleted.
    pub async fn delete_folder(&self, folder_id: &str) -> Outcome<Result<OpReport, CommandError>> {
        {
            let config = self.state.config.read().await;
            let refusal = if config.is_default_folder(folder_id) {
                Some(CommandError::DefaultFolderDelete)
            } else if !config.folders.contains_key(folder_id) {
                Some(CommandError::FolderNotFound {
                    folder: folder_id.to_string(),
                })
            } else {
                None
            };
            if let Some(error) = refusal {
                return Outcome {
                    report: Err(error),
                    saved: Ok(()),
                };
            }
        }

        let (mut batch, mut report) =
            queue_ops::delete_folder_tasks(&self.manager, folder_id).await;
        let result = if report.busy > 0 {
            Err(CommandError::FolderBusy { count: report.busy })
        } else {
            let response = handle_command(
                Command::DeleteFolder {
                    folder_id: folder_id.to_string(),
                },
                self.state.clone(),
                self.manager.clone(),
            )
            .await;
            match response {
                CommandResponse::Error(e) => Err(e),
                CommandResponse::Success { .. } => Ok(()),
            }
        };
        if result.is_ok() {
            // A download added between the removal above and the removal of
            // the folder would stay in the queue where no list shows it.
            let (late, late_report) =
                queue_ops::delete_folder_tasks(&self.manager, folder_id).await;
            if late_report.busy > 0 {
                tracing::warn!(
                    "{} download(s) added to the deleted folder '{}' could not be removed",
                    late_report.busy,
                    folder_id
                );
            }
            batch.extend(late);
            report.affected += late_report.affected;
        }
        self.push_undo(batch);
        let saved = self.save_if(report.affected > 0).await;
        // Also when the folder was refused: its tasks may be deleted already.
        self.changed();
        Outcome {
            report: result.map(|()| report),
            saved,
        }
    }

    /// Starts every Paused and Error task. `failed` counts the refused starts.
    /// Saves always.
    pub async fn resume_all(&self) -> Outcome<OpReport> {
        let counts = self
            .manager
            .resume_all(self.state.script_sender.clone(), self.state.config.clone())
            .await;
        if counts.started > 0 {
            tracing::info!("Resumed {} downloads", counts.started);
        }
        let saved = self.manager.save_to_store().await;
        self.changed();
        Outcome {
            report: OpReport {
                affected: counts.started,
                failed: counts.refused,
                ..OpReport::default()
            },
            saved,
        }
    }

    /// Pauses every in-flight task. `busy` counts the tasks that could not be
    /// paused in time. Saves always.
    pub async fn pause_all(&self) -> Outcome<OpReport> {
        let counts = self.manager.pause_in_flight(None).await;
        if counts.paused > 0 {
            tracing::info!("Paused {} downloads", counts.paused);
        }
        let saved = self.manager.save_to_store().await;
        self.changed();
        Outcome {
            report: OpReport {
                affected: counts.paused,
                busy: counts.gave_up,
                ..OpReport::default()
            },
            saved,
        }
    }

    /// The names of the script files, sorted. A relative script directory is
    /// below the config directory, as for the script engine.
    pub async fn script_files(&self) -> Vec<String> {
        let dir = self
            .state
            .config_dir
            .resolve_relative(&self.state.config.read().await.scripts.directory);
        scan_script_files(&dir)
    }

    /// Applies the differences between `original`, the config that the settings
    /// dialog opened with, and `draft` to the current config. All of them are
    /// one edit with one validation, so a draft that is valid as a whole is
    /// never refused because of the order of its changes, and what changed in
    /// the config since the dialog opened (a `config set`, the browser
    /// extension, a folder created or deleted) is kept. A refused draft changes
    /// nothing: not the config in memory or in the file, not the limits of the
    /// running engine, not the language.
    ///
    /// `Ok` lists the changed fields that only take effect after a restart.
    /// A folder that the draft changed and that was deleted since is refused
    /// as not found.
    pub async fn apply_settings(
        &self,
        original: &Config,
        draft: &Config,
    ) -> Result<Vec<ApplicationSettingsField>, SettingsError> {
        let commands = settings_commands(original, draft);
        if commands.is_empty() {
            return Ok(Vec::new());
        }
        update_config_with(
            &self.state,
            &self.manager,
            |config| {
                for command in &commands {
                    apply_command(config, original, command)?;
                }
                check_final_names(config, &commands)?;
                // `update_config_with` validates too, but hands out only the
                // text of the errors, and the field to blame needs their type.
                config.validate().map_err(|errors| SettingsError {
                    target: errors
                        .first()
                        .and_then(|first| validation_target(first, &commands)),
                    error: CommandError::ValidationFailed {
                        error: errors
                            .iter()
                            .map(ToString::to_string)
                            .collect::<Vec<_>>()
                            .join(", "),
                    },
                })
            },
            |error| SettingsError {
                error: CommandError::ValidationFailed { error },
                target: None,
            },
            |error| SettingsError {
                error: CommandError::SaveConfig { error },
                target: None,
            },
        )
        .await?;

        if let Some(Command::UpdateLanguage { value }) = commands
            .iter()
            .find(|command| matches!(command, Command::UpdateLanguage { .. }))
        {
            i18n::init(value, Some(&self.state.config_dir.locales_dir()));
            // The save signalled before the switch, so a snapshot taken then
            // still holds the old translator.
            self.changed();
        }
        Ok(commands
            .iter()
            .filter_map(|command| match target_of(command) {
                Some(SettingsTarget::App(field)) if field.requires_restart() => Some(field),
                _ => None,
            })
            .collect())
    }

    /// Clears the history. Nothing is saved: the queue file holds no history.
    pub async fn clear_history(&self) {
        self.manager.clear_history().await;
        self.changed();
    }

    /// Moves `targets` within their folder's queue, which is also the order of
    /// the line for download slots. The targets keep their queue order among
    /// themselves. `Up` and `Down` move each by one row; a target that cannot
    /// (at the end, or behind a target that stays) stays. `Top` and `Bottom`
    /// move them as a block. `affected` counts the targets whose row changed.
    /// Ids that are not in a queue are ignored. Saves if any row moved.
    pub async fn reorder(&self, targets: &[Uuid], to: Reorder) -> Outcome<OpReport> {
        let wanted: HashSet<Uuid> = targets.iter().copied().collect();
        let mut by_folder: HashMap<String, Vec<(Uuid, bool)>> = HashMap::new();
        for task in self.manager.get_all_downloads().await {
            by_folder
                .entry(task.folder_id)
                .or_default()
                .push((task.id, wanted.contains(&task.id)));
        }

        let mut affected = 0;
        for rows in by_folder.values().filter(|rows| rows.iter().any(|r| r.1)) {
            affected += self.reorder_folder(rows, to).await;
        }
        let saved = self.save_if(affected > 0).await;
        if affected > 0 {
            self.changed();
        }
        Outcome {
            report: OpReport {
                affected,
                ..OpReport::default()
            },
            saved,
        }
    }

    /// Reorders one folder given as `(id, is target)` in queue order. The moves
    /// are computed on a copy first, so that a target that stays is not moved
    /// and the count is exact. The manager then makes the same moves, one by
    /// one in the same order.
    async fn reorder_folder(&self, rows: &[(Uuid, bool)], to: Reorder) -> usize {
        let mut order = rows.to_vec();
        // The manager call for each move, in the order they must run.
        enum Step {
            Before(Uuid),
            Top,
            Bottom,
        }
        let mut moves: Vec<(Uuid, Step)> = Vec::new();
        match to {
            Reorder::Up => {
                for i in 1..order.len() {
                    if order[i].1 && !order[i - 1].1 {
                        moves.push((order[i].0, Step::Before(order[i - 1].0)));
                        order.swap(i - 1, i);
                    }
                }
            }
            Reorder::Down => {
                for i in (0..order.len().saturating_sub(1)).rev() {
                    if order[i].1 && !order[i + 1].1 {
                        // Before the row after the one it passes, or the end.
                        let step = match order.get(i + 2) {
                            Some(next) => Step::Before(next.0),
                            None => Step::Bottom,
                        };
                        moves.push((order[i].0, step));
                        order.swap(i, i + 1);
                    }
                }
            }
            Reorder::Top => {
                order.sort_by_key(|r| !r.1);
                // Last target first, so each goes in front of the earlier ones.
                moves = rows
                    .iter()
                    .rev()
                    .filter(|r| r.1)
                    .map(|r| (r.0, Step::Top))
                    .collect();
            }
            Reorder::Bottom => {
                order.sort_by_key(|r| r.1);
                moves = rows
                    .iter()
                    .filter(|r| r.1)
                    .map(|r| (r.0, Step::Bottom))
                    .collect();
            }
        }
        let new_index: HashMap<Uuid, usize> = order
            .iter()
            .enumerate()
            .map(|(index, row)| (row.0, index))
            .collect();
        let moved = rows
            .iter()
            .enumerate()
            .filter(|(index, row)| row.1 && new_index[&row.0] != *index)
            .count();
        if moved == 0 {
            return 0;
        }
        for (id, step) in moves {
            // A row that was deleted meanwhile is not an error of the others.
            let result = match step {
                Step::Before(before) => self.manager.move_before(id, before).await,
                Step::Top => self.manager.move_to_top(id).await,
                Step::Bottom => self.manager.move_to_bottom(id).await,
            };
            if let Err(e) = result {
                tracing::warn!("Failed to move {id}: {e}");
            }
        }
        moved
    }
}

/// `text` without surrounding whitespace, or `None` if nothing is left.
fn non_blank(text: &str) -> Option<&str> {
    Some(text.trim()).filter(|t| !t.is_empty())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::{Config, DEFAULT_FOLDER_NAME, Folder, Gui};
    use crate::download::enqueue::{EnqueueOptions, build_task};
    use crate::download::manager::ManagerSettings;
    use crate::download::manager::test_support::TestEnv;
    use crate::download::store;
    use crate::download::task::DownloadStatus;
    use futures_util::FutureExt;

    const FOLDER: &str = "downloads";
    const DEFAULT_KEY: &str = "default_key";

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
        // The default folder is found by its name, not by the key "default".
        config.folders.insert(
            DEFAULT_KEY.to_string(),
            Folder {
                name: DEFAULT_FOLDER_NAME.to_string(),
                auto_start_downloads: false,
                ..Folder::default()
            },
        );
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

    #[tokio::test]
    async fn deleting_a_folder_deletes_its_tasks_as_one_undoable_batch() {
        let env = TestEnv::new();
        let session = session(&env).await;
        let tasks = tasks(&session, 2).await;
        let ids: Vec<Uuid> = tasks.iter().map(|t| t.id).collect();
        let save_path = tasks[0].save_path.clone();
        for task in tasks {
            session.manager.add_download(task).await;
        }

        let outcome = session.delete_folder(FOLDER).await;

        assert_eq!(outcome.report.unwrap().affected, 2);
        outcome.saved.unwrap();
        assert!(
            session
                .manager
                .get_folder_downloads(FOLDER)
                .await
                .is_empty()
        );
        assert!(store::load(&env.dir).unwrap().is_empty());
        assert!(
            !session
                .state
                .config
                .read()
                .await
                .folders
                .contains_key(FOLDER)
        );
        for id in &ids {
            let entry = session.manager.get_history_item(*id).await.unwrap();
            assert_eq!(entry.status, DownloadStatus::Deleted);
        }
        assert_eq!(session.undo_len(), 1);

        // The folder is gone, so the whole batch lands in the default folder.
        session.undo_delete().await.into_result().unwrap();
        let in_default = session.manager.get_folder_downloads(DEFAULT_KEY).await;
        assert_eq!(in_default.len(), 2);
        assert!(in_default.iter().all(|t| t.save_path == save_path));
        assert_eq!(session.manager.history_len().await, 0);
        assert_eq!(store::load(&env.dir).unwrap().len(), 2);
    }

    #[tokio::test]
    async fn a_busy_task_keeps_the_folder_and_the_others_are_deleted() {
        let env = TestEnv::new();
        let mut session = session(&env).await;
        session
            .manager
            .set_claim_wait_budget(std::time::Duration::from_millis(100));
        let tasks = tasks(&session, 2).await;
        let (busy, other) = (tasks[0].id, tasks[1].id);
        for task in tasks {
            session.manager.add_download(task).await;
        }

        let claim = session.manager.hold_claim_for_test(busy);
        let result = session.delete_folder(FOLDER).await;
        drop(claim);

        assert!(matches!(
            result.report.err(),
            Some(CommandError::FolderBusy { count: 1 })
        ));
        assert!(
            session
                .state
                .config
                .read()
                .await
                .folders
                .contains_key(FOLDER)
        );
        assert!(session.manager.get_by_id(busy).await.is_some());
        assert!(session.manager.get_by_id(other).await.is_none());
        assert_eq!(store::load(&env.dir).unwrap().len(), 1);
        session.undo_delete().await.into_result().unwrap();
        assert!(session.manager.get_by_id(other).await.is_some());
    }

    #[tokio::test]
    async fn a_failed_save_comes_with_the_result_of_a_folder_delete() {
        let env = TestEnv::new();
        let session = session(&env).await;
        let task = tasks(&session, 1).await.remove(0);
        session.manager.add_download(task).await;
        // A queue file that cannot be read is never overwritten.
        std::fs::write(env.dir.queue_file(), "not json").unwrap();
        assert!(store::load(&env.dir).is_err());

        let outcome = session.delete_folder(FOLDER).await;

        assert_eq!(outcome.report.unwrap().affected, 1);
        assert!(outcome.saved.is_err());
    }

    #[tokio::test]
    async fn the_default_and_an_unknown_folder_are_refused_before_any_task_is_removed() {
        let env = TestEnv::new();
        let session = session(&env).await;
        let task = tasks(&session, 1).await.remove(0);
        session.manager.add_download(task).await;

        let default = session.delete_folder(DEFAULT_KEY).await.report.err();
        let unknown = session.delete_folder("nope").await.report.err();

        assert!(matches!(default, Some(CommandError::DefaultFolderDelete)));
        assert!(matches!(unknown, Some(CommandError::FolderNotFound { .. })));
        assert_eq!(session.manager.get_folder_downloads(FOLDER).await.len(), 1);
        assert_eq!(session.undo_len(), 0);
    }

    fn urls(urls: &[&str]) -> Vec<String> {
        urls.iter().map(ToString::to_string).collect()
    }

    #[tokio::test]
    async fn add_sets_the_referrer_counts_duplicates_and_saves() {
        let env = TestEnv::new();
        let session = session(&env).await;
        session
            .state
            .config
            .write()
            .await
            .folders
            .get_mut(FOLDER)
            .unwrap()
            .prevent_duplicate_url = true;

        let outcome = session
            .add(
                // Not expanded: `add` takes URLs literally.
                &urls(&["https://example.com/a[1-2].zip"; 2]),
                " https://example.com/page ",
                FOLDER,
            )
            .await
            .unwrap();

        outcome.saved.unwrap();
        assert_eq!(
            outcome.report,
            AddSummary {
                added: 1,
                duplicates: 1,
                ..AddSummary::default()
            }
        );
        let saved = store::load(&env.dir).unwrap();
        assert_eq!(saved.len(), 1);
        assert_eq!(saved[0].url, "https://example.com/a[1-2].zip");
        assert_eq!(
            saved[0].headers.get("Referer").map(String::as_str),
            Some("https://example.com/page")
        );
        assert_eq!(non_blank("  "), None);
    }

    #[tokio::test]
    async fn register_counts_invalid_ranges_and_cuts_at_the_limit() {
        let env = TestEnv::new();
        let session = session(&env).await;

        let outcome = session
            .register_urls(
                &urls(&[
                    "https://example.com/a[1-600].zip",
                    "https://example.com/b[1-600].zip",
                    "https://example.com/c[5-1].zip",
                ]),
                FOLDER,
            )
            .await
            .unwrap();

        assert_eq!(
            outcome.report,
            AddSummary {
                added: MAX_URLS_PER_REGISTRATION,
                invalid_ranges: 1,
                truncated: true,
                ..AddSummary::default()
            }
        );
    }

    #[tokio::test]
    async fn an_unknown_folder_is_refused_and_nothing_is_added() {
        let env = TestEnv::new();
        let session = session(&env).await;

        let result = session
            .register_urls(&urls(&["https://example.com/a.zip"]), "deleted")
            .await;

        assert!(matches!(
            result.err(),
            Some(CommandError::FolderNotFound { folder }) if folder == "deleted"
        ));
        assert!(session.manager.get_all_downloads().await.is_empty());
    }

    /// Whether `changed` holds a permit; asking takes it.
    fn take_changed(session: &Session) -> bool {
        session.state.changed.notified().now_or_never().is_some()
    }

    async fn queue_order(session: &Session) -> Vec<Uuid> {
        let tasks = session.manager.get_folder_downloads(FOLDER).await;
        tasks.iter().map(|t| t.id).collect()
    }

    #[tokio::test]
    async fn reorder_moves_one_row_or_several_and_keeps_the_order_on_disk() {
        // The queue is [0, 1, 2, 3, 4]; each case is the targets, the move,
        // the queue after it, and how many rows moved.
        let cases: &[(&[usize], Reorder, &[usize], usize)] = &[
            (&[2], Reorder::Up, &[0, 2, 1, 3, 4], 1),
            (&[2], Reorder::Down, &[0, 1, 3, 2, 4], 1),
            (&[2], Reorder::Top, &[2, 0, 1, 3, 4], 1),
            (&[2], Reorder::Bottom, &[0, 1, 3, 4, 2], 1),
            (&[1, 3], Reorder::Up, &[1, 0, 3, 2, 4], 2),
            (&[1, 3], Reorder::Down, &[0, 2, 1, 4, 3], 2),
            (&[1, 3], Reorder::Top, &[1, 3, 0, 2, 4], 2),
            (&[3, 1], Reorder::Bottom, &[0, 2, 4, 1, 3], 2),
            // A block moves as one: the row it passes goes to its other end.
            (&[1, 2], Reorder::Up, &[1, 2, 0, 3, 4], 2),
            (&[1, 2], Reorder::Down, &[0, 3, 1, 2, 4], 2),
            // At the end already, or behind a target that cannot move.
            (&[0], Reorder::Up, &[0, 1, 2, 3, 4], 0),
            (&[0, 1], Reorder::Up, &[0, 1, 2, 3, 4], 0),
            (&[4], Reorder::Down, &[0, 1, 2, 3, 4], 0),
            (&[0, 1], Reorder::Top, &[0, 1, 2, 3, 4], 0),
            (&[3, 4], Reorder::Bottom, &[0, 1, 2, 3, 4], 0),
            (&[0, 2], Reorder::Up, &[0, 2, 1, 3, 4], 1),
            (&[2, 4], Reorder::Down, &[0, 1, 3, 2, 4], 1),
        ];
        for (targets, to, expected, moved) in cases {
            let env = TestEnv::new();
            let session = session(&env).await;
            let tasks = tasks(&session, 5).await;
            let ids: Vec<Uuid> = tasks.iter().map(|t| t.id).collect();
            for task in tasks {
                session.manager.add_download(task).await;
            }
            let _ = take_changed(&session);

            let mut wanted: Vec<Uuid> = targets.iter().map(|&i| ids[i]).collect();
            // Ids that are in no queue are ignored.
            wanted.push(Uuid::new_v4());
            let outcome = session.reorder(&wanted, *to).await;

            let case = format!("{targets:?} {to:?}");
            outcome.saved.as_ref().unwrap();
            assert_eq!(outcome.report.affected, *moved, "{case}");
            let expected: Vec<Uuid> = expected.iter().map(|&i| ids[i]).collect();
            assert_eq!(queue_order(&session).await, expected, "{case}");
            assert_eq!(take_changed(&session), *moved > 0, "{case}");
            if *moved > 0 {
                let saved: Vec<Uuid> = store::load(&env.dir)
                    .unwrap()
                    .iter()
                    .map(|t| t.id)
                    .collect();
                assert_eq!(saved, expected, "{case}");
            } else {
                assert!(!env.dir.queue_file().exists(), "{case}");
            }
        }
    }

    #[tokio::test]
    async fn the_front_end_is_signalled_also_when_the_save_fails() {
        let env = TestEnv::new();
        let session = session(&env).await;
        let task = tasks(&session, 1).await.remove(0);
        let id = task.id;
        session.manager.add_download(task).await;
        assert!(!take_changed(&session));

        // A queue file that cannot be read is never overwritten.
        std::fs::write(env.dir.queue_file(), "not json").unwrap();
        assert!(store::load(&env.dir).is_err());
        let outcome = session.delete(&[id]).await;

        assert!(outcome.saved.is_err());
        assert!(session.manager.get_by_id(id).await.is_none());
        assert!(take_changed(&session));

        // The undo stack changes even when nothing is restored.
        let restored = session.undo_delete().await;
        assert!(restored.saved.is_err());
        assert!(take_changed(&session));

        session.clear_history().await;
        assert!(take_changed(&session));
    }

    #[tokio::test]
    async fn script_files_are_read_from_the_config_directory() {
        let env = TestEnv::new();
        let session = session(&env).await;
        let scripts = env.dir.path().join("scripts");
        std::fs::create_dir(&scripts).unwrap();
        std::fs::write(scripts.join("rename.js"), "").unwrap();

        assert_eq!(session.script_files().await, ["rename.js"]);
    }

    /// Restores the process-wide translator when dropped, so a failing
    /// assertion cannot leave Japanese selected for other tests.
    struct RestoreEnglish;

    impl Drop for RestoreEnglish {
        fn drop(&mut self) {
            i18n::init("en", None);
        }
    }

    /// A session whose config is saved and whose limits are 8 in total, 4 per
    /// folder and 2 folders, and a copy of that config.
    async fn limited_session(env: &TestEnv) -> (Session, Config) {
        let session = session(env).await;
        let config = {
            let mut config = session.state.config.write().await;
            config.download.max_concurrent = 8;
            config.download.max_concurrent_per_folder = Some(4);
            config.download.parallel_folder_count = Some(2);
            config.save(&env.dir).unwrap();
            session.manager.apply_limits(&config);
            config.clone()
        };
        (session, config)
    }

    #[tokio::test]
    async fn a_draft_is_applied_in_one_edit_that_single_commands_refuse() {
        let env = TestEnv::new();
        let (session, original) = limited_session(&env).await;

        // 4 in total with 4 per folder and 2 folders is not valid, so the
        // first of the three single commands is refused.
        let single = handle_command(
            Command::UpdateMaxConcurrent { value: 4 },
            session.state.clone(),
            session.manager.clone(),
        )
        .await;
        assert!(matches!(
            single,
            CommandResponse::Error(CommandError::ValidationFailed { .. })
        ));

        let mut draft = original.clone();
        draft.download.max_concurrent = 4;
        draft.download.max_concurrent_per_folder = Some(2);
        let _ = take_changed(&session);
        let restart = session.apply_settings(&original, &draft).await.unwrap();

        assert!(restart.is_empty());
        let limits = session.manager.limits();
        assert_eq!((limits.total, limits.per_folder), (4, 2));
        assert_eq!(limits.max_folders, Some(2));
        assert!(take_changed(&session));
        let saved = Config::load(&env.dir);
        assert_eq!(saved.download.max_concurrent, 4);
        assert_eq!(saved.download.max_concurrent_per_folder, Some(2));
    }

    #[tokio::test]
    #[serial_test::serial(i18n)]
    async fn a_refused_draft_changes_nothing_and_names_its_field() {
        let _restore = RestoreEnglish;
        i18n::init("en", None);
        let env = TestEnv::new();
        let (session, original) = limited_session(&env).await;
        let file_before = std::fs::read(env.dir.config_file()).unwrap();
        let limits_before = session.manager.limits();
        let _ = take_changed(&session);

        // The language and the limits would apply, but the name is taken.
        let mut draft = original.clone();
        draft.general.language = "ja".to_string();
        draft.download.max_concurrent = 20;
        draft.folders.get_mut(FOLDER).unwrap().name = DEFAULT_FOLDER_NAME.to_string();
        let refused = session.apply_settings(&original, &draft).await.unwrap_err();

        assert!(matches!(
            refused.error,
            CommandError::DuplicateFolderName { .. }
        ));
        assert_eq!(
            refused.target,
            Some(SettingsTarget::Folder(
                FOLDER.to_string(),
                crate::ui::settings_fields::SettingsField::FolderName
            ))
        );
        assert_eq!(*session.state.config.read().await, original);
        assert_eq!(std::fs::read(env.dir.config_file()).unwrap(), file_before);
        assert_eq!(session.manager.limits(), limits_before);
        assert_eq!(i18n::current().lang(), "en");
        assert!(!take_changed(&session));

        // 3 per folder with 2 folders does not fit in 3. All three limits
        // differ from the original, so the last of them is blamed.
        let mut opened = original.clone();
        opened.download.max_concurrent = 5;
        opened.download.max_concurrent_per_folder = Some(1);
        opened.download.parallel_folder_count = Some(1);
        let mut draft = original.clone();
        draft.download.max_concurrent = 3;
        draft.download.max_concurrent_per_folder = Some(3);
        let refused = session.apply_settings(&opened, &draft).await.unwrap_err();
        assert!(matches!(
            refused.error,
            CommandError::ValidationFailed { .. }
        ));
        assert_eq!(
            refused.target,
            Some(SettingsTarget::App(
                ApplicationSettingsField::MaxActiveFolders
            ))
        );
        assert_eq!(*session.state.config.read().await, original);
        assert_eq!(session.manager.limits(), limits_before);
    }

    #[tokio::test]
    #[serial_test::serial(i18n)]
    async fn what_changed_since_the_dialog_opened_is_kept() {
        let _restore = RestoreEnglish;
        i18n::init("en", None);
        let env = TestEnv::new();
        let (session, original) = limited_session(&env).await;

        // After the dialog opened: a `config set`-like edit of a setting that
        // the draft does not touch, and of the look of the window.
        for command in [
            Command::UpdateUserAgent {
                value: "Meanwhile/1".to_string(),
            },
            Command::UpdateGui {
                gui: Gui {
                    theme: "dark".to_string(),
                    ..Gui::default()
                },
            },
        ] {
            let response =
                handle_command(command, session.state.clone(), session.manager.clone()).await;
            assert!(matches!(response, CommandResponse::Success { .. }));
        }
        let _ = take_changed(&session);

        let mut draft = original.clone();
        draft.download.retry_count += 1;
        draft.general.language = "ja".to_string();
        draft.gui.font_size = 16;
        let restart = session.apply_settings(&original, &draft).await.unwrap();

        assert_eq!(restart, [ApplicationSettingsField::RetryCount]);
        let saved = Config::load(&env.dir);
        assert_eq!(saved.download.user_agent, "Meanwhile/1");
        assert_eq!(
            saved.download.retry_count,
            original.download.retry_count + 1
        );
        assert_eq!(
            (saved.gui.theme.as_str(), saved.gui.font_size),
            ("dark", 16)
        );
        assert_eq!(saved.general.language, "ja");
        let memory = session.state.config.read().await.clone();
        assert_eq!(memory.download, saved.download);
        assert_eq!(memory.gui, saved.gui);
        assert_eq!(i18n::current().lang(), "ja");
        assert!(take_changed(&session));

        // A folder that was deleted since is not found; nothing is applied.
        let gone = handle_command(
            Command::DeleteFolder {
                folder_id: FOLDER.to_string(),
            },
            session.state.clone(),
            session.manager.clone(),
        )
        .await;
        assert!(matches!(gone, CommandResponse::Success { .. }));
        let mut draft = original.clone();
        draft.folders.get_mut(FOLDER).unwrap().save_path = "elsewhere".into();
        let refused = session.apply_settings(&original, &draft).await.unwrap_err();
        assert!(matches!(refused.error, CommandError::FolderNotFound { .. }));
    }

    /// `limited_session` with three more folders: a, b and c, named Alpha,
    /// Beta and Gamma.
    async fn named_session(env: &TestEnv) -> (Session, Config) {
        let (session, _) = limited_session(env).await;
        let config = {
            let mut config = session.state.config.write().await;
            for (id, name) in [("a", "Alpha"), ("b", "Beta"), ("c", "Gamma")] {
                config.folders.insert(
                    id.to_string(),
                    Folder {
                        name: name.to_string(),
                        auto_start_downloads: false,
                        ..Folder::default()
                    },
                );
            }
            config.save(&env.dir).unwrap();
            config.clone()
        };
        (session, config)
    }

    fn name_folders(config: &mut Config, names: &[(&str, &str)]) {
        for (id, name) in names {
            config.folders.get_mut(*id).unwrap().name = name.to_string();
        }
    }

    /// Everything that a refused draft must leave as it was.
    struct Untouched {
        config: Config,
        file: Vec<u8>,
        limits: crate::download::slots::Limits,
    }

    impl Untouched {
        async fn of(session: &Session, env: &TestEnv) -> Self {
            Self {
                config: session.state.config.read().await.clone(),
                file: std::fs::read(env.dir.config_file()).unwrap(),
                limits: session.manager.limits(),
            }
        }

        async fn assert_same(&self, session: &Session, env: &TestEnv) {
            assert_eq!(*session.state.config.read().await, self.config);
            assert_eq!(std::fs::read(env.dir.config_file()).unwrap(), self.file);
            assert_eq!(session.manager.limits(), self.limits);
        }
    }

    #[tokio::test]
    async fn the_names_of_a_draft_are_checked_against_the_names_it_ends_with() {
        let env = TestEnv::new();
        let (session, original) = named_session(&env).await;

        // A chain: each takes the name that the next one gives up.
        let mut draft = original.clone();
        name_folders(&mut draft, &[("a", "Beta"), ("b", "Gamma"), ("c", "Delta")]);
        session.apply_settings(&original, &draft).await.unwrap();
        let saved = Config::load(&env.dir);
        let names: Vec<_> = ["a", "b", "c"]
            .map(|id| saved.folders[id].name.as_str())
            .into();
        assert_eq!(names, ["Beta", "Gamma", "Delta"]);

        // A swap.
        let original = session.state.config.read().await.clone();
        let mut draft = original.clone();
        name_folders(&mut draft, &[("a", "Gamma"), ("b", "Beta")]);
        session.apply_settings(&original, &draft).await.unwrap();
        let saved = Config::load(&env.dir);
        assert_eq!(
            (
                saved.folders["a"].name.as_str(),
                saved.folders["b"].name.as_str()
            ),
            ("Gamma", "Beta")
        );

        // A name that stays taken is refused with everything else of the
        // draft: not the config in memory, the file or the limits changes.
        let original = session.state.config.read().await.clone();
        let before = Untouched::of(&session, &env).await;
        let mut draft = original.clone();
        name_folders(&mut draft, &[("a", "Delta")]);
        draft.download.retry_count += 1;
        draft.download.max_concurrent = 9;
        let refused = session.apply_settings(&original, &draft).await.unwrap_err();
        assert!(
            matches!(&refused.error, CommandError::DuplicateFolderName { name } if name == "Delta"),
            "{refused:?}"
        );
        assert_eq!(
            refused.target,
            Some(SettingsTarget::Folder(
                "a".to_string(),
                crate::ui::settings_fields::SettingsField::FolderName
            ))
        );
        before.assert_same(&session, &env).await;
        // Two folders that end with the same new name.
        let mut draft = original.clone();
        name_folders(&mut draft, &[("a", "Same"), ("b", "Same")]);
        let refused = session.apply_settings(&original, &draft).await.unwrap_err();
        assert!(matches!(
            refused.error,
            CommandError::DuplicateFolderName { .. }
        ));
        before.assert_same(&session, &env).await;
        // The default folder keeps its name, and a name is not blank.
        let mut draft = original.clone();
        draft.folders.get_mut(DEFAULT_KEY).unwrap().name = "Renamed".to_string();
        let refused = session.apply_settings(&original, &draft).await.unwrap_err();
        assert!(matches!(refused.error, CommandError::DefaultFolderRename));
        let mut draft = original.clone();
        name_folders(&mut draft, &[("a", "  ")]);
        let refused = session.apply_settings(&original, &draft).await.unwrap_err();
        assert!(matches!(refused.error, CommandError::EmptyFolderName));
        before.assert_same(&session, &env).await;

        // A name that two folders had before the draft is no fault of a draft
        // that does not rename them.
        {
            let mut config = session.state.config.write().await;
            config.folders.get_mut("c").unwrap().name = "Gamma".to_string();
            config.folders.get_mut("b").unwrap().name = "Gamma".to_string();
        }
        let original = session.state.config.read().await.clone();
        let mut draft = original.clone();
        draft.download.retry_count += 1;
        name_folders(&mut draft, &[("a", "Epsilon")]);
        session.apply_settings(&original, &draft).await.unwrap();

        // One folder at a time, the command keeps its check.
        let single = handle_command(
            Command::UpdateFolderName {
                folder_id: "a".to_string(),
                value: "Gamma".to_string(),
            },
            session.state.clone(),
            session.manager.clone(),
        )
        .await;
        assert!(matches!(
            single,
            CommandResponse::Error(CommandError::DuplicateFolderName { .. })
        ));
    }

    #[tokio::test]
    async fn a_blank_save_path_in_a_draft_is_refused_at_its_field_and_changes_nothing() {
        let env = TestEnv::new();
        let (session, original) = named_session(&env).await;
        let before = Untouched::of(&session, &env).await;
        let mut draft = original.clone();
        draft.folders.get_mut("b").unwrap().save_path = "   ".into();
        draft.download.retry_count += 1;
        let refused = session.apply_settings(&original, &draft).await.unwrap_err();
        assert!(matches!(refused.error, CommandError::EmptyFolderSavePath));
        assert_eq!(
            refused.target,
            Some(SettingsTarget::Folder(
                "b".to_string(),
                crate::ui::settings_fields::SettingsField::FolderSavePath
            ))
        );
        before.assert_same(&session, &env).await;

        // A folder that has a blank path already is not refused while the
        // draft leaves the path alone.
        session
            .state
            .config
            .write()
            .await
            .folders
            .get_mut("b")
            .unwrap()
            .save_path = Default::default();
        let original = session.state.config.read().await.clone();
        let mut draft = original.clone();
        draft.download.retry_count += 1;
        name_folders(&mut draft, &[("b", "Bravo")]);
        session.apply_settings(&original, &draft).await.unwrap();
    }

    #[tokio::test]
    async fn the_policy_and_the_text_of_a_referrer_are_applied_as_the_draft_changed_them() {
        use crate::app::referrer::{Referrer, ReferrerPolicy};
        let _restore = RestoreEnglish;
        let env = TestEnv::new();
        let (session, _) = limited_session(&env).await;
        let set = |policy, custom: &str| Command::UpdateReferrer {
            referrer: Referrer {
                policy,
                custom: custom.to_string(),
            },
        };
        let send =
            |command| handle_command(command, session.state.clone(), session.manager.clone());
        send(set(ReferrerPolicy::Custom, "https://a.example/")).await;
        let original = session.state.config.read().await.clone();

        // After the dialog opened the policy was changed elsewhere; the draft
        // changed the text only.
        send(set(ReferrerPolicy::SameAsUrl, "https://a.example/")).await;
        let mut draft = original.clone();
        draft.download.referrer.custom = "https://b.example/".to_string();
        session.apply_settings(&original, &draft).await.unwrap();
        let referrer = session.state.config.read().await.download.referrer.clone();
        assert_eq!(
            (referrer.policy, referrer.custom.as_str()),
            (ReferrerPolicy::SameAsUrl, "https://b.example/")
        );

        // The other way round: the text was changed elsewhere, the draft took
        // another policy.
        let original = session.state.config.read().await.clone();
        send(set(ReferrerPolicy::SameAsUrl, "https://c.example/")).await;
        let mut draft = original.clone();
        draft.download.referrer.policy = ReferrerPolicy::Custom;
        session.apply_settings(&original, &draft).await.unwrap();
        let referrer = session.state.config.read().await.download.referrer.clone();
        assert_eq!(
            (referrer.policy, referrer.custom.as_str()),
            (ReferrerPolicy::Custom, "https://c.example/")
        );
    }
}
