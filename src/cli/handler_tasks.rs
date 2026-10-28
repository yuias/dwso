//! Task commands (`add`, `list`, `start`, ...) run in this process, against the
//! queue it loaded. A command that a running host should take over is routed
//! before it gets here.
//!
//! Most commands build the control request the host would receive and answer
//! it with [`host::dispatch`], so the reply, the message, and the exit code are
//! the same whichever way the command ran. `add` and `batch-add` queue tasks
//! themselves: a process that exits right after the command must never start a
//! download, which `dispatch` would do in an auto-start folder.

use super::error::{self, CliError, exit_code_for, exit_code_for_wait};
use super::output;
use super::{Commands, HeaderArg, RedactedArg};
use crate::app::bootstrap::Core;
use crate::download::enqueue::{
    EnqueueOptions, EnqueueOutcome, build_task, enqueue, resolve_folder_id, resolve_target_folder,
};
use crate::download::manager::RunState;
use crate::download::task::DownloadStatus;
use crate::host::{self, Host};
use crate::ipc::protocol::{
    AddedTask, ControlRequest, ControlResponse, Header, HeaderEdit, MoveOp, SkippedUrl,
};
use crate::util::format::format_size;
use crate::util::url_expansion::expand_url;
use crate::util::url_input::{decode_text_file, is_valid_download_url};
use anyhow::Context;
use std::time::Duration;
use uuid::Uuid;

type Outcome = Result<i32, CliError>;

/// How often `start --wait` prints progress and re-checks the task.
const START_WAIT_POLL: Duration = Duration::from_millis(500);

/// The statuses `clear --status` accepts.
const CLEARABLE: &[(&str, DownloadStatus)] = &[
    ("completed", DownloadStatus::Completed),
    ("error", DownloadStatus::Error),
    ("paused", DownloadStatus::Paused),
    ("pending", DownloadStatus::Pending),
];

/// Which of `add`'s output forms to print.
struct AddOutput {
    quiet: bool,
    json: bool,
}

/// Runs a task command and returns its exit code. Any other command comes back
/// unchanged for the next handler.
pub async fn handle(command: Commands, core: &Core) -> Result<i32, Commands> {
    let result = match command {
        Commands::Add {
            url,
            folder,
            referrer,
            header,
            immediate,
            quiet,
            json,
            no_expand,
        } => {
            // The process exits right after this command, so a download started
            // here would be killed at once; only a host can honour --immediate.
            if immediate {
                Err(CliError::invalid_input(
                    "--immediate requires a running daemon",
                ))
            } else {
                add(
                    core,
                    url,
                    folder,
                    referrer,
                    header,
                    no_expand,
                    AddOutput { quiet, json },
                )
                .await
            }
        }
        Commands::List {
            json,
            status,
            folder,
        } => list(core, json, status, folder).await,
        Commands::Start { id, wait } => start(core, id, wait).await,
        Commands::Pause { id } => pause(core, id).await,
        Commands::Remove { id } => remove(core, id).await,
        Commands::Status {
            id,
            json,
            show_secrets,
        } => status(core, id, json, show_secrets).await,
        Commands::StartAll { .. } => Err(CliError::new(
            error::HOST_UNREACHABLE,
            "standalone `start-all` needs a running daemon (`dwso --headless`)",
        )),
        Commands::PauseAll { folder } => pause_all(core, folder).await,
        Commands::Wait { id, json, .. } => wait(core, id, json).await,
        Commands::Clear { status, folder } => clear(core, status, folder).await,
        Commands::BatchAdd {
            file,
            folder,
            no_expand,
        } => batch_add(core, file, folder, no_expand).await,
        Commands::Modify {
            id,
            referrer,
            clear_referrer,
            header,
            remove_header,
        } => modify(core, id, referrer, clear_referrer, header, remove_header).await,
        Commands::Priority { id, set } => priority(core, id, set).await,
        Commands::Move {
            id,
            to_top,
            to_bottom,
            before,
            folder,
        } => move_task(core, id, to_top, to_bottom, before, folder).await,
        other => return Err(other),
    };
    Ok(result.unwrap_or_else(|e| {
        eprintln!("Error: {}", e.message);
        e.code
    }))
}

/// Parses a task id argument; anything that is not a UUID is invalid input.
pub fn parse_task_id(id: &str) -> Result<Uuid, CliError> {
    Uuid::parse_str(id).map_err(|_| CliError::invalid_input("Invalid UUID format"))
}

/// Splits a `--header` argument at its first `:` and trims both sides, then
/// checks them as an HTTP header name and value: a CR or LF would otherwise let
/// a crafted argument inject extra request headers. An empty value is allowed,
/// an empty name is not. The errors never repeat the argument, because the value
/// may be a credential.
pub fn parse_header_arg(arg: &str) -> anyhow::Result<(String, String)> {
    let (name, value) = arg
        .split_once(':')
        .ok_or_else(|| anyhow::anyhow!("invalid header: expected \"Name: value\""))?;
    let name = name.trim();
    if name.is_empty() {
        anyhow::bail!("invalid header: empty name");
    }
    let value = value.trim();
    reqwest::header::HeaderName::from_bytes(name.as_bytes())
        .map_err(|_| anyhow::anyhow!("invalid header: name is not a valid HTTP header name"))?;
    reqwest::header::HeaderValue::from_str(value).map_err(|_| {
        anyhow::anyhow!("invalid header: value contains bytes not allowed in an HTTP header value")
    })?;
    Ok((name.to_string(), value.to_string()))
}

