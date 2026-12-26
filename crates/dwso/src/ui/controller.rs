//! The link between a window and the engine: it runs the window's requests in
//! order and keeps the window supplied with the current state. It is two
//! tasks. They are separate because a pause can wait 2 s for a claim and a
//! start can wait for a script, and the window must keep updating meanwhile.
//!
//! - The intent worker takes [`Intent`] values one at a time and answers with
//!   at most one [`Notice`]. It is the only task that changes the queue.
//!   Previews, reads of dropped files and the opening of a folder run as tasks
//!   of their own, so they do not hold up the queue; the reads hand their
//!   result back to the worker, which adds the URLs.
//! - The snapshot publisher sends a [`Snapshot`] whenever something changed.

use crate::app::hosted::{HostedCore, publish_selected_folder};
use crate::ui::commands::{Command, CommandError, CommandResponse, handle_command};
use crate::ui::intent::{Intent, IntentSender, Notice, UiEvent, UiSink};
use crate::ui::queue_ops::{OpReport, open_in_file_manager};
use crate::ui::session::{AddSummary, Outcome, Session};
use crate::ui::snapshot::{self, Snapshot};
use crate::ui::url_source::{FileSkips, ReadFile, UrlInput, read_files, urls_from};
use crate::util::url_expansion::expand_url;
use std::future::Future;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;
use tokio::runtime::Handle;
use tokio::sync::{Notify, broadcast, mpsc, watch};
use tokio::task::{JoinError, JoinHandle, JoinSet};
use tokio::time::{Instant, sleep_until, timeout};
use uuid::Uuid;

/// The shortest time between the ends of two rebuilds. A burst of download
/// events would otherwise rebuild the whole state for each of them.
const MIN_REBUILD_GAP: Duration = Duration::from_millis(250);

/// While a download is active, elapsed time and speed change without any
/// event, so the state is rebuilt this often.
const ACTIVE_REBUILD_PERIOD: Duration = Duration::from_secs(1);

/// How long [`Controller::stop`] lets the worker run the intents that are
/// already queued.
const STOP_GRACE: Duration = Duration::from_secs(3);

/// How long [`Controller::stop`] waits for a task that was told to end. A task
/// that does not yield cannot be ended; it is left behind.
const ABORT_WAIT: Duration = Duration::from_secs(1);

/// The tasks of one window. Dropping it without [`Controller::stop`] ends the
/// worker after it has run what is queued, and logs that it ended early.
pub struct Controller {
    intents: IntentSender,
    closing: watch::Sender<bool>,
    stopping: Arc<AtomicBool>,
    /// Intents that the worker has taken or that are queued, for the log when
    /// `stop` has to give up.
    unfinished: Arc<AtomicUsize>,
    worker: JoinHandle<()>,
    publisher: JoinHandle<()>,
}

/// Starts the worker and the publisher on `runtime`. Does not need to run
/// inside it. The first event is a snapshot.
pub fn start(runtime: &Handle, core: &HostedCore, sink: Arc<dyn UiSink>) -> Controller {
    start_with(
        runtime,
        core.session.clone(),
        core.shutdown.clone(),
        core.selected_folder.clone(),
        sink,
    )
}

fn start_with(
    runtime: &Handle,
    session: Session,
    shutdown: Arc<Notify>,
    selected_folder: Arc<Mutex<String>>,
    sink: Arc<dyn UiSink>,
) -> Controller {
    let (intents, receiver) = IntentSender::channel();
    let (closing, closing_receiver) = watch::channel(false);
    let (focus_sender, focus_receiver) = watch::channel(None);
    let stopping = Arc::new(AtomicBool::new(false));
    let unfinished = Arc::new(AtomicUsize::new(0));
    // Subscribed here, before either task runs, so that no event between this
    // call and the first snapshot is missed.
    let events = session.manager.subscribe();
    let changed = session.state.changed.clone();

    let worker = Worker {
        reporter: Reporter {
            session: session.clone(),
            sink: sink.clone(),
        },
        selected_folder,
        focus: focus_sender,
        reads: JoinSet::new(),
        reports: JoinSet::new(),
        unfinished: unfinished.clone(),
    };
    let worker = runtime.spawn(guarded(
        "intent worker",
        stopping.clone(),
        worker.run(receiver, closing_receiver),
    ));
    let publisher = runtime.spawn(guarded(
        "snapshot publisher",
        stopping.clone(),
        publish(
            move |focus| {
                let session = session.clone();
                async move { snapshot::collect(&session, focus).await }
            },
            changed,
            events,
            shutdown,
            focus_receiver,
            sink,
        ),
    ));
    Controller {
        intents,
        closing,
        stopping,
        unfinished,
        worker,
        publisher,
    }
}

impl Controller {
    pub fn intents(&self) -> IntentSender {
        self.intents.clone()
    }

    /// Runs what is queued, for at most 3 s, then ends both tasks. In that
    /// time the worker also adds the URLs of the drops it has read. A preview
    /// that is still running is ended without an answer.
    pub async fn stop(self) {
        self.stopping.store(true, Ordering::SeqCst);
        self.closing.send_replace(true);

        let mut worker = self.worker;
        if timeout(STOP_GRACE, &mut worker).await.is_err() {
            tracing::warn!(
                "The intent worker did not finish in {STOP_GRACE:?}; {} intent(s) were not run to the end",
                self.unfinished.load(Ordering::SeqCst)
            );
            worker.abort();
            let _ = timeout(ABORT_WAIT, worker).await;
        }
        self.publisher.abort();
        let _ = timeout(ABORT_WAIT, self.publisher).await;
    }
}

