//! A copy of everything the window draws, taken from the engine in one go. A
//! frame reads the last snapshot and never asks the engine, so it cannot wait
//! for a lock.

use crate::app::config::Gui;
use crate::download::task::{DownloadStatus, DownloadTask};
use crate::ui::session::Session;
use crate::util::i18n::{self, Translator};
use chrono::{DateTime, Utc};
use std::path::PathBuf;
use std::sync::Arc;
use uuid::Uuid;

/// One download in a list.
#[derive(Debug, Clone, PartialEq)]
pub struct Row {
    pub id: Uuid,
    pub url: String,
    pub name: String,
    /// The status of the engine; see [`Row::shown_status`] for the one to draw.
    pub status: DownloadStatus,
    /// Started, but without a slot: Downloading with `started_at` None.
    pub waiting: bool,
    /// Start/Pause would pause it. Also true between two attempts, where the
    /// status is Paused.
    pub in_flight: bool,
    pub size: Option<u64>,
    pub downloaded: u64,
    /// Bytes per second, the average since the last start.
    pub speed: Option<f64>,
    /// Seconds.
    pub remaining: Option<u64>,
    /// Seconds.
    pub elapsed: Option<u64>,
    pub retries: u32,
}

impl Row {
    /// The status to draw: a download that waits for a slot has the engine
    /// status Downloading, but the number of running downloads must not look
    /// larger than the limit.
    pub fn shown_status(&self) -> DownloadStatus {
        if self.waiting {
            DownloadStatus::Pending
        } else {
            self.status
        }
    }

    fn new(task: &DownloadTask, in_flight: bool, now: DateTime<Utc>) -> Self {
        let waiting = task.status == DownloadStatus::Downloading && task.started_at.is_none();
        let elapsed = match (task.status, task.started_at) {
            (DownloadStatus::Downloading, Some(started)) => Some(now - started),
            (DownloadStatus::Completed, Some(started)) => {
                task.completed_at.map(|end| end - started)
            }
            _ => None,
        };
        Self {
            id: task.id,
            url: task.url.clone(),
            name: task.filename.clone(),
            status: task.status,
            waiting,
            in_flight,
            size: task.size,
            downloaded: task.downloaded,
            speed: task.speed(),
            remaining: task.eta_seconds(),
            elapsed: elapsed.map(|span| span.num_seconds().max(0) as u64),
            retries: task.retry_count,
        }
    }
}

/// A folder of the tree with its downloads in queue order.
#[derive(Debug, Clone, PartialEq)]
pub struct FolderEntry {
    pub id: String,
    pub name: String,
    pub save_path: PathBuf,
    pub is_default: bool,
    pub rows: Vec<Row>,
}

/// The state of the engine at one moment.
#[derive(Clone)]
pub struct Snapshot {
    /// In the order of `Config::sorted_folder_entries`.
    pub folders: Vec<FolderEntry>,
    pub history: Vec<Row>,
    /// How many downloads may run at the same time.
    pub limit: usize,
    /// Some download has live work; a config reload is refused meanwhile.
    pub active: bool,
    pub undo_batches: usize,
    pub skip_preview: bool,
    /// The only task that carries its log.
    pub focused: Option<Arc<DownloadTask>>,
    /// The `[gui]` settings, so that a change from the command line or a
    /// reload reaches the window like any other.
    pub gui: Gui,
    pub translator: Arc<Translator>,
}

/// `Translator` has no equality, so the same instance counts as equal.
impl PartialEq for Snapshot {
    fn eq(&self, other: &Self) -> bool {
        self.folders == other.folders
            && self.history == other.history
            && self.limit == other.limit
            && self.active == other.active
            && self.undo_batches == other.undo_batches
            && self.skip_preview == other.skip_preview
            && self.focused == other.focused
            && self.gui == other.gui
            && Arc::ptr_eq(&self.translator, &other.translator)
    }
}