pub(super) fn header_from_arg(arg: &HeaderArg) -> Result<Header, CliError> {
    let (name, value) =
        parse_header_arg(arg).map_err(|e| CliError::invalid_input(e.to_string()))?;
    Ok(Header { name, value })
}

/// Parses `list --status`: comma-separated status names, case-insensitive.
/// `None` or an empty text means no filter.
pub fn parse_status_arg(arg: Option<&str>) -> anyhow::Result<Vec<DownloadStatus>> {
    let Some(arg) = arg else {
        return Ok(Vec::new());
    };
    arg.split(',')
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .map(|s| {
            serde_json::from_value(serde_json::Value::String(s.to_ascii_lowercase()))
                .map_err(|_| anyhow::anyhow!("unknown status '{s}'"))
        })
        .collect()
}

/// Turns `move`'s flags into one operation. The command line already rejects
/// more than one flag; this checks that at least one was given.
pub fn move_op_from_args(
    to_top: bool,
    to_bottom: bool,
    before: Option<&str>,
    folder: Option<&str>,
) -> Result<MoveOp, CliError> {
    if to_top {
        Ok(MoveOp::ToTop)
    } else if to_bottom {
        Ok(MoveOp::ToBottom)
    } else if let Some(before) = before {
        let id = Uuid::parse_str(before)
            .map_err(|_| CliError::invalid_input("Invalid before UUID format"))?;
        Ok(MoveOp::Before { id })
    } else if let Some(folder) = folder {
        Ok(MoveOp::Folder {
            folder: folder.to_string(),
        })
    } else {
        Err(CliError::invalid_input(
            "Must specify one of: --to-top, --to-bottom, --before, --folder",
        ))
    }
}

/// Answers `req` with the same dispatcher a host uses, refusing a mutating
/// request while `config.toml` or `queue.json` could not be loaded. An error
/// reply becomes the matching exit code. After a mutation the queue is saved:
/// a host does that after replying, and a standalone process has nobody else to
/// do it.
pub(super) async fn request(core: &Core, req: ControlRequest) -> Result<ControlResponse, CliError> {
    if req.is_mutating() {
        core.require_writable()
            .map_err(|message| CliError::new(error::ERROR, message))?;
    }
    // Nothing is served here, so the host needs no pipe name.
    let host = Host::new(core.state.clone(), core.manager.clone(), String::new());
    let resp = host::dispatch(req.clone(), &host).await;
    if let ControlResponse::Error { code, message } = resp {
        return Err(CliError::new(exit_code_for(code), message));
    }
    if host::should_save(&req, &resp) {
        core.manager
            .save_to_store()
            .await
            .context("failed to save the queue")?;
    }
    Ok(resp)
}

pub(super) fn unexpected(resp: ControlResponse) -> CliError {
    CliError::new(error::ERROR, format!("unexpected reply: {resp:?}"))
}

/// The text of an `ok` reply.
pub(super) fn message_of(resp: ControlResponse) -> Result<String, CliError> {
    match resp {
        ControlResponse::Ok { message } => Ok(message),
        other => Err(unexpected(other)),
    }
}

/// Runs a request whose `ok` message is the whole output.
async fn request_and_print(core: &Core, req: ControlRequest) -> Outcome {
    let message = message_of(request(core, req).await?)?;
    println!("{message}");
    Ok(error::SUCCESS)
}

/// Queues `inputs` (each expanded to several URLs when it holds an `[n-m]`
/// range, unless `no_expand`) without starting anything. A range that is
/// invalid or too large expands to nothing and is reported as an invalid URL;
/// it never falls back to the literal text.
async fn enqueue_urls(
    core: &Core,
    inputs: &[String],
    folder: Option<&str>,
    opts: &EnqueueOptions,
    no_expand: bool,
) -> Result<(Vec<AddedTask>, Vec<SkippedUrl>), CliError> {
    core.require_writable()
        .map_err(|message| CliError::new(error::ERROR, message))?;
    let config = core.state.config.read().await.clone();
    let folder_id = resolve_target_folder(&config, folder)
        .map_err(|_| CliError::invalid_input("unknown folder"))?;

    let mut added = Vec::new();
    let mut skipped = Vec::new();
    for input in inputs {
        let urls = if no_expand {
            vec![input.clone()]
        } else {
            expand_url(input)
        };
        if urls.is_empty() {
            skipped.push(SkippedUrl {
                url: input.clone(),
                reason: "invalid_url".to_string(),
            });
        }
        for url in urls {
            if !is_valid_download_url(&url) {
                skipped.push(SkippedUrl {
                    url,
                    reason: "invalid_url".to_string(),
                });
                continue;
            }
            let task = build_task(&url, &folder_id, &config, opts);
            match enqueue(&core.manager, &core.state, task, false, false).await {
                EnqueueOutcome::Added {
                    id,
                    started,
                    start_error,
                } => added.push(AddedTask {
                    id,
                    url,
                    folder_id: folder_id.clone(),
                    started,
                    start_error,
                }),
                EnqueueOutcome::Duplicate => skipped.push(SkippedUrl {
                    url,
                    reason: "duplicate".to_string(),
                }),
            }
        }
    }
    if !added.is_empty() {
        core.manager
            .save_to_store()
            .await
            .context("failed to save the queue")?;
    }
    Ok((added, skipped))
}

