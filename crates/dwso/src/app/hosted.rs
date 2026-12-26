//! Start-up and shutdown of an interactive front end that hosts the engine and
//! serves the control pipe of its config directory. The daemon has its own
//! `serve`, because it carries on after a file failed to load.

use crate::app::bootstrap::{self, Core};
use crate::app::config::{Config, DEFAULT_FOLDER_NAME};
use crate::cli::error as exit_code;
use crate::download::manager::DownloadManager;
use crate::host::{self, Host, Refused};
use crate::ipc::server;
use crate::paths::ConfigDir;
use crate::ui::session::Session;
use anyhow::Result;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use tokio::sync::Notify;
use tokio::task::JoinHandle;

/// The engine of a front end, with its control pipe being served.
pub struct HostedCore {
    pub session: Session,
    pub pipe_name: String,
    /// Notified when a control-pipe client asks the host to shut down.
    pub shutdown: Arc<Notify>,
    /// Target of a pipe `add` that names no folder. The front end keeps it
    /// current with [`publish_selected_folder`].
    pub selected_folder: Arc<std::sync::Mutex<String>>,
    final_save: FinalSave,
    server: JoinHandle<()>,
}

/// The last save of the queue, which happens once whichever way the front end
/// ends. Clones share the flag, so a second way out finds it done.
#[derive(Clone)]
pub struct FinalSave {
    manager: DownloadManager,
    done: Arc<AtomicBool>,
}

impl FinalSave {
    /// Saves the queue unless it was saved here already. A save that failed
    /// does not count, so the next way out tries again.
    pub async fn run(&self) -> Result<()> {
        if self.done.swap(true, Ordering::SeqCst) {
            return Ok(());
        }
        tracing::info!("saving the queue at the end");
        let saved = self.manager.save_to_store().await;
        if saved.is_err() {
            self.forget();
        }
        saved
    }

    /// Counts the save as not done. For a caller that stopped waiting for one:
    /// the next `run` waits for the save lock, so it cannot overtake it.
    pub fn forget(&self) {
        self.done.store(false, Ordering::SeqCst);
    }
}

/// What [`start`] produced.
pub enum Start {
    Ready(Box<HostedCore>),
    /// Start-up ended before a front end existed. The front end shows the
    /// message and exits with the code.
    Refused(Refused),
}

/// The folder a front end selects first: the one named "default", else the
/// first in name order.
pub fn initial_folder_id(config: &Config) -> String {
    config
        .find_folder_id_by_name(DEFAULT_FOLDER_NAME)
        .or_else(|| {
            config
                .sorted_folder_entries()
                .first()
                .map(|(id, _)| id.clone())
        })
        .unwrap_or_else(|| DEFAULT_FOLDER_NAME.to_string())
}

/// Stores `folder_id` in `slot` for the pipe host, which runs on another task.
pub fn publish_selected_folder(slot: &std::sync::Mutex<String>, folder_id: &str) {
    let mut selected = slot.lock().unwrap();
    if *selected != folder_id {
        folder_id.clone_into(&mut selected);
    }
}

/// Claims the control pipe, loads the core, and serves the pipe around it.
/// Needs no terminal or window, so tests drive it directly. Prints nothing.
///
/// The pipe is claimed first: a second instance is refused with exit code 4
/// without reading or writing `config.toml` or `queue.json`. A file that fails
/// to load is refused with exit code 1, so the front end never edits on top of
/// a file it could not read; dropping the claim frees the pipe again.
pub async fn start(dir: &ConfigDir, pipe_env: Option<&str>) -> Result<Start> {
    let bound = match host::claim_pipe(dir, pipe_env).await {
        Ok(bound) => bound,
        Err(refused) => return Ok(Start::Refused(refused)),
    };
    let core = bootstrap::init_core(dir).await?;
    if let Some(error) = core.config_error.as_ref().or(core.queue_error.as_ref()) {
        return Ok(Start::Refused(Refused {
            code: exit_code::ERROR,
            message: format!("Error: {error}"),
        }));
    }
    let Core { state, manager, .. } = core;
    let final_save = FinalSave {
        manager: manager.clone(),
        done: Arc::new(AtomicBool::new(false)),
    };
    let pipe_name = bound.name().to_string();

    let initial_folder = initial_folder_id(&*state.config.read().await);
    let selected_folder = Arc::new(std::sync::Mutex::new(initial_folder));

    // `state` carries the save lock the manager was built with, so pipe
    // requests and the front end's own saves are ordered by one lock.
    let mut host = Host::new(state.clone(), manager.clone(), pipe_name.clone());
    host.selected_folder = Some(selected_folder.clone());
    let shutdown = host.shutdown.clone();
    let server = server::serve(bound, Arc::new(host));
    Ok(Start::Ready(Box::new(HostedCore {
        session: Session::new(state, manager),
        pipe_name,
        shutdown,
        selected_folder,
        final_save,
        server,
    })))
}

impl HostedCore {
    /// The last save, for a way out that cannot wait for [`HostedCore::finish`].
    pub fn final_save(&self) -> FinalSave {
        self.final_save.clone()
    }