/// Runs `body` and says in the log if it ends before [`Controller::stop`] asked
/// for it. Without this a task that panicked would leave the window without
/// updates and without a trace.
async fn guarded(name: &'static str, stopping: Arc<AtomicBool>, body: impl Future<Output = ()>) {
    struct EndGuard {
        name: &'static str,
        stopping: Arc<AtomicBool>,
    }
    impl Drop for EndGuard {
        fn drop(&mut self) {
            if self.stopping.load(Ordering::SeqCst) {
                return;
            }
            if std::thread::panicking() {
                tracing::error!(
                    "The {} panicked; the window stops getting updates",
                    self.name
                );
            } else {
                tracing::error!(
                    "The {} ended early; the window stops getting updates",
                    self.name
                );
            }
        }
    }
    let _guard = EndGuard { name, stopping };
    body.await;
}

/// Delivers what an intent produced.
#[derive(Clone)]
struct Reporter {
    session: Session,
    sink: Arc<dyn UiSink>,
}

impl Reporter {
    fn notice(&self, notice: Notice) {
        self.sink.send(UiEvent::Notice(notice));
    }

    /// The one notice of an action: a failed save outranks everything else,
    /// because the change is in memory but not on disk.
    fn announce(&self, saved: anyhow::Result<()>, notice: Option<Notice>) {
        if let Err(e) = saved {
            tracing::error!("Failed to save the queue: {e:#}");
            self.notice(Notice::SaveFailed(format!("{e:#}")));
        } else if let Some(notice) = notice {
            self.notice(notice);
        }
    }

    async fn settings_event(&self) -> UiEvent {
        let config = Box::new(self.session.state.config.read().await.clone());
        UiEvent::Settings {
            config,
            script_files: self.session.script_files().await,
        }
    }

    /// The notice for URLs that were handed to the session.
    async fn added(
        &self,
        folder_id: &str,
        result: Result<Outcome<AddSummary>, CommandError>,
        skipped_files: usize,
        too_large: usize,
    ) {
        match result {
            Ok(Outcome { report, saved }) => {
                let folder = self
                    .session
                    .state
                    .config
                    .read()
                    .await
                    .folders
                    .get(folder_id)
                    .map_or_else(|| folder_id.to_string(), |f| f.name.clone());
                self.announce(
                    saved,
                    Some(Notice::Added {
                        folder,
                        summary: report,
                        skipped_files,
                        too_large,
                    }),
                );
            }
            Err(e) => self.notice(Notice::Failed(e)),
        }
    }

    /// Takes the URLs of a drop or a paste and adds them. `files` and `skips`
    /// come from reading the dropped files.
    async fn register(
        &self,
        input: UrlInput,
        files: Vec<ReadFile>,
        skips: FileSkips,
        folder: &str,
    ) {
        let found = urls_from(&input, &files);
        let (skipped_paths, too_large) = match &input {
            UrlInput::Dropped(captured) => (captured.skipped_paths, captured.too_large),
            UrlInput::Pasted { .. } => (0, 0),
        };
        if found.urls.is_empty() {
            self.notice(Notice::NoUrl {
                skipped_files: skips.other + skipped_paths,
                too_large: skips.too_large + too_large,
            });
            return;
        }
        let result = self.session.register_urls(&found.urls, folder).await;
        self.added(
            folder,
            result,
            skips.other + skipped_paths,
            skips.too_large + too_large,
        )
        .await;
    }
}

/// The notice of an operation on several targets: `Busy` if another operation
/// held any of them, else what `failed` means for this operation.
fn failure_notice(report: &OpReport, failed: fn(usize) -> Notice) -> Option<Notice> {
    if report.busy > 0 {
        Some(Notice::Busy(report.busy))
    } else if report.failed > 0 {
        Some(failed(report.failed))
    } else {
        None
    }
}

fn busy_notice(report: &OpReport) -> Option<Notice> {
    (report.busy > 0).then_some(Notice::Busy(report.busy))
}

/// Where the files of a task are: its queue entry, else its History entry.
async fn save_path_of(session: &Session, id: Uuid) -> Option<PathBuf> {
    match session.manager.get_by_id(id).await {
        Some(task) => Some(task.save_path),
        None => session
            .manager
            .get_history_item(id)
            .await
            .map(|task| task.save_path),
    }
}

struct Worker {
    reporter: Reporter,
    selected_folder: Arc<Mutex<String>>,
    focus: watch::Sender<Option<Uuid>>,
    /// Reads of dropped files. A task only reads and returns what it read;
    /// the worker adds the URLs itself, so nothing but the worker changes the
    /// queue, and a drop cannot overlap another intent.
    reads: JoinSet<ReadDrop>,
    /// Previews and the opening of folders. They only report, and they end
    /// with the worker.
    reports: JoinSet<()>,
    unfinished: Arc<AtomicUsize>,
}

/// What the read of a drop produced, and where it goes.
struct ReadDrop {
    input: UrlInput,
    files: Vec<ReadFile>,
    skips: FileSkips,
    folder: String,
}

impl Worker {
    /// Runs the intents in the order they were sent, and adds the URLs of a
    /// drop when its files have been read. Once `closing` changes it refuses
    /// new intents, runs those already queued, adds what the pending reads
    /// find, ends the previews and returns.
    async fn run(
        mut self,
        mut receiver: mpsc::UnboundedReceiver<Intent>,
        mut closing: watch::Receiver<bool>,
    ) {
        loop {
            tokio::select! {
                biased;
                _ = closing.changed() => {
                    receiver.close();
                    break;
                }
                next = receiver.recv() => match next {
                    Some(intent) => self.take(intent, &receiver).await,
                    None => break,
                },
                Some(read) = self.reads.join_next() => self.register_read(read).await,
            }
        }
        while let Some(intent) = receiver.recv().await {
            self.take(intent, &receiver).await;
        }
        while let Some(read) = self.reads.join_next().await {
            self.register_read(read).await;
        }
        self.unfinished.store(0, Ordering::SeqCst);
        self.reports.shutdown().await;
    }

    async fn take(&mut self, intent: Intent, receiver: &mpsc::UnboundedReceiver<Intent>) {
        self.unfinished.store(receiver.len() + 1, Ordering::SeqCst);
        self.handle(intent).await;
        self.unfinished.store(receiver.len(), Ordering::SeqCst);
    }