async fn add(
    core: &Core,
    url: String,
    folder: Option<String>,
    referrer: Option<RedactedArg>,
    header: Vec<HeaderArg>,
    no_expand: bool,
    out: AddOutput,
) -> Outcome {
    let mut headers = Vec::with_capacity(header.len());
    for h in &header {
        let Header { name, value } = header_from_arg(h)?;
        headers.push((name, value));
    }
    let opts = EnqueueOptions {
        referrer: referrer.map(|r| r.0),
        headers,
    };
    let (added, skipped) = enqueue_urls(core, &[url], folder.as_deref(), &opts, no_expand).await?;
    Ok(output::render_added(&added, &skipped, out.quiet, out.json))
}

async fn batch_add(core: &Core, file: String, folder: Option<String>, no_expand: bool) -> Outcome {
    let bytes = std::fs::read(&file).map_err(|e| match e.kind() {
        std::io::ErrorKind::NotFound => {
            CliError::new(error::ERROR, format!("File not found: {file}"))
        }
        _ => CliError::from(anyhow::Error::new(e).context(format!("failed to read {file}"))),
    })?;
    let lines: Vec<String> = decode_text_file(&bytes)
        .lines()
        .map(str::trim)
        .filter(|line| !line.is_empty() && !line.starts_with('#'))
        .map(str::to_string)
        .collect();
    if lines.is_empty() {
        println!("No URLs found in file");
        return Ok(error::SUCCESS);
    }

    let (added, skipped) = enqueue_urls(
        core,
        &lines,
        folder.as_deref(),
        &EnqueueOptions::default(),
        no_expand,
    )
    .await?;
    println!("Added {} download(s) from {}", added.len(), file);
    output::eprint_skipped(&skipped);
    // A file of only stale lines is not an error for scripts, but worth a note.
    if added.is_empty() {
        eprintln!("Warning: no downloads were added from {file}");
    }
    Ok(error::SUCCESS)
}

async fn list(core: &Core, json: bool, status: Option<String>, folder: Option<String>) -> Outcome {
    let statuses =
        parse_status_arg(status.as_deref()).map_err(|e| CliError::invalid_input(e.to_string()))?;
    match request(core, ControlRequest::List { statuses, folder }).await? {
        ControlResponse::Tasks { tasks } => {
            output::render_tasks(tasks, json);
            Ok(error::SUCCESS)
        }
        other => Err(unexpected(other)),
    }
}

async fn status(core: &Core, id: String, json: bool, show_secrets: bool) -> Outcome {
    let id = parse_task_id(&id)?;
    match request(core, ControlRequest::Get { id }).await? {
        ControlResponse::Task { task, in_history } => {
            output::render_task(task, in_history, json, show_secrets);
            Ok(error::SUCCESS)
        }
        other => Err(unexpected(other)),
    }
}

async fn pause(core: &Core, id: String) -> Outcome {
    let id = parse_task_id(&id)?;
    request_and_print(core, ControlRequest::Pause { id }).await
}

async fn remove(core: &Core, id: String) -> Outcome {
    let id = parse_task_id(&id)?;
    request_and_print(core, ControlRequest::Remove { id }).await
}

async fn pause_all(core: &Core, folder: Option<String>) -> Outcome {
    request_and_print(core, ControlRequest::PauseAll { folder }).await
}

async fn priority(core: &Core, id: String, set: u8) -> Outcome {
    let id = parse_task_id(&id)?;
    request_and_print(
        core,
        ControlRequest::Priority {
            id,
            priority: i32::from(set),
        },
    )
    .await
}

async fn move_task(
    core: &Core,
    id: String,
    to_top: bool,
    to_bottom: bool,
    before: Option<String>,
    folder: Option<String>,
) -> Outcome {
    let id = parse_task_id(&id)?;
    let op = move_op_from_args(to_top, to_bottom, before.as_deref(), folder.as_deref())?;
    request_and_print(core, ControlRequest::Move { id, op }).await
}