    /// Stops the pipe server, then saves the queue unless the final save was
    /// done, so no request can race it.
    pub async fn finish(self) -> Result<()> {
        self.server.abort();
        let _ = self.server.await;
        self.final_save.run().await
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::download::manager::test_support::TestEnv;
    use crate::download::task::DownloadTask;

    fn unique_pipe() -> String {
        format!(r"\\.\pipe\dwso-test-{}", uuid::Uuid::new_v4())
    }

    /// A readable config with scripts off, so no script thread starts.
    fn write_config(env: &TestEnv) {
        std::fs::write(env.dir.config_file(), "[scripts]\nenabled = false\n").unwrap();
    }

    async fn ready(env: &TestEnv, pipe: &str) -> Box<HostedCore> {
        match start(&env.dir, Some(pipe)).await.unwrap() {
            Start::Ready(core) => core,
            Start::Refused(refused) => panic!("refused: {refused:?}"),
        }
    }

    async fn refused(env: &TestEnv, pipe: &str) -> Refused {
        match start(&env.dir, Some(pipe)).await.unwrap() {
            Start::Refused(refused) => refused,
            Start::Ready(_) => panic!("start-up should have been refused"),
        }
    }

    #[tokio::test]
    async fn a_broken_config_is_refused_with_the_file_name() {
        let env = TestEnv::new();
        std::fs::write(env.dir.config_file(), "[download\n").unwrap();

        let refused = refused(&env, &unique_pipe()).await;

        assert_eq!(refused.code, exit_code::ERROR);
        assert!(refused.message.starts_with("Error: "), "{refused:?}");
        assert!(refused.message.contains("config.toml"), "{refused:?}");
    }

    #[tokio::test]
    async fn a_broken_queue_is_refused_with_the_file_name() {
        let env = TestEnv::new();
        write_config(&env);
        std::fs::write(env.dir.queue_file(), "{not json").unwrap();

        let refused = refused(&env, &unique_pipe()).await;

        assert_eq!(refused.code, exit_code::ERROR);
        assert!(refused.message.starts_with("Error: "), "{refused:?}");
        assert!(refused.message.contains("queue.json"), "{refused:?}");
    }

    #[tokio::test]
    async fn a_second_start_is_refused_before_any_file_is_touched() {
        let first_env = TestEnv::new();
        write_config(&first_env);
        let pipe = unique_pipe();
        let _first = ready(&first_env, &pipe).await;

        // Same pipe, another config directory: only the claim can refuse it.
        let second_env = TestEnv::new();
        let refused = refused(&second_env, &pipe).await;

        assert_eq!(refused.code, exit_code::ALREADY_RUNNING);
        assert!(!second_env.dir.config_file().exists());
        assert!(!second_env.dir.queue_file().exists());
    }

    #[tokio::test]
    async fn finish_writes_the_queue_and_frees_the_pipe() {
        let env = TestEnv::new();
        write_config(&env);
        let pipe = unique_pipe();
        let core = ready(&env, &pipe).await;
        let task = DownloadTask::new("https://example.com/a.bin".into(), env.dir.path().into());
        let id = task.id;
        core.session.manager.add_download(task).await;
        assert!(!env.dir.queue_file().exists());

        core.finish().await.unwrap();

        let saved = crate::download::store::load(&env.dir).unwrap();
        assert_eq!(saved.iter().map(|t| t.id).collect::<Vec<_>>(), [id]);
        host::claim_pipe(&env.dir, Some(&pipe))
            .await
            .expect("the pipe is free again");
    }

    #[tokio::test]
    async fn the_final_save_happens_once_however_many_ways_out_ask_for_it() {
        let env = TestEnv::new();
        write_config(&env);
        let core = ready(&env, &unique_pipe()).await;
        let saver = core.final_save();
        let task = DownloadTask::new("https://example.com/a.bin".into(), env.dir.path().into());
        core.session.manager.add_download(task).await;

        saver.run().await.unwrap();
        let first = std::fs::metadata(env.dir.queue_file())
            .unwrap()
            .modified()
            .unwrap();
        tokio::time::sleep(std::time::Duration::from_millis(30)).await;
        saver.run().await.unwrap();
        core.finish().await.unwrap();

        let last = std::fs::metadata(env.dir.queue_file())
            .unwrap()
            .modified()
            .unwrap();
        assert_eq!(first, last, "the queue was written again");
    }

    #[tokio::test]
    async fn a_save_that_stopped_being_waited_for_is_done_again_at_the_end() {
        let env = TestEnv::new();
        write_config(&env);
        let core = ready(&env, &unique_pipe()).await;
        let saver = core.final_save();

        saver.run().await.unwrap();
        saver.forget();
        let task = DownloadTask::new("https://example.com/b.bin".into(), env.dir.path().into());
        core.session.manager.add_download(task).await;
        core.finish().await.unwrap();

        let saved = crate::download::store::load(&env.dir).unwrap();
        assert_eq!(saved.len(), 1);
    }
}