    async fn register_read(&self, read: Result<ReadDrop, JoinError>) {
        match read {
            Ok(read) => {
                self.reporter
                    .register(read.input, read.files, read.skips, &read.folder)
                    .await;
            }
            Err(e) => tracing::error!("Reading dropped files failed: {e}"),
        }
    }

    async fn handle(&mut self, intent: Intent) {
        while let Some(finished) = self.reports.try_join_next() {
            if let Err(e) = finished
                && e.is_panic()
            {
                tracing::error!("A preview or an opening of a folder panicked: {e}");
            }
        }
        let reporter = self.reporter.clone();
        let session = &reporter.session;
        match intent {
            Intent::SelectFolder(folder) => {
                publish_selected_folder(&self.selected_folder, &folder);
            }
            Intent::Focus(id) => {
                self.focus.send_if_modified(|current| {
                    let modified = *current != id;
                    *current = id;
                    modified
                });
            }
            Intent::Add {
                url,
                referrer,
                expand,
                folder,
            } => {
                if url.trim().is_empty() {
                    reporter.notice(Notice::NoUrl {
                        skipped_files: 0,
                        too_large: 0,
                    });
                    return;
                }
                let result = if expand && referrer.trim().is_empty() {
                    session.register_urls(&[url], &folder).await
                } else {
                    // `register_urls` adds without a referrer, so a referrer
                    // needs the steps of `register_urls` one by one.
                    let urls = if expand { expand_url(&url) } else { vec![url] };
                    let invalid_ranges = usize::from(urls.is_empty());
                    session
                        .add(&urls, &referrer, &folder)
                        .await
                        .map(|mut outcome| {
                            outcome.report.invalid_ranges = invalid_ranges;
                            outcome
                        })
                };
                reporter.added(&folder, result, 0, 0).await;
            }
            Intent::Register { input, folder } => match &input {
                UrlInput::Dropped(captured) if !captured.paths.is_empty() => {
                    let paths = captured.paths.clone();
                    self.reads.spawn(async move {
                        // A panic of the read is reported by the join error.
                        let (files, skips) =
                            tokio::task::spawn_blocking(move || read_files(&paths))
                                .await
                                .expect("reading files does not panic");
                        ReadDrop {
                            input,
                            files,
                            skips,
                            folder,
                        }
                    });
                }
                _ => {
                    reporter
                        .register(input, Vec::new(), FileSkips::default(), &folder)
                        .await;
                }
            },
            Intent::Preview {
                request,
                url,
                referrer,
            } => {
                self.reports.spawn(async move {
                    let result = reporter
                        .session
                        .preview(&url, &referrer)
                        .await
                        .map_err(|e| format!("{e:#}"));
                    reporter.sink.send(UiEvent::Preview { request, result });
                });
            }
            Intent::Toggle { reference, targets } => {
                let Outcome { report, saved } = session.toggle(reference, &targets).await;
                reporter.announce(saved, failure_notice(&report, Notice::NotStarted));
            }
            Intent::Retry(targets) => {
                let Outcome { report, saved } = session.retry(&targets).await;
                reporter.announce(saved, failure_notice(&report, Notice::NotStarted));
            }
            Intent::Delete(targets) => {
                let Outcome { report, saved } = session.delete(&targets).await;
                reporter.announce(saved, busy_notice(&report));
            }
            Intent::UndoDelete => {
                let Outcome { report, saved } = session.undo_delete().await;
                // Without a batch nothing happened, so there is nothing to say.
                let notice = report.map(|report| Notice::Restored {
                    restored: report.affected,
                    refused: report.refused,
                });
                reporter.announce(saved, notice);
            }
            Intent::Reorder { targets, to } => {
                let Outcome { saved, .. } = session.reorder(&targets, to).await;
                reporter.announce(saved, None);
            }
            Intent::ChangeFolder { targets, folder } => {
                let Outcome { report, saved } = session.change_folder(&targets, &folder).await;
                reporter.announce(saved, failure_notice(&report, Notice::NotMoved));
            }
            Intent::EditItems(editor) => {
                let Outcome { report, saved } = session.edit_items(&editor).await;
                let skipped = report.busy + report.not_found + report.failed;
                reporter.announce(saved, (skipped > 0).then_some(Notice::Skipped(skipped)));
            }
            Intent::OpenFolder(id) => match save_path_of(session, id).await {
                Some(path) => {
                    // The path can be on a share that does not answer, so the
                    // check and the start run off the worker.
                    self.reports.spawn(async move {
                        let opened = tokio::task::spawn_blocking(move || {
                            let opened = path.is_dir()
                                && open_in_file_manager(&path)
                                    .inspect_err(|e| {
                                        tracing::warn!("Failed to open {}: {e}", path.display());
                                    })
                                    .is_ok();
                            (opened, path)
                        })
                        .await;
                        match opened {
                            Ok((true, _)) => {}
                            Ok((false, path)) => reporter.notice(Notice::OpenFailed(path)),
                            Err(e) => tracing::error!("Opening a folder failed: {e}"),
                        }
                    });
                }
                None => tracing::debug!("No download {id} to open the folder of"),
            },
            Intent::ResumeAll => {
                let Outcome { report, saved } = session.resume_all().await;
                reporter.announce(saved, failure_notice(&report, Notice::NotStarted));
            }
            Intent::PauseAll => {
                let Outcome { report, saved } = session.pause_all().await;
                reporter.announce(saved, busy_notice(&report));
            }
            Intent::StartFolder(folder) => {
                let Outcome { report, saved } = session.start_folder(&folder).await;
                reporter.announce(saved, failure_notice(&report, Notice::NotStarted));
            }
            Intent::StopFolder(folder) => {
                let Outcome { report, saved } = session.stop_folder(&folder).await;
                reporter.announce(saved, busy_notice(&report));
            }
            Intent::DeleteFolderTasks(folder) => {
                let Outcome { report, saved } = session.delete_folder_tasks(&folder).await;
                reporter.announce(saved, busy_notice(&report));
            }
            Intent::ClearHistory => session.clear_history().await,
            Intent::SetMaxConcurrent(value) => {
                let response = handle_command(
                    Command::UpdateMaxConcurrent { value },
                    session.state.clone(),
                    session.manager.clone(),
                )
                .await;
                if let CommandResponse::Error(e) = response {
                    reporter.notice(Notice::Failed(e));
                }
            }
            Intent::OpenSettings => reporter.sink.send(reporter.settings_event().await),
            Intent::ApplySettings {
                request,
                original,
                draft,
            } => {
                let result = session.apply_settings(&original, &draft).await;
                let restart = match &result {
                    Ok(fields) if !fields.is_empty() => Some(fields.clone()),
                    _ => None,
                };
                reporter.sink.send(UiEvent::SettingsApplied {
                    request,
                    result: result.map(|_| ()),
                });
                // After the answer, because the dialog closes on it and the
                // notice belongs in the status bar, not in the dialog.
                if let Some(fields) = restart {
                    reporter.notice(Notice::RestartRequired(fields));
                }
            }
            Intent::CreateFolder => {
                let response = handle_command(
                    Command::CreateFolder,
                    session.state.clone(),
                    session.manager.clone(),
                )
                .await;
                match response {
                    CommandResponse::Success { data } => {
                        let Some(id) = data["folder_id"].as_str() else {
                            tracing::error!("CreateFolder answered without a folder id");
                            return;
                        };
                        // Read after the command: the config holds the folder.
                        let UiEvent::Settings {
                            config,
                            script_files,
                        } = reporter.settings_event().await
                        else {
                            unreachable!("settings_event gives Settings");
                        };
                        reporter.sink.send(UiEvent::FolderCreated {
                            id: id.to_string(),
                            config,
                            script_files,
                        });
                    }
                    CommandResponse::Error(e) => reporter.notice(Notice::Failed(e)),
                }
            }
            Intent::DeleteFolder(folder) => {
                let Outcome { report, saved } = session.delete_folder(&folder).await;
                match report {
                    Ok(_) => {
                        reporter.sink.send(UiEvent::FolderDeleted(folder));
                        reporter.announce(saved, None);
                    }
                    // Its tasks may be deleted although the folder stays, so
                    // a failed save is still the one notice.
                    Err(e) => reporter.announce(saved, Some(Notice::Failed(e))),
                }
            }
            Intent::ReloadConfig => {
                let response = handle_command(
                    Command::ReloadConfig,
                    session.state.clone(),
                    session.manager.clone(),
                )
                .await;
                match response {
                    CommandResponse::Success { .. } => {
                        reporter.notice(Notice::ConfigReloaded);
                        reporter.sink.send(reporter.settings_event().await);
                    }
                    CommandResponse::Error(e) => reporter.notice(Notice::Failed(e)),
                }
            }
            Intent::ReloadScripts => {
                let response = handle_command(
                    Command::ReloadScripts,
                    session.state.clone(),
                    session.manager.clone(),
                )
                .await;
                match response {
                    CommandResponse::Success { .. } => reporter.notice(Notice::ScriptsReloaded),
                    CommandResponse::Error(e) => reporter.notice(Notice::Failed(e)),
                }
            }
            Intent::Quit => reporter.sink.send(UiEvent::Quit),
        }
    }
}