async fn modify(
    core: &Core,
    id: String,
    referrer: Option<RedactedArg>,
    clear_referrer: bool,
    header: Vec<HeaderArg>,
    remove_header: Vec<String>,
) -> Outcome {
    let id = parse_task_id(&id)?;
    let set_headers = header
        .iter()
        .map(header_from_arg)
        .collect::<Result<Vec<_>, _>>()?;
    let edit = HeaderEdit {
        referrer: referrer.map(|r| r.0),
        clear_referrer,
        set_headers,
        remove_headers: remove_header,
    };
    match request(core, ControlRequest::Modify { id, edit }).await? {
        ControlResponse::Task { task, .. } => {
            output::render_modified(task);
            Ok(error::SUCCESS)
        }
        other => Err(unexpected(other)),
    }
}

/// Removes the tasks with the given statuses, optionally from one folder.
async fn clear(core: &Core, statuses: String, folder: Option<String>) -> Outcome {
    let valid = CLEARABLE
        .iter()
        .map(|(name, _)| *name)
        .collect::<Vec<_>>()
        .join(", ");
    let mut wanted = Vec::new();
    for name in statuses.split(',').map(str::trim).filter(|s| !s.is_empty()) {
        let Some((_, status)) = CLEARABLE.iter().find(|(known, _)| *known == name) else {
            return Err(CliError::invalid_input(format!(
                "Unknown status '{name}'. Valid: {valid}"
            )));
        };
        wanted.push(*status);
    }
    if wanted.is_empty() {
        return Err(CliError::invalid_input(format!(
            "No status specified. Valid: {valid}"
        )));
    }

    core.require_writable()
        .map_err(|message| CliError::new(error::ERROR, message))?;
    let folder_id = match folder {
        Some(folder) => {
            let config = core.state.config.read().await;
            Some(
                resolve_folder_id(&config, &folder)
                    .ok_or_else(|| CliError::invalid_input("unknown folder"))?,
            )
        }
        None => None,
    };

    let mut removed = 0;
    for task in core.manager.get_all_downloads().await {
        if folder_id.as_deref().is_some_and(|f| task.folder_id != f)
            || !wanted.contains(&task.status)
        {
            continue;
        }
        match core.manager.remove_download(task.id).await {
            Ok(Some(_)) => removed += 1,
            Ok(None) => {}
            Err(e) => tracing::warn!("Failed to remove {}: {e}", task.filename),
        }
    }
    core.manager
        .save_to_store()
        .await
        .context("failed to save the queue")?;
    println!("Removed {removed} download(s)");
    Ok(error::SUCCESS)
}

/// Starts a task and stays until it reaches a final status. Without `--wait`
/// the process would exit right after starting the download and kill it, so the
/// command refuses before touching anything.
async fn start(core: &Core, id: String, wait: bool) -> Outcome {
    if !wait {
        return Err(CliError::new(
            error::HOST_UNREACHABLE,
            "standalone `start` needs --wait, or a running daemon (`dwso --headless`)",
        ));
    }
    let id = parse_task_id(&id)?;
    let message = message_of(request(core, ControlRequest::Start { id }).await?)?;
    println!("{message}");

    println!("Monitoring download progress...");
    let (outcome, task) = await_final(core, id).await;
    println!();
    // The failure path never saves the terminal `Error` status on its own, and
    // a failed save must not mask the outcome's exit code.
    if let Err(e) = core.manager.save_to_store().await {
        tracing::error!("Failed to save queue after wait: {e:#}");
    }
    let script_timeout = core.state.config.read().await.scripts.timeout_secs;
    core.state
        .flush_scripts(Duration::from_secs(script_timeout).saturating_add(Duration::from_secs(5)))
        .await;
    output::render_waited(outcome, task, false);
    Ok(exit_code_for_wait(outcome))
}

/// Polls until `host::wait_state` calls `id` final, printing progress and one
/// notice per retry backoff. A task in backoff (live handle, status `Paused`)
/// is not final, so a stale pause is never reported.
async fn await_final(
    core: &Core,
    id: Uuid,
) -> (
    crate::ipc::protocol::WaitOutcome,
    Option<crate::download::task::DownloadTask>,
) {
    use std::io::Write;

    let mut was_backoff = false;
    loop {
        if let Some(task) = core.manager.get_by_id(id).await {
            match task.size {
                Some(total) => print!(
                    "\r[{:3}%] {} / {}   ",
                    output::percent(task.downloaded, total),
                    format_size(task.downloaded),
                    format_size(total)
                ),
                None => print!("\rDownloaded: {}   ", format_size(task.downloaded)),
            }
            let _ = std::io::stdout().flush();

            let in_backoff = core.manager.run_state(id).await == RunState::RetryBackoff;
            if in_backoff && !was_backoff {
                println!("\nRetrying (attempt {})...", task.retry_count + 1);
            }
            was_backoff = in_backoff;
        }
        if let Some(result) = host::wait_state(id, &core.manager).await {
            return result;
        }
        tokio::time::sleep(START_WAIT_POLL).await;
    }
}