/// Reads the whole state. `focus` is the task whose log is wanted.
pub async fn collect(session: &Session, focus: Option<Uuid>) -> Snapshot {
    // Copy what is needed and release the config lock before the manager is
    // asked, so that a config change does not wait for the manager's locks.
    let (folders, skip_preview, gui) = {
        let config = session.state.config.read().await;
        let folders: Vec<_> = config
            .sorted_folder_entries()
            .into_iter()
            .map(|(id, name)| {
                let is_default = config.is_default_folder(&id);
                let save_path = config.folders[&id].save_path.clone();
                (id, name, save_path, is_default)
            })
            .collect();
        (
            folders,
            config.general.skip_download_preview,
            config.gui.clone(),
        )
    };

    let manager = &session.manager;
    // Read before the rows. The engine reports a download as Failed or
    // Completed before it releases its active entry, so rows read first and
    // `active` last could show a download as in flight with `active` false,
    // and nothing would rebuild after that. In this order such a snapshot is
    // `active`, and the periodic rebuild that follows corrects it.
    let active = manager.has_active_downloads().await;
    let now = Utc::now();
    let mut entries = Vec::with_capacity(folders.len());
    for (id, name, save_path, is_default) in folders {
        let tasks = manager.get_folder_downloads(&id).await;
        let mut rows = Vec::with_capacity(tasks.len());
        for task in &tasks {
            rows.push(Row::new(task, manager.task_in_flight(task).await, now));
        }
        entries.push(FolderEntry {
            id,
            name,
            save_path,
            is_default,
            rows,
        });
    }

    let mut history = Vec::new();
    for task in manager.get_history().await {
        history.push(Row::new(&task, manager.task_in_flight(&task).await, now));
    }

    let focused = match focus {
        Some(id) => match manager.get_by_id(id).await {
            Some(task) => Some(task),
            None => manager.get_history_item(id).await,
        },
        None => None,
    };

    Snapshot {
        folders: entries,
        history,
        limit: manager.limits().total,
        active,
        undo_batches: session.undo_len(),
        skip_preview,
        focused: focused.map(Arc::new),
        gui,
        translator: i18n::current(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::{Config, Folder};
    use crate::download::manager::test_support::TestEnv;
    use crate::download::manager::{DownloadManager, ManagerSettings};
    use chrono::Duration;

    fn folder(name: &str) -> Folder {
        Folder {
            name: name.to_string(),
            auto_start_downloads: false,
            ..Folder::default()
        }
    }

    fn task(folder_id: &str, name: &str, status: DownloadStatus) -> DownloadTask {
        let mut task = DownloadTask::new(format!("https://example.com/{name}"), PathBuf::from("."));
        task.folder_id = folder_id.to_string();
        task.filename = name.to_string();
        task.status = status;
        task
    }

    fn row<'a>(snapshot: &'a Snapshot, name: &str) -> &'a Row {
        snapshot
            .folders
            .iter()
            .flat_map(|f| &f.rows)
            .chain(&snapshot.history)
            .find(|r| r.name == name)
            .unwrap_or_else(|| panic!("no row {name}"))
    }

    #[tokio::test]
    async fn folders_follow_the_config_and_rows_the_queue() {
        let env = TestEnv::new();
        let mut config = Config::default();
        config.folders.clear();
        // Keys sort the other way round than the names, so the order shown
        // proves that names decide.
        config.folders.insert("k1".into(), folder("beta"));
        config.folders.insert("k2".into(), folder("alpha"));
        config.folders.insert("k3".into(), folder("default"));
        config.gui.theme = "dark".into();
        let state = env.app_state(config);
        let manager = DownloadManager::new(
            env.dir.clone(),
            state.save_lock.clone(),
            ManagerSettings::default(),
        )
        .unwrap();
        let session = Session::new(state, manager);

        for name in ["c.bin", "a.bin", "b.bin"] {
            session
                .manager
                .add_download(task("k2", name, DownloadStatus::Pending))
                .await;
        }
        session
            .manager
            .add_download(task("gone", "lost.bin", DownloadStatus::Pending))
            .await;
        let mut done = task("k1", "old.bin", DownloadStatus::Completed);
        done.logs.clear();
        done.log_info("finished".to_string());
        let done_id = done.id;
        session.manager.add_to_history(done).await;

        let snapshot = collect(&session, Some(done_id)).await;

        let order: Vec<_> = snapshot.folders.iter().map(|f| f.name.as_str()).collect();
        assert_eq!(order, ["alpha", "beta", "default"]);
        assert!(snapshot.folders[2].is_default && !snapshot.folders[0].is_default);
        let names: Vec<_> = snapshot.folders[0]
            .rows
            .iter()
            .map(|r| r.name.as_str())
            .collect();
        assert_eq!(names, ["c.bin", "a.bin", "b.bin"]);
        // A task of a folder that the config lacks has no list to be in.
        assert!(
            snapshot
                .folders
                .iter()
                .flat_map(|f| &f.rows)
                .all(|r| r.name != "lost.bin")
        );
        assert_eq!(snapshot.history.len(), 1);
        let focused = snapshot
            .focused
            .as_ref()
            .expect("a task in History is found");
        assert_eq!(focused.id, done_id);
        assert!(focused.logs.iter().any(|l| l.message == "finished"));
        assert!(collect(&session, None).await.focused.is_none());
        assert!(Arc::ptr_eq(&snapshot.translator, &i18n::current()));
        // A change of a `[gui]` value is a different snapshot, or the
        // publisher would drop it as equal.
        assert_eq!(snapshot.gui.theme, "dark");
        let mut changed = snapshot.clone();
        changed.gui.density = "comfortable".into();
        assert!(changed != snapshot);
    }

    #[tokio::test]
    async fn waiting_and_elapsed_follow_started_at() {
        let env = TestEnv::new();
        let mut config = Config::default();
        config.folders.clear();
        config.folders.insert("k".into(), folder("default"));
        let state = env.app_state(config);
        let manager = DownloadManager::new(
            env.dir.clone(),
            state.save_lock.clone(),
            ManagerSettings::default(),
        )
        .unwrap();
        let session = Session::new(state, manager);

        let started = Utc::now() - Duration::seconds(60);
        let waiting = task("k", "waiting.bin", DownloadStatus::Downloading);
        let mut running = task("k", "running.bin", DownloadStatus::Downloading);
        running.started_at = Some(started);
        let mut paused = task("k", "paused.bin", DownloadStatus::Paused);
        paused.started_at = Some(started);
        let mut done = task("k", "done.bin", DownloadStatus::Completed);
        done.started_at = Some(started);
        done.completed_at = Some(started + Duration::seconds(5));
        for t in [waiting, running, paused] {
            session.manager.add_download(t).await;
        }
        session.manager.add_to_history(done).await;

        let snapshot = collect(&session, None).await;

        let waiting = row(&snapshot, "waiting.bin");
        assert!(waiting.waiting);
        assert_eq!(waiting.status, DownloadStatus::Downloading);
        assert_eq!(waiting.shown_status(), DownloadStatus::Pending);
        assert_eq!(waiting.elapsed, None);
        let running = row(&snapshot, "running.bin");
        assert!(!running.waiting);
        assert_eq!(running.shown_status(), DownloadStatus::Downloading);
        assert!(running.elapsed.is_some_and(|s| (60..70).contains(&s)));
        assert_eq!(row(&snapshot, "done.bin").elapsed, Some(5));
        let paused = row(&snapshot, "paused.bin");
        assert_eq!(paused.elapsed, None);
        assert!(!paused.in_flight);
    }
}