/// Sends a snapshot whenever something that the window shows may have changed.
///
/// A download event, `Lagged` and a signal of `changed` only mark the state as
/// dirty; every snapshot is read in full from `collect`. The mark is cleared
/// before the read, so a change during the read is still marked afterwards: the
/// broadcast channel keeps its events (or reports `Lagged`) and `Notify` keeps
/// one permit.
///
/// A timer exists only while the state is dirty or a download is active.
async fn publish<F, Fut>(
    mut collect: F,
    changed: Arc<Notify>,
    mut events: broadcast::Receiver<crate::download::manager::DownloadEvent>,
    shutdown: Arc<Notify>,
    mut focus: watch::Receiver<Option<Uuid>>,
    sink: Arc<dyn UiSink>,
) where
    F: FnMut(Option<Uuid>) -> Fut,
    Fut: Future<Output = Snapshot>,
{
    let mut last: Option<Arc<Snapshot>> = None;
    let mut last_end: Option<Instant> = None;
    let mut dirty = true;
    // A change of focus is answered at once, not after the gap.
    let mut urgent = false;
    let mut active = false;
    let mut events_open = true;
    let mut focus_open = true;

    loop {
        let now = Instant::now();
        let due = if dirty {
            Some(match (urgent, last_end) {
                (false, Some(end)) => end + MIN_REBUILD_GAP,
                _ => now,
            })
        } else if active {
            last_end.map(|end| end + ACTIVE_REBUILD_PERIOD)
        } else {
            None
        };

        tokio::select! {
            _ = sleep_until(due.unwrap_or(now)), if due.is_some() => {
                dirty = false;
                urgent = false;
                let focused = *focus.borrow_and_update();
                let snapshot = collect(focused).await;
                last_end = Some(Instant::now());
                active = snapshot.active;
                if last.as_deref() != Some(&snapshot) {
                    let snapshot = Arc::new(snapshot);
                    last = Some(snapshot.clone());
                    sink.send(UiEvent::Snapshot(snapshot));
                }
            }
            _ = changed.notified() => dirty = true,
            event = events.recv(), if events_open => match event {
                Ok(_) | Err(broadcast::error::RecvError::Lagged(_)) => dirty = true,
                Err(broadcast::error::RecvError::Closed) => {
                    tracing::error!("The download event stream ended; only other changes update the window");
                    events_open = false;
                }
            },
            result = focus.changed(), if focus_open => match result {
                Ok(()) => {
                    dirty = true;
                    urgent = true;
                }
                // The worker is gone; it has said so in the log.
                Err(_) => focus_open = false,
            },
            _ = shutdown.notified() => sink.send(UiEvent::Quit),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::{Config, Folder, Gui};
    use crate::app::hosted::{self, Start};
    use crate::download::manager::test_support::TestEnv;
    use crate::download::manager::{DownloadEvent, DownloadManager, ManagerSettings};
    use crate::download::task::DownloadTask;
    use crate::host::{Host, dispatch};
    use crate::ipc::protocol::{ControlRequest, ControlResponse};
    use crate::ipc::server::ControlHandler;
    use crate::ui::settings_diff::{SettingsError, SettingsTarget};
    use crate::ui::settings_fields::ApplicationSettingsField;
    use crate::ui::url_source::Captured;
    use crate::util::i18n;
    use std::sync::atomic::AtomicUsize;
    use tokio::sync::mpsc::{UnboundedReceiver, UnboundedSender, unbounded_channel};

    const WAIT: Duration = Duration::from_secs(5);

    struct ChannelSink(UnboundedSender<UiEvent>);

    impl UiSink for ChannelSink {
        fn send(&self, event: UiEvent) {
            let _ = self.0.send(event);
        }
    }

    fn channel_sink() -> (Arc<ChannelSink>, UnboundedReceiver<UiEvent>) {
        let (sender, receiver) = unbounded_channel();
        (Arc::new(ChannelSink(sender)), receiver)
    }

    /// The first event for which `pick` gives a value. Fails after 5 s without
    /// one, or when the sink is gone.
    async fn wait_for<T>(
        events: &mut UnboundedReceiver<UiEvent>,
        mut pick: impl FnMut(UiEvent) -> Option<T>,
    ) -> T {
        loop {
            let event = timeout(WAIT, events.recv())
                .await
                .expect("no matching event in time")
                .expect("the sink was dropped");
            if let Some(found) = pick(event) {
                return found;
            }
        }
    }

    async fn wait_for_snapshot(
        events: &mut UnboundedReceiver<UiEvent>,
        mut accept: impl FnMut(&Snapshot) -> bool,
    ) -> Arc<Snapshot> {
        wait_for(events, |event| match event {
            UiEvent::Snapshot(snapshot) if accept(&snapshot) => Some(snapshot),
            _ => None,
        })
        .await
    }

    async fn wait_for_notice(events: &mut UnboundedReceiver<UiEvent>) -> Notice {
        wait_for(events, |event| match event {
            UiEvent::Notice(notice) => Some(notice),
            _ => None,
        })
        .await
    }

    fn rows(snapshot: &Snapshot) -> impl Iterator<Item = (&str, &crate::ui::snapshot::Row)> {
        snapshot
            .folders
            .iter()
            .flat_map(|f| f.rows.iter().map(|row| (f.id.as_str(), row)))
    }

    fn fake_snapshot(limit: usize, active: bool) -> Snapshot {
        Snapshot {
            folders: Vec::new(),
            history: Vec::new(),
            limit,
            active,
            undo_batches: 0,
            skip_preview: false,
            focused: None,
            gui: Gui::default(),
            translator: i18n::current(),
        }
    }

    /// A publisher over a collector that counts its calls and records when
    /// they ended. Each snapshot differs from the one before, so none is
    /// dropped as equal.
    struct FakePublisher {
        changed: Arc<Notify>,
        focus: watch::Sender<Option<Uuid>>,
        download_events: broadcast::Sender<DownloadEvent>,
        events: UnboundedReceiver<UiEvent>,
        calls: Arc<AtomicUsize>,
        ends: Arc<Mutex<Vec<Instant>>>,
        task: JoinHandle<()>,
    }

    /// `during_collect` runs inside a read, with the number of the call.
    fn fake_publisher(
        active: bool,
        during_collect: impl Fn(usize, &Notify) + Send + 'static,
    ) -> FakePublisher {
        let changed = Arc::new(Notify::new());
        let (focus, focus_receiver) = watch::channel(None);
        let (download_events, receiver) = broadcast::channel(8);
        let (sink, events) = channel_sink();
        let calls = Arc::new(AtomicUsize::new(0));
        let ends = Arc::new(Mutex::new(Vec::new()));
        let (calls_in, ends_in, changed_in) = (calls.clone(), ends.clone(), changed.clone());
        let task = tokio::spawn(publish(
            move |_| {
                let call = calls_in.fetch_add(1, Ordering::SeqCst) + 1;
                during_collect(call, &changed_in);
                let ends = ends_in.clone();
                async move {
                    ends.lock().unwrap().push(Instant::now());
                    fake_snapshot(call, active)
                }
            },
            changed.clone(),
            receiver,
            Arc::new(Notify::new()),
            focus_receiver,
            sink,
        ));
        FakePublisher {
            changed,
            focus,
            download_events,
            events,
            calls,
            ends,
            task,
        }
    }

    #[tokio::test(start_paused = true)]
    async fn rebuilds_keep_their_gap_and_lose_no_change() {
        // The first read is interrupted by a change.
        let mut p = fake_publisher(false, |call, changed| {
            if call == 1 {
                changed.notify_one();
            }
        });
        let first = wait_for_snapshot(&mut p.events, |_| true).await;
        let second = wait_for_snapshot(&mut p.events, |_| true).await;
        assert_eq!((first.limit, second.limit), (1, 2));

        // A change inside the gap waits for its end and is not lost.
        p.changed.notify_one();
        wait_for_snapshot(&mut p.events, |s| s.limit == 3).await;
        // A change of focus is served at once.
        p.focus.send(Some(Uuid::new_v4())).unwrap();
        wait_for_snapshot(&mut p.events, |s| s.limit == 4).await;
        // So is nothing else: an engine event only marks the state.
        p.download_events
            .send(DownloadEvent::Removed {
                task_id: Uuid::new_v4(),
            })
            .unwrap();
        wait_for_snapshot(&mut p.events, |s| s.limit == 5).await;

        let ends = p.ends.lock().unwrap().clone();
        let gaps: Vec<_> = ends.windows(2).map(|pair| pair[1] - pair[0]).collect();
        assert!(gaps[0] >= MIN_REBUILD_GAP, "{gaps:?}");
        assert!(gaps[1] >= MIN_REBUILD_GAP, "{gaps:?}");
        assert!(gaps[2] < MIN_REBUILD_GAP, "{gaps:?}");
        assert!(gaps[3] >= MIN_REBUILD_GAP, "{gaps:?}");

        // Idle: no change and no active download, so no timer reads again.
        assert!(
            timeout(Duration::from_secs(30), p.events.recv())
                .await
                .is_err()
        );
        assert_eq!(p.calls.load(Ordering::SeqCst), 5);
        p.task.abort();
    }

    #[tokio::test(start_paused = true)]
    async fn an_active_download_is_read_once_a_second() {
        let mut p = fake_publisher(true, |_, _| {});
        wait_for_snapshot(&mut p.events, |s| s.limit == 3).await;

        let ends = p.ends.lock().unwrap().clone();
        for pair in ends.windows(2) {
            let gap = pair[1] - pair[0];
            assert!(
                (ACTIVE_REBUILD_PERIOD..ACTIVE_REBUILD_PERIOD * 2).contains(&gap),
                "{gap:?}"
            );
        }
        p.task.abort();
    }

    const DEFAULT_ID: &str = "k_default";
    const OTHER_ID: &str = "k_other";

    struct Fixture {
        env: TestEnv,
        session: Session,
        host: Host,
        sink: Arc<ChannelSink>,
        events: UnboundedReceiver<UiEvent>,
        controller: Controller,
    }

    fn folder(name: &str) -> Folder {
        Folder {
            name: name.to_string(),
            auto_start_downloads: false,
            prevent_duplicate_url: true,
            ..Folder::default()
        }
    }

    fn session_in(env: &TestEnv) -> Session {
        let mut config = Config::default();
        config.folders.clear();
        config.folders.insert(DEFAULT_ID.into(), folder("default"));
        config.folders.insert(OTHER_ID.into(), folder("other"));
        let state = env.app_state(config);
        let manager = DownloadManager::new(
            env.dir.clone(),
            state.save_lock.clone(),
            ManagerSettings::default(),
        )
        .unwrap();
        Session::new(state, manager)
    }

    fn fixture() -> Fixture {
        let env = TestEnv::new();
        let session = session_in(&env);
        let host = Host::new(
            session.state.clone(),
            session.manager.clone(),
            "test".to_string(),
        );
        let (sink, events) = channel_sink();
        let controller = start_with(
            &Handle::current(),
            session.clone(),
            host.shutdown.clone(),
            Arc::new(Mutex::new(DEFAULT_ID.to_string())),
            sink.clone(),
        );
        Fixture {
            env,
            session,
            host,
            sink,
            events,
            controller,
        }
    }

    fn add_request(url: &str) -> ControlRequest {
        ControlRequest::Add {
            url: url.to_string(),
            folder: None,
            referrer: None,
            headers: Vec::new(),
            immediate: false,
            no_expand: false,
        }
    }

    #[tokio::test]
    async fn changes_and_intents_reach_the_window() {
        let mut f = fixture();
        let intents = f.controller.intents();
        let first = wait_for(&mut f.events, |e| match e {
            UiEvent::Snapshot(s) => Some(s),
            _ => None,
        })
        .await;
        assert!(rows(&first).next().is_none());

        // A pipe request: the host signals after the save.
        let request = add_request("https://example.com/a.bin");
        let response = dispatch(request.clone(), &f.host).await;
        f.host.after_response(&request, &response).await;
        let snapshot = wait_for_snapshot(&mut f.events, |s| rows(s).next().is_some()).await;
        let (folder_id, row) = rows(&snapshot).next().unwrap();
        assert_eq!(
            (folder_id, row.url.as_str()),
            (DEFAULT_ID, "https://example.com/a.bin")
        );
        let id = row.id;

        // Moving to another folder emits no engine event.
        intents.send(Intent::ChangeFolder {
            targets: vec![id],
            folder: OTHER_ID.to_string(),
        });
        wait_for_snapshot(&mut f.events, |s| {
            rows(s).any(|(folder, _)| folder == OTHER_ID)
        })
        .await;
        assert!(
            timeout(Duration::from_millis(1500), f.events.recv())
                .await
                .is_err(),
            "an idle engine sends nothing"
        );

        intents.send(Intent::Focus(Some(id)));
        let focused = wait_for_snapshot(&mut f.events, |s| s.focused.is_some()).await;
        assert_eq!(focused.focused.as_ref().unwrap().id, id);

        // A path of a task is found in the queue and in History.
        let queued = save_path_of(&f.session, id).await;
        assert_eq!(
            queued,
            Some(f.session.manager.get_by_id(id).await.unwrap().save_path)
        );
        let old = DownloadTask::new("https://example.com/old.bin".into(), "history_dir".into());
        let old_id = old.id;
        f.session.manager.add_to_history(old).await;
        assert_eq!(
            save_path_of(&f.session, old_id).await,
            Some(PathBuf::from("history_dir"))
        );
        assert_eq!(save_path_of(&f.session, Uuid::new_v4()).await, None);

        // Text without a URL.
        intents.send(Intent::Register {
            input: UrlInput::Pasted {
                text: "nothing to download".into(),
                html: None,
            },
            folder: DEFAULT_ID.to_string(),
        });
        assert!(matches!(
            wait_for_notice(&mut f.events).await,
            Notice::NoUrl {
                skipped_files: 0,
                too_large: 0
            }
        ));
        // A drop of one file that is no list of URLs.
        intents.send(Intent::Register {
            input: UrlInput::Dropped(Captured {
                paths: vec![f.env.dir.path().join("missing.url")],
                too_large: 1,
                ..Captured::default()
            }),
            folder: DEFAULT_ID.to_string(),
        });
        assert!(matches!(
            wait_for_notice(&mut f.events).await,
            Notice::NoUrl {
                skipped_files: 1,
                too_large: 1
            }
        ));

        // A drop with a list of URLs and a file that cannot be read.
        let list = f.env.dir.path().join("list.txt");
        std::fs::write(&list, "https://example.com/dropped.bin\n").unwrap();
        intents.send(Intent::Register {
            input: UrlInput::Dropped(Captured {
                paths: vec![list, f.env.dir.path().join("missing.url")],
                ..Captured::default()
            }),
            folder: DEFAULT_ID.to_string(),
        });
        match wait_for_notice(&mut f.events).await {
            notice @ Notice::Added { .. } => {
                assert!(notice.is_error());
                let Notice::Added {
                    summary,
                    skipped_files,
                    too_large,
                    ..
                } = notice
                else {
                    unreachable!()
                };
                assert_eq!((summary.added, skipped_files, too_large), (1, 1, 0));
            }
            other => panic!("{other:?}"),
        }

        // A range, without and with a referrer, and one that is invalid.
        for (url, referrer, added, invalid_ranges) in [
            ("https://example.com/b[1-2].bin", "", 2, 0),
            (
                "https://example.com/c[1-3].bin",
                "https://example.org/",
                3,
                0,
            ),
            (
                "https://example.com/d[9-1].bin",
                "https://example.org/",
                0,
                1,
            ),
        ] {
            intents.send(Intent::Add {
                url: url.to_string(),
                referrer: referrer.to_string(),
                expand: true,
                folder: DEFAULT_ID.to_string(),
            });
            match wait_for_notice(&mut f.events).await {
                Notice::Added {
                    folder, summary, ..
                } => {
                    assert_eq!(folder, "default");
                    assert_eq!(
                        (summary.added, summary.invalid_ranges),
                        (added, invalid_ranges)
                    );
                }
                other => panic!("{other:?}"),
            }
        }
        intents.send(Intent::Add {
            url: "https://example.com/e.bin".into(),
            referrer: String::new(),
            expand: false,
            folder: "gone".into(),
        });
        assert!(matches!(
            wait_for_notice(&mut f.events).await,
            Notice::Failed(CommandError::FolderNotFound { .. })
        ));

        // Undo cannot add a task whose URL is queued again meanwhile.
        intents.send(Intent::Delete(vec![id]));
        intents.send(Intent::Add {
            url: "https://example.com/a.bin".into(),
            referrer: String::new(),
            expand: false,
            folder: OTHER_ID.into(),
        });
        assert!(matches!(
            wait_for_notice(&mut f.events).await,
            Notice::Added { .. }
        ));
        intents.send(Intent::UndoDelete);
        let undone = wait_for_notice(&mut f.events).await;
        assert!(
            matches!(
                undone,
                Notice::Restored {
                    restored: 0,
                    refused: 1
                }
            ),
            "{undone:?}"
        );
        // A move to a folder that does not exist is a failure to move.
        let queued = f.session.manager.get_folder_downloads(OTHER_ID).await;
        intents.send(Intent::ChangeFolder {
            targets: vec![queued[0].id],
            folder: "nowhere".into(),
        });
        assert!(matches!(
            wait_for_notice(&mut f.events).await,
            Notice::NotMoved(1)
        ));
        // The folder of a task is not opened when it does not exist.
        intents.send(Intent::OpenFolder(old_id));
        match wait_for_notice(&mut f.events).await {
            Notice::OpenFailed(path) => assert_eq!(path, PathBuf::from("history_dir")),
            other => panic!("{other:?}"),
        }

        // The events that carry the config come after the change.
        intents.send(Intent::CreateFolder);
        let created = wait_for(&mut f.events, |e| match e {
            UiEvent::FolderCreated { id, config, .. } => Some((id, config)),
            _ => None,
        })
        .await;
        assert!(created.1.folders.contains_key(&created.0));
        // A save that fails is the notice of the action, also for a folder.
        let mut task = DownloadTask::new("https://example.com/f.bin".into(), ".".into());
        task.folder_id = created.0.clone();
        f.session.manager.add_download(task).await;
        std::fs::write(f.env.dir.queue_file(), "not json").unwrap();
        // Reading it is what makes the store refuse to write over it.
        assert!(crate::download::store::load(&f.env.dir).is_err());
        intents.send(Intent::DeleteFolder(created.0.clone()));
        let deleted = wait_for(&mut f.events, |e| match e {
            UiEvent::FolderDeleted(id) => Some(id),
            _ => None,
        })
        .await;
        assert_eq!(deleted, created.0);
        assert!(
            !f.session
                .state
                .config
                .read()
                .await
                .folders
                .contains_key(&deleted)
        );
        assert!(matches!(
            wait_for_notice(&mut f.events).await,
            Notice::SaveFailed(_)
        ));

        // A shutdown request raises the host's signal after its reply.
        let shutdown = ControlRequest::Shutdown;
        let reply = dispatch(shutdown.clone(), &f.host).await;
        f.host.after_response(&shutdown, &reply).await;
        wait_for(&mut f.events, |e| matches!(e, UiEvent::Quit).then_some(())).await;
        assert!(matches!(reply, ControlResponse::Ok { .. }));

        f.controller.stop().await;
    }

    #[tokio::test]
    async fn a_settings_draft_is_answered_before_its_restart_notice() {
        let mut f = fixture();
        let intents = f.controller.intents();
        let original = f.session.state.config.read().await.clone();

        let mut draft = original.clone();
        draft.download.retry_count += 1;
        draft.gui.theme = "dark".to_string();
        intents.send(Intent::ApplySettings {
            request: 1,
            original: Box::new(original.clone()),
            draft: Box::new(draft),
        });
        // A refused draft is answered with its error and says nothing else.
        let mut refused = original.clone();
        refused.folders.get_mut(OTHER_ID).unwrap().name = "default".to_string();
        intents.send(Intent::ApplySettings {
            request: 2,
            original: Box::new(original.clone()),
            draft: Box::new(refused),
        });
        intents.send(Intent::OpenSettings);

        let mut answers = Vec::new();
        wait_for(&mut f.events, |event| match event {
            UiEvent::Snapshot(_) => None,
            UiEvent::Settings { .. } => Some(()),
            other => {
                answers.push(other);
                None
            }
        })
        .await;
        assert!(
            matches!(
                answers.as_slice(),
                [
                    UiEvent::SettingsApplied {
                        request: 1,
                        result: Ok(()),
                    },
                    UiEvent::Notice(Notice::RestartRequired(fields)),
                    UiEvent::SettingsApplied {
                        request: 2,
                        result: Err(SettingsError {
                            error: CommandError::DuplicateFolderName { .. },
                            target: Some(SettingsTarget::Folder(id, _)),
                        }),
                    },
                ] if fields == &[ApplicationSettingsField::RetryCount] && id == OTHER_ID
            ),
            "unexpected answers to the drafts ({} events)",
            answers.len()
        );

        // The snapshot carries the new look.
        wait_for_snapshot(&mut f.events, |s| s.gui.theme == "dark").await;
        f.controller.stop().await;
    }

    #[tokio::test]
    async fn stop_runs_what_is_queued() {
        let mut f = fixture();
        let intents = f.controller.intents();
        intents.send(Intent::Add {
            url: "https://example.com/queued.bin".into(),
            referrer: String::new(),
            expand: false,
            folder: DEFAULT_ID.to_string(),
        });
        // A drop is read in the background, and its URLs are added by the
        // worker before `stop` returns.
        let list = f.env.dir.path().join("dropped.txt");
        std::fs::write(&list, "https://example.com/dropped.bin\n").unwrap();
        intents.send(Intent::Register {
            input: UrlInput::Dropped(Captured {
                paths: vec![list],
                ..Captured::default()
            }),
            folder: DEFAULT_ID.to_string(),
        });

        f.controller.stop().await;

        let all = f.session.manager.get_all_downloads().await;
        assert_eq!(all.len(), 2);
        let mut notices = 0;
        while let Ok(event) = f.events.try_recv() {
            if matches!(event, UiEvent::Notice(Notice::Added { .. })) {
                notices += 1;
            }
        }
        assert_eq!(notices, 2);
    }

    #[tokio::test]
    async fn stop_ends_a_hung_intent_and_the_tasks_of_previews() {
        let f = fixture();
        // A server that accepts nothing: the preview waits for an answer.
        let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let url = format!("http://{}/file.bin", listener.local_addr().unwrap());
        // Saving the queue waits for this lock, so the next intent hangs.
        let save_lock = f.session.state.save_lock.clone();
        let held = save_lock.lock().await;
        let intents = f.controller.intents();
        intents.send(Intent::Preview {
            request: 1,
            url,
            referrer: String::new(),
        });
        intents.send(Intent::PauseAll);
        intents.send(Intent::Quit);

        let started = std::time::Instant::now();
        f.controller.stop().await;
        assert!(started.elapsed() < WAIT, "{:?}", started.elapsed());

        // Both tasks, and the preview task of the worker, let go of the sink.
        for _ in 0..1000 {
            if Arc::strong_count(&f.sink) == 1 {
                break;
            }
            tokio::task::yield_now().await;
        }
        assert_eq!(Arc::strong_count(&f.sink), 1);
        drop(held);
    }

    #[derive(Clone, Default)]
    struct LogBuffer(Arc<Mutex<Vec<u8>>>);

    impl std::io::Write for LogBuffer {
        fn write(&mut self, bytes: &[u8]) -> std::io::Result<usize> {
            self.0.lock().unwrap().extend_from_slice(bytes);
            Ok(bytes.len())
        }
        fn flush(&mut self) -> std::io::Result<()> {
            Ok(())
        }
    }

    impl<'a> tracing_subscriber::fmt::MakeWriter<'a> for LogBuffer {
        type Writer = LogBuffer;
        fn make_writer(&'a self) -> Self::Writer {
            self.clone()
        }
    }

    struct PanickingSink(Arc<Notify>);

    impl UiSink for PanickingSink {
        fn send(&self, _: UiEvent) {
            self.0.notify_one();
            panic!("the window is gone in a way that was not planned");
        }
    }

    #[tokio::test]
    async fn a_task_that_panics_says_so_in_the_log() {
        let log = LogBuffer::default();
        let _subscriber = tracing::subscriber::set_default(
            tracing_subscriber::fmt()
                .with_writer(log.clone())
                .with_ansi(false)
                .finish(),
        );
        let env = TestEnv::new();
        let reached = Arc::new(Notify::new());
        let controller = start_with(
            &Handle::current(),
            session_in(&env),
            Arc::new(Notify::new()),
            Arc::new(Mutex::new(DEFAULT_ID.to_string())),
            Arc::new(PanickingSink(reached.clone())),
        );

        timeout(WAIT, reached.notified()).await.unwrap();
        // The runtime runs one task at a time, and the publisher has
        // unwound by the time this one continues.
        let text = String::from_utf8(log.0.lock().unwrap().clone()).unwrap();
        assert!(text.contains("snapshot publisher panicked"), "{text}");

        controller.stop().await;
        let text = String::from_utf8(log.0.lock().unwrap().clone()).unwrap();
        assert!(!text.contains("intent worker"), "{text}");
    }

    #[test]
    fn a_controller_starts_outside_the_runtime_and_reports_a_shutdown() {
        let env = TestEnv::new();
        std::fs::write(env.dir.config_file(), "[scripts]\nenabled = false\n").unwrap();
        let pipe = format!(r"\\.\pipe\dwso-test-{}", Uuid::new_v4());
        let runtime = tokio::runtime::Runtime::new().unwrap();
        let core = match runtime
            .block_on(hosted::start(&env.dir, Some(&pipe)))
            .unwrap()
        {
            Start::Ready(core) => core,
            Start::Refused(refused) => panic!("refused: {refused:?}"),
        };
        let (sink, mut events) = channel_sink();

        let controller = start(runtime.handle(), &core, sink);

        runtime.block_on(async {
            wait_for_snapshot(&mut events, |_| true).await;
            core.shutdown.notify_one();
            wait_for(&mut events, |e| matches!(e, UiEvent::Quit).then_some(())).await;
            controller.stop().await;
            core.finish().await.unwrap();
        });
    }
}