/// Reports a task that is already final. A standalone process runs no
/// downloads, so nothing could move any other task forward and waiting would
/// never end: that case exits with `HOST_UNREACHABLE` at once. `--timeout` only
/// matters when the wait is routed to a host.
async fn wait(core: &Core, id: String, json: bool) -> Outcome {
    let id = parse_task_id(&id)?;
    let Some((outcome, task)) = host::wait_state(id, &core.manager).await else {
        return Err(CliError::new(
            error::HOST_UNREACHABLE,
            "no dwso daemon is running; nothing will change this download (start dwso or `dwso --headless`)",
        ));
    };
    output::render_waited(outcome, task, json);
    Ok(exit_code_for_wait(outcome))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::{Config, Folder};
    use crate::download::manager::test_support::TestEnv;
    use crate::download::manager::{DownloadManager, ManagerSettings};
    use crate::download::task::DownloadTask;
    use crate::ipc::protocol::WaitOutcome;

    /// A core over a temp config directory with one folder named "default"
    /// whose key is `default-folder`; every path stays inside the temp
    /// directory.
    fn fixture_with(tweak: impl FnOnce(&mut Config)) -> (TestEnv, Core) {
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
        let manager = DownloadManager::new(
            env.dir.clone(),
            state.save_lock.clone(),
            ManagerSettings::default(),
        )
        .unwrap();
        let core = Core {
            state,
            manager,
            recovered: Vec::new(),
            config_error: None,
            queue_error: None,
        };
        (env, core)
    }

    fn fixture() -> (TestEnv, Core) {
        fixture_with(|_| {})
    }

    fn task_with_status(env: &TestEnv, status: DownloadStatus) -> DownloadTask {
        let mut task = DownloadTask::new(
            "https://example.com/a".to_string(),
            env.dir.path().join("downloads"),
        );
        task.folder_id = "default-folder".to_string();
        task.status = status;
        task
    }

    async fn run(core: &Core, command: Commands) -> i32 {
        handle(command, core).await.expect("a task command")
    }

    fn add_command(url: &str, no_expand: bool) -> Commands {
        Commands::Add {
            url: url.to_string(),
            folder: None,
            referrer: None,
            header: Vec::new(),
            immediate: false,
            quiet: true,
            json: false,
            no_expand,
        }
    }

    #[tokio::test]
    async fn add_keeps_brackets_literal_with_no_expand_and_saves_the_queue() {
        let (env, core) = fixture();

        let code = run(&core, add_command("https://example.com/f[1-3].zip", true)).await;

        assert_eq!(code, error::SUCCESS);
        let tasks = core.manager.get_all_downloads().await;
        assert_eq!(tasks.len(), 1);
        assert_eq!(tasks[0].url, "https://example.com/f[1-3].zip");
        let saved = crate::download::store::load(&env.dir).unwrap();
        assert_eq!(saved.len(), 1);
        assert_eq!(saved[0].id, tasks[0].id);
    }

    #[tokio::test]
    async fn add_expands_ranges_and_rejects_an_invalid_one_as_invalid_input() {
        let (_env, core) = fixture();

        assert_eq!(
            run(&core, add_command("https://example.com/f[1-3].zip", false)).await,
            error::SUCCESS
        );
        assert_eq!(core.manager.get_all_downloads().await.len(), 3);

        // An end below the start expands to nothing and must not fall back to
        // the literal URL.
        assert_eq!(
            run(&core, add_command("https://example.com/f[5-1].zip", false)).await,
            error::INVALID_INPUT
        );
        assert_eq!(core.manager.get_all_downloads().await.len(), 3);
    }

    #[tokio::test]
    async fn batch_enqueue_applies_folder_rules_and_skips_invalid_and_duplicate() {
        let (env, core) = fixture_with(|config| {
            let folder = config.folders.get_mut("default-folder").unwrap();
            folder.prevent_duplicate_url = true;
            folder.default_headers.insert("X-Batch".into(), "1".into());
        });
        let inputs = [
            "not a url".to_string(),
            "https://example.com/f.zip".to_string(),
            "https://example.com/f.zip".to_string(),
        ];

        let (added, skipped) = enqueue_urls(
            &core,
            &inputs,
            Some("default"),
            &EnqueueOptions::default(),
            false,
        )
        .await
        .unwrap();

        assert_eq!(added.len(), 1);
        assert_eq!(skipped.len(), 2);
        assert_eq!(skipped[0].reason, "invalid_url");
        assert_eq!(skipped[1].reason, "duplicate");
        // The folder's save path and default headers reach the task.
        let stored = core.manager.get_by_id(added[0].id).await.unwrap();
        assert_eq!(stored.save_path, env.dir.path().join("downloads"));
        assert_eq!(stored.headers.get("X-Batch").map(String::as_str), Some("1"));
    }

    #[tokio::test]
    async fn unknown_folder_is_invalid_input() {
        let (_env, core) = fixture();
        let err = enqueue_urls(
            &core,
            &["https://example.com/f.zip".to_string()],
            Some("no-such-folder"),
            &EnqueueOptions::default(),
            false,
        )
        .await
        .unwrap_err();
        assert_eq!(err.code, error::INVALID_INPUT);
        assert!(core.manager.get_all_downloads().await.is_empty());
    }

    #[tokio::test]
    async fn add_immediate_is_refused_without_queueing() {
        let (_env, core) = fixture();
        let mut command = add_command("https://example.com/f", false);
        if let Commands::Add { immediate, .. } = &mut command {
            *immediate = true;
        }
        assert_eq!(run(&core, command).await, error::INVALID_INPUT);
        assert!(core.manager.get_all_downloads().await.is_empty());
    }

    /// A task in retry backoff (live handle, persisted status `Paused`) must
    /// not be reported as a real pause: the host's own `wait_state` treats it as
    /// "keep waiting", so `await_final` must poll past it.
    #[tokio::test]
    async fn await_final_does_not_stop_in_retry_backoff() {
        let (env, core) = fixture();
        let task = task_with_status(&env, DownloadStatus::Paused);
        let id = task.id;
        core.manager.add_download(task).await;
        let handle = tokio::spawn(std::future::pending::<()>());
        core.manager.insert_active_handle_for_test(id, handle).await;
        core.manager.mark_backoff_for_test(id, true).await;

        let result = tokio::time::timeout(Duration::from_secs(1), await_final(&core, id)).await;

        assert!(
            result.is_err(),
            "a backoff task must not be reported as final"
        );
        core.manager.abort_active_handle_for_test(id).await;
    }

    #[tokio::test]
    async fn wait_reports_final_tasks_and_refuses_to_wait_for_the_rest() {
        let (env, core) = fixture();
        let wait_for = |id: Uuid| Commands::Wait {
            id: id.to_string(),
            timeout: None,
            json: false,
        };

        // A history entry is a completed download.
        let done = task_with_status(&env, DownloadStatus::Downloading);
        core.manager.add_to_history(done.clone()).await;
        assert_eq!(run(&core, wait_for(done.id)).await, error::SUCCESS);

        // A paused task with no live handle is a real pause.
        let paused = task_with_status(&env, DownloadStatus::Paused);
        core.manager.add_download(paused.clone()).await;
        assert_eq!(run(&core, wait_for(paused.id)).await, error::TASK_PAUSED);

        let failed = task_with_status(&env, DownloadStatus::Error);
        core.manager.add_download(failed.clone()).await;
        assert_eq!(run(&core, wait_for(failed.id)).await, error::TASK_FAILED);

        // Nothing in this process can move a pending task forward.
        let pending = task_with_status(&env, DownloadStatus::Pending);
        core.manager.add_download(pending.clone()).await;
        assert_eq!(
            run(&core, wait_for(pending.id)).await,
            error::HOST_UNREACHABLE
        );

        // An unknown id is reported as removed.
        assert_eq!(run(&core, wait_for(Uuid::new_v4())).await, error::NOT_FOUND);
        let bad_id = Commands::Wait {
            id: "nope".to_string(),
            timeout: None,
            json: false,
        };
        assert_eq!(run(&core, bad_id).await, error::INVALID_INPUT);
        assert_eq!(exit_code_for_wait(WaitOutcome::Removed), error::NOT_FOUND);
    }

    #[tokio::test]
    async fn start_without_wait_and_start_all_are_refused_and_change_nothing() {
        let (env, core) = fixture();
        let task = task_with_status(&env, DownloadStatus::Pending);
        let id = task.id;
        core.manager.add_download(task).await;

        let start = Commands::Start {
            id: id.to_string(),
            wait: false,
        };
        assert_eq!(run(&core, start).await, error::HOST_UNREACHABLE);
        assert_eq!(
            run(&core, Commands::StartAll { folder: None }).await,
            error::HOST_UNREACHABLE
        );

        let stored = core
            .manager
            .get_by_id(id)
            .await
            .expect("task still present");
        assert_eq!(stored.status, DownloadStatus::Pending);
    }

    #[tokio::test]
    async fn unknown_and_malformed_ids_map_to_not_found_and_invalid_input() {
        let (_env, core) = fixture();
        let unknown = Uuid::new_v4().to_string();
        for command in [
            Commands::Status {
                id: unknown.clone(),
                json: false,
                show_secrets: false,
            },
            Commands::Pause {
                id: unknown.clone(),
            },
            Commands::Remove {
                id: unknown.clone(),
            },
            Commands::Priority {
                id: unknown.clone(),
                set: 5,
            },
            Commands::Move {
                id: unknown.clone(),
                to_top: true,
                to_bottom: false,
                before: None,
                folder: None,
            },
            Commands::Modify {
                id: unknown.clone(),
                referrer: None,
                clear_referrer: true,
                header: Vec::new(),
                remove_header: Vec::new(),
            },
        ] {
            let name = format!("{command:?}");
            assert_eq!(run(&core, command).await, error::NOT_FOUND, "{name}");
        }
        for command in [
            Commands::Status {
                id: "nope".to_string(),
                json: false,
                show_secrets: false,
            },
            Commands::Pause {
                id: "nope".to_string(),
            },
            Commands::Priority {
                id: "nope".to_string(),
                set: 5,
            },
        ] {
            let name = format!("{command:?}");
            assert_eq!(run(&core, command).await, error::INVALID_INPUT, "{name}");
        }
    }

    #[tokio::test]
    async fn move_and_list_report_bad_input_as_invalid_input() {
        let (env, core) = fixture();
        let task = task_with_status(&env, DownloadStatus::Pending);
        let id = task.id;
        core.manager.add_download(task).await;
        let move_to = |before: Option<&str>, folder: Option<&str>| Commands::Move {
            id: id.to_string(),
            to_top: false,
            to_bottom: false,
            before: before.map(str::to_string),
            folder: folder.map(str::to_string),
        };

        assert_eq!(run(&core, move_to(None, None)).await, error::INVALID_INPUT);
        assert_eq!(
            run(&core, move_to(Some("nope"), None)).await,
            error::INVALID_INPUT
        );
        assert_eq!(
            run(&core, move_to(None, Some("no-such-folder"))).await,
            error::INVALID_INPUT
        );
        let list = |status: Option<&str>, folder: Option<&str>| Commands::List {
            json: true,
            status: status.map(str::to_string),
            folder: folder.map(str::to_string),
        };
        assert_eq!(
            run(&core, list(Some("bogus"), None)).await,
            error::INVALID_INPUT
        );
        assert_eq!(
            run(&core, list(None, Some("no-such-folder"))).await,
            error::INVALID_INPUT
        );
        assert_eq!(
            run(&core, list(Some("pending"), Some("default"))).await,
            error::SUCCESS
        );
    }

    #[tokio::test]
    async fn clear_removes_only_the_requested_statuses_in_the_requested_folder() {
        let (env, core) = fixture_with(|config| {
            config.folders.insert(
                "other-folder".to_string(),
                Folder {
                    name: "other".to_string(),
                    ..Folder::default()
                },
            );
        });
        let mut ids = Vec::new();
        for (status, folder) in [
            (DownloadStatus::Completed, "default-folder"),
            (DownloadStatus::Completed, "other-folder"),
            (DownloadStatus::Error, "default-folder"),
            (DownloadStatus::Pending, "default-folder"),
        ] {
            let mut task = task_with_status(&env, status);
            task.folder_id = folder.to_string();
            ids.push(task.id);
            core.manager.add_download(task).await;
        }
        let clear = |status: &str, folder: Option<&str>| Commands::Clear {
            status: status.to_string(),
            folder: folder.map(str::to_string),
        };

        // A display name selects the folder.
        assert_eq!(
            run(&core, clear("completed", Some("other"))).await,
            error::SUCCESS
        );
        assert!(core.manager.get_by_id(ids[1]).await.is_none());
        assert_eq!(core.manager.get_all_downloads().await.len(), 3);

        assert_eq!(
            run(&core, clear("completed, error", None)).await,
            error::SUCCESS
        );
        let left = core.manager.get_all_downloads().await;
        assert_eq!(left.len(), 1);
        assert_eq!(left[0].status, DownloadStatus::Pending);
        assert_eq!(crate::download::store::load(&env.dir).unwrap().len(), 1);
    }

    #[tokio::test]
    async fn clear_validates_before_touching_anything() {
        let (env, core) = fixture();
        core.manager
            .add_download(task_with_status(&env, DownloadStatus::Completed))
            .await;
        for (status, folder) in [
            ("bogus", None),
            ("completed,downloading", None),
            (" , ", None),
            ("completed", Some("no-such-folder")),
        ] {
            let command = Commands::Clear {
                status: status.to_string(),
                folder: folder.map(str::to_string),
            };
            assert_eq!(run(&core, command).await, error::INVALID_INPUT, "{status}");
        }
        assert_eq!(core.manager.get_all_downloads().await.len(), 1);
    }

    #[tokio::test]
    async fn mutating_commands_are_refused_while_the_queue_is_broken() {
        let (env, mut core) = fixture();
        let task = task_with_status(&env, DownloadStatus::Pending);
        let id = task.id;
        core.manager.add_download(task).await;
        core.queue_error = Some("queue.json: bad".to_string());

        let pause = Commands::Pause { id: id.to_string() };
        assert_eq!(run(&core, pause).await, error::ERROR);
        assert_eq!(
            run(&core, add_command("https://example.com/f", false)).await,
            error::ERROR
        );
        let clear = Commands::Clear {
            status: "pending".to_string(),
            folder: None,
        };
        assert_eq!(run(&core, clear).await, error::ERROR);
        let stored = core.manager.get_by_id(id).await.unwrap();
        assert_eq!(stored.status, DownloadStatus::Pending);
        assert_eq!(core.manager.get_all_downloads().await.len(), 1);

        // Reading is still fine.
        let list = Commands::List {
            json: false,
            status: None,
            folder: None,
        };
        assert_eq!(run(&core, list).await, error::SUCCESS);
    }

    #[tokio::test]
    async fn modify_priority_and_pause_all_run_through_the_host_and_save() {
        let (env, core) = fixture();
        let task = task_with_status(&env, DownloadStatus::Pending);
        let id = task.id;
        core.manager.add_download(task).await;

        let modify = Commands::Modify {
            id: id.to_string(),
            referrer: Some(RedactedArg("https://example.org/".to_string())),
            clear_referrer: false,
            header: vec![HeaderArg("Cookie: sid=1".to_string())],
            remove_header: Vec::new(),
        };
        assert_eq!(run(&core, modify).await, error::SUCCESS);
        let priority = Commands::Priority {
            id: id.to_string(),
            set: 200,
        };
        assert_eq!(run(&core, priority).await, error::SUCCESS);
        assert_eq!(
            run(&core, Commands::PauseAll { folder: None }).await,
            error::SUCCESS
        );

        // The queue file keeps the real header values; only the display is
        // masked.
        let saved = crate::download::store::load(&env.dir).unwrap();
        assert_eq!(saved.len(), 1);
        assert_eq!(saved[0].priority, 200);
        assert_eq!(
            saved[0].headers.get("Cookie").map(String::as_str),
            Some("sid=1")
        );
        assert_eq!(
            saved[0].headers.get("Referer").map(String::as_str),
            Some("https://example.org/")
        );

        let bad_header = Commands::Modify {
            id: id.to_string(),
            referrer: None,
            clear_referrer: false,
            header: vec![HeaderArg("no colon".to_string())],
            remove_header: Vec::new(),
        };
        assert_eq!(run(&core, bad_header).await, error::INVALID_INPUT);
    }

    #[tokio::test]
    async fn batch_add_reads_urls_and_skips_comments_and_blank_lines() {
        let (env, core) = fixture();
        let file = env.dir.path().join("urls.txt");
        std::fs::write(
            &file,
            "# comment\n\nhttps://example.com/a[1-2]\r\n  https://example.com/b  \nbad url\n",
        )
        .unwrap();
        let batch = |path: &std::path::Path| Commands::BatchAdd {
            file: path.to_string_lossy().into_owned(),
            folder: None,
            no_expand: false,
        };

        assert_eq!(run(&core, batch(&file)).await, error::SUCCESS);
        assert_eq!(core.manager.get_all_downloads().await.len(), 3);

        let empty = env.dir.path().join("empty.txt");
        std::fs::write(&empty, "# only a comment\n").unwrap();
        assert_eq!(run(&core, batch(&empty)).await, error::SUCCESS);
        assert_eq!(
            run(&core, batch(&env.dir.path().join("missing.txt"))).await,
            error::ERROR
        );
    }

    #[test]
    fn header_arguments_are_split_trimmed_and_validated_without_echoing_values() {
        assert_eq!(
            parse_header_arg("X-A: b:c").unwrap(),
            ("X-A".to_string(), "b:c".to_string())
        );
        assert_eq!(
            parse_header_arg("X-Empty:").unwrap(),
            ("X-Empty".to_string(), String::new())
        );
        for bad in [": value", "no-colon", "Bad Name: v", "Bad\r\nName: v"] {
            assert!(parse_header_arg(bad).is_err(), "{bad:?}");
        }
        let err = parse_header_arg("Cookie: sid=SECRET\r\nX-Injected: 1").unwrap_err();
        let message = err.to_string();
        assert!(
            !message.contains("SECRET") && !message.contains("Injected"),
            "{message}"
        );
    }

    #[test]
    fn status_filter_accepts_known_names_case_insensitively() {
        assert_eq!(parse_status_arg(None).unwrap(), Vec::new());
        assert_eq!(parse_status_arg(Some("")).unwrap(), Vec::new());
        assert_eq!(
            parse_status_arg(Some("pending, Error")).unwrap(),
            vec![DownloadStatus::Pending, DownloadStatus::Error]
        );
        assert!(parse_status_arg(Some("bogus")).is_err());
    }

    #[test]
    fn move_flags_become_one_operation() {
        let id = Uuid::new_v4();
        let id_text = id.to_string();
        assert_eq!(
            move_op_from_args(true, false, None, None).unwrap(),
            MoveOp::ToTop
        );
        assert_eq!(
            move_op_from_args(false, true, None, None).unwrap(),
            MoveOp::ToBottom
        );
        assert_eq!(
            move_op_from_args(false, false, Some(&id_text), None).unwrap(),
            MoveOp::Before { id }
        );
        assert_eq!(
            move_op_from_args(false, false, None, Some("archive")).unwrap(),
            MoveOp::Folder {
                folder: "archive".to_string()
            }
        );
        for err in [
            move_op_from_args(false, false, None, None).unwrap_err(),
            move_op_from_args(false, false, Some("not-a-uuid"), None).unwrap_err(),
        ] {
            assert_eq!(err.code, error::INVALID_INPUT, "{}", err.message);
        }
    }
}
