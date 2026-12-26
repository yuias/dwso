//! Commands for the configuration, folders, scripts, logs, reports, and for
//! moving the queue and the configuration in and out. They run in this process
//! against the files it loaded; a command that a running host should take over
//! is routed before it gets here.
//!
//! Edits to `config.toml` go through [`host::update_config`], the one sequence
//! (copy, validate, save, swap) that the control pipe uses too, so the exit
//! code for a refused change is the same whichever way it ran. `import config`
//! and `test reset-config` replace the file wholesale instead, after the same
//! validation.

use super::error::{self, CliError, exit_code_for};
use super::handler_tasks::{parse_task_id, request};
use super::output;
use super::{
    Commands, ConfigAction, DEFAULT_FOLDER_KEEP, DEFAULT_FOLDER_REPLACE, DebugAction, ExportAction,
    FolderAction, ImportAction, ScriptAction, TestAction,
};
use crate::app::bootstrap::Core;
use crate::app::config::{Config, DEFAULT_FOLDER_NAME, Folder, ValidationError};
use crate::app::config_keys::{parse_bool, parse_number};
use crate::app::logging::{self, LogLevel};
use crate::download::completion_log::CompletedEntry;
use crate::download::enqueue::{
    EnqueueOptions, build_task, resolve_folder_id, resolve_target_folder,
};
use crate::download::store;
use crate::download::task::{DownloadStatus, DownloadTask};
use crate::host::{self, Refusal};
use crate::ipc::protocol::{ControlErrorCode, ControlRequest, ControlResponse};
use crate::paths::ConfigDir;
use crate::script::engine::{ScriptEngine, timeout_from_secs};
use crate::script::events::{BeforeRequestContext, HookEvent};
use crate::script::loader::scan_script_files;
use crate::script::vm::VmLimits;
use crate::ui::queue_ops;
use crate::util::format::format_size;
use crate::util::redact::display_header_value;
use anyhow::Context;
use chrono::{DateTime, Utc};
use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::fs::File;
use std::io::{BufRead, BufReader, Seek, SeekFrom};
use std::path::PathBuf;
use std::time::Duration;

type Outcome = Result<i32, CliError>;

/// How many lines `logs` shows without `-n`.
const DEFAULT_LOG_LINES: usize = 50;

/// How often `logs -f` looks for new data at the end of the file.
const FOLLOW_POLL: Duration = Duration::from_millis(100);

/// Runs a configuration, folder, script, report, or data command and returns
/// its exit code. Any other command comes back unchanged for the next handler.
pub async fn handle(command: Commands, core: &Core) -> Result<i32, Commands> {
    let result = match command {
        Commands::Config { action } => config(core, action).await,
        Commands::Logs {
            follow,
            level,
            lines,
        } => logs(core, follow, level, lines).await,
        Commands::History {
            today,
            folder,
            json,
        } => history(core, today, folder, json),
        Commands::Stats { folder, json } => stats(core, folder, json).await,
        Commands::Debug { action } => debug(core, action).await,
        Commands::Script { action } => script(core, action).await,
        Commands::Folder { action } => folder(core, action).await,
        Commands::Export { action } => export(core, action).await,
        Commands::Import { action } => import(core, action).await,
        Commands::Test { action } => test(core, action).await,
        other => return Err(other),
    };
    Ok(result.unwrap_or_else(|e| {
        eprintln!("Error: {}", e.message);
        e.code
    }))
}

fn refused((code, message): Refusal) -> CliError {
    CliError::new(exit_code_for(code), message)
}

fn invalid(message: impl Into<String>) -> Refusal {
    (ControlErrorCode::InvalidInput, message.into())
}

fn not_found(message: impl Into<String>) -> Refusal {
    (ControlErrorCode::NotFound, message.into())
}

/// Changes `config.toml` through the shared update sequence. Refuses up front
/// when the file did not load, because the defaults in memory are not the
/// user's configuration.
async fn update_config(
    core: &Core,
    mutate: impl FnOnce(&mut Config) -> Result<(), Refusal>,
) -> Result<(), CliError> {
    core.require_config_writable()
        .map_err(|message| CliError::new(error::ERROR, message))?;
    host::update_config(&core.state, &core.manager, mutate)
        .await
        .map_err(refused)
}

fn require_writable(core: &Core) -> Result<(), CliError> {
    core.require_writable()
        .map_err(|message| CliError::new(error::ERROR, message))
}

/// Reads a file named on the command line, with the message the other
/// file-reading commands use for a missing one.
fn read_input(path: &str) -> Result<String, CliError> {
    std::fs::read_to_string(path).map_err(|e| match e.kind() {
        std::io::ErrorKind::NotFound => {
            CliError::new(error::ERROR, format!("File not found: {path}"))
        }
        _ => CliError::from(anyhow::Error::new(e).context(format!("failed to read {path}"))),
    })
}

fn print_json(value: &impl serde::Serialize) -> Result<(), CliError> {
    println!(
        "{}",
        serde_json::to_string_pretty(value).context("encode JSON output")?
    );
    Ok(())
}

// ========== config ==========

async fn config(core: &Core, action: ConfigAction) -> Outcome {
    match action {
        ConfigAction::Get { key } => {
            let value = core
                .state
                .config
                .read()
                .await
                .get_value(&key)
                .map_err(|e| CliError::invalid_input(format!("{e:#}")))?;
            println!("{value}");
        }
        ConfigAction::Set { key, value } => {
            update_config(core, |config| {
                config
                    .set_value(&key, &value)
                    .map_err(|e| invalid(format!("{e:#}")))
            })
            .await?;
            println!("Configuration updated: {key} = {value}");
        }
        ConfigAction::Show { json } => {
            let config = core.state.config.read().await;
            print!("{}", render_config(&config, json)?);
        }
    }
    Ok(error::SUCCESS)
}

/// The configuration as TOML (the file's own format) or JSON with the same
/// keys. Folder default headers are masked like task headers. The hidden
/// `scripts.heap_limit_factor` is left out: it is not one of the dotted keys,
/// so it is not part of what `config show` documents.
fn render_config(config: &Config, json: bool) -> Result<String, CliError> {
    let mut shown = config.clone();
    shown.scripts.heap_limit_factor = None;
    for folder in shown.folders.values_mut() {
        for (name, value) in &mut folder.default_headers {
            *value = display_header_value(name, value).to_string();
        }
    }
    if json {
        let mut text = serde_json::to_string_pretty(&shown).context("encode config")?;
        text.push('\n');
        Ok(text)
    } else {
        Ok(toml::to_string(&shown).context("encode config")?)
    }
}

// ========== logs ==========

/// Whether `logs` shows `line` under a minimum level. A line that does not
/// parse as a log line is always shown, because its level is unknown.
fn keep_line(min: Option<LogLevel>, line: &str) -> bool {
    match (min, logging::parse_line(line)) {
        (Some(min), Ok(entry)) => entry.level >= min,
        _ => true,
    }
}

/// The last `count` non-empty lines of `text` that pass the level filter.
fn last_lines(text: &str, min: Option<LogLevel>, count: usize) -> Vec<&str> {
    let kept: Vec<&str> = text
        .lines()
        .filter(|line| !line.is_empty() && keep_line(min, line))
        .collect();
    kept[kept.len().saturating_sub(count)..].to_vec()
}

async fn logs(core: &Core, follow: bool, level: Option<String>, lines: Option<usize>) -> Outcome {
    let min = level
        .as_deref()
        .map(logging::parse_level)
        .transpose()
        .map_err(|e| CliError::invalid_input(format!("{e:#}")))?;
    let dir = &core.state.config_dir;
    let Some(file) = logging::current_file(dir).context("find the log file")? else {
        return Err(CliError::new(
            error::ERROR,
            format!("Log file not found in {}", dir.logs_dir().display()),
        ));
    };

    if follow {
        // Positioned at the end before the notice, so a line written after the
        // notice is never skipped.
        let mut tail = LogTail::open(file).context("open the log file")?;
        println!("Following log file (Ctrl+C to stop)...");
        return tokio::select! {
            result = follow_forever(dir, &mut tail, min) => match result? {},
            _ = tokio::signal::ctrl_c() => Ok(error::SUCCESS),
        };
    }

    let data = std::fs::read(&file).with_context(|| format!("read {}", file.display()))?;
    let text = String::from_utf8_lossy(&data);
    let shown = last_lines(&text, min, lines.unwrap_or(DEFAULT_LOG_LINES));
    for line in &shown {
        println!("{line}");
    }
    // On stderr so stdout stays the log lines only.
    eprintln!("({} lines shown)", shown.len());
    Ok(error::SUCCESS)
}

async fn follow_forever(
    dir: &ConfigDir,
    tail: &mut LogTail,
    min: Option<LogLevel>,
) -> anyhow::Result<std::convert::Infallible> {
    loop {
        for line in tail.poll(dir).context("read the log file")? {
            if keep_line(min, &line) {
                println!("{line}");
            }
        }
        tokio::time::sleep(FOLLOW_POLL).await;
    }
}

/// Reads the lines appended to an app log file, like `tail -f`. When a newer
/// log file exists (the UTC day changed), it continues with that file from its
/// start, so no line written after the switch is missed.
struct LogTail {
    path: PathBuf,
    reader: BufReader<File>,
    /// The start of a line the writer has not finished yet.
    pending: Vec<u8>,
}

impl LogTail {
    /// Opens `path` positioned at its end.
    fn open(path: PathBuf) -> std::io::Result<Self> {
        let mut file = File::open(&path)?;
        file.seek(SeekFrom::End(0))?;
        Ok(Self {
            path,
            reader: BufReader::new(file),
            pending: Vec::new(),
        })
    }

    /// Every complete line available now, without the line ending.
    fn poll(&mut self, dir: &ConfigDir) -> std::io::Result<Vec<String>> {
        let mut lines = Vec::new();
        loop {
            self.read_available(&mut lines)?;
            let Some(latest) = logging::current_file(dir)? else {
                break;
            };
            if latest == self.path {
                break;
            }
            let Ok(next) = File::open(&latest) else {
                break;
            };
            // The old file may have gained lines between the end-of-file above
            // and the check for a newer file; read them before leaving it.
            self.read_available(&mut lines)?;
            if !self.pending.is_empty() {
                lines.push(Self::text(&std::mem::take(&mut self.pending)));
            }
            self.path = latest;
            self.reader = BufReader::new(next);
        }
        lines.retain(|line| !line.is_empty());
        Ok(lines)
    }

    fn read_available(&mut self, lines: &mut Vec<String>) -> std::io::Result<()> {
        while self.reader.read_until(b'\n', &mut self.pending)? > 0 {
            if self.pending.ends_with(b"\n") {
                lines.push(Self::text(&std::mem::take(&mut self.pending)));
            }
        }
        Ok(())
    }

    fn text(bytes: &[u8]) -> String {
        String::from_utf8_lossy(bytes)
            .trim_end_matches(['\r', '\n'])
            .to_string()
    }
}

// ========== history and stats ==========

/// The entries of the completion log files, oldest file first, optionally only
/// the file of `now`'s UTC day (as it is named) and only the folder with the
/// given key. The directory also holds the application log, which is not a
/// completion log, hence the file name prefix. An entry that does not parse is
/// logged and skipped.
fn read_completion_log(
    dir: &ConfigDir,
    today: Option<DateTime<Utc>>,
    folder: Option<&str>,
) -> anyhow::Result<Vec<CompletedEntry>> {
    let logs = dir.logs_dir();
    let read = match std::fs::read_dir(&logs) {
        Ok(read) => read,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(e) => return Err(anyhow::Error::new(e).context(format!("read {}", logs.display()))),
    };
    let today_name = today.map(|now| format!("completed-{}.jsonl", now.format("%Y%m%d")));
    let mut names = Vec::new();
    for entry in read {
        let entry = entry?;
        let name = entry.file_name().to_string_lossy().into_owned();
        if name.starts_with("completed-")
            && name.ends_with(".jsonl")
            && !entry.file_type()?.is_dir()
            && today_name.as_ref().is_none_or(|today| *today == name)
        {
            names.push(name);
        }
    }
    names.sort();

    let mut entries = Vec::new();
    for name in names {
        let path = logs.join(&name);
        let data = std::fs::read(&path).with_context(|| format!("read {}", path.display()))?;
        for line in String::from_utf8_lossy(&data).lines() {
            if line.trim().is_empty() {
                continue;
            }
            match serde_json::from_str::<CompletedEntry>(line) {
                Ok(entry) if folder.is_none_or(|f| entry.folder_id == f) => entries.push(entry),
                Ok(_) => {}
                Err(e) => {
                    tracing::warn!(file = %name, error = %e, "failed to parse completion entry")
                }
            }
        }
    }
    Ok(entries)
}

fn history(core: &Core, today: bool, folder: Option<String>, json: bool) -> Outcome {
    let entries = read_completion_log(
        &core.state.config_dir,
        today.then(Utc::now),
        folder.as_deref(),
    )?;
    if entries.is_empty() {
        println!("No completion history found");
        return Ok(error::SUCCESS);
    }
    if json {
        print_json(&entries)?;
        return Ok(error::SUCCESS);
    }
    println!("Completion History ({} entries)\n", entries.len());
    for entry in &entries {
        let symbol = if entry.status == "completed" {
            "✓"
        } else {
            "✗"
        };
        let duration = entry
            .duration_secs
            .map_or_else(|| "N/A".to_string(), |d| format!("{d:.1}s"));
        println!(
            "{symbol} {} [{}] {duration}",
            entry.filename, entry.folder_id
        );
        if let Some(error) = &entry.error_message {
            println!("  Error: {error}");
        }
    }
    Ok(error::SUCCESS)
}

async fn stats(core: &Core, folder: Option<String>, json: bool) -> Outcome {
    let tasks = core.manager.get_all_downloads().await;
    let count = |status: DownloadStatus| tasks.iter().filter(|t| t.status == status).count();
    let total_bytes: u64 = tasks.iter().filter_map(|t| t.size).sum();
    let downloaded_bytes: u64 = tasks.iter().map(|t| t.downloaded).sum();

    let entries = read_completion_log(&core.state.config_dir, None, folder.as_deref())?;
    let completed = entries.iter().filter(|e| e.status == "completed").count();
    let errors = entries.len() - completed;
    let total_duration: f64 = entries
        .iter()
        .filter(|e| e.status == "completed")
        .filter_map(|e| e.duration_secs)
        .sum();
    let average = if completed > 0 {
        total_duration / completed as f64
    } else {
        0.0
    };

    if json {
        print_json(&serde_json::json!({
            "queue": {
                "total": tasks.len(),
                "pending": count(DownloadStatus::Pending),
                "downloading": count(DownloadStatus::Downloading),
                "paused": count(DownloadStatus::Paused),
                "completed": count(DownloadStatus::Completed),
                "error": count(DownloadStatus::Error),
            },
            "bytes": { "total": total_bytes, "downloaded": downloaded_bytes },
            "history": {
                "completed": completed,
                "errors": errors,
                "avg_duration_secs": average,
            },
        }))?;
        return Ok(error::SUCCESS);
    }
    println!("Download Statistics\n");
    println!("Queue:");
    println!("  Total: {}", tasks.len());
    println!("  Pending: {}", count(DownloadStatus::Pending));
    println!("  Downloading: {}", count(DownloadStatus::Downloading));
    println!("  Paused: {}", count(DownloadStatus::Paused));
    println!("  Completed: {}", count(DownloadStatus::Completed));
    println!("  Error: {}", count(DownloadStatus::Error));
    println!("\nBytes:");
    println!("  Total: {}", format_size(total_bytes));
    println!("  Downloaded: {}", format_size(downloaded_bytes));
    println!("\nHistory (all-time):");
    println!("  Completed: {completed}");
    println!("  Errors: {errors}");
    if completed > 0 {
        println!("  Avg Duration: {average:.1}s");
    }
    Ok(error::SUCCESS)
}

// ========== debug ==========

async fn debug(core: &Core, action: DebugAction) -> Outcome {
    match action {
        DebugAction::ManagerState { json } => debug_manager_state(core, json).await,
        DebugAction::FolderSlots { json } => debug_folder_slots(core, json).await,
        DebugAction::Task { id, json } => debug_task(core, id, json).await,
        DebugAction::ValidateConfig => debug_validate_config(core).await,
        DebugAction::CheckQueue { json } => debug_check_queue(core, json).await,
    }
}

async fn debug_manager_state(core: &Core, json: bool) -> Outcome {
    let tasks = core.manager.get_all_downloads().await;
    let active = core.manager.get_active_count().await;
    if json {
        print_json(&serde_json::json!({
            "total_tasks": tasks.len(),
            "active_downloads": active,
            "task_ids": tasks.iter().map(|t| t.id).collect::<Vec<_>>(),
        }))?;
        return Ok(error::SUCCESS);
    }
    println!("Download Manager State\n");
    println!("Total Tasks: {}", tasks.len());
    println!("Active Downloads: {active}");
    println!("\nTask IDs:");
    for task in &tasks {
        println!("  {} - {} ({:?})", task.id, task.filename, task.status);
    }
    Ok(error::SUCCESS)
}

async fn debug_folder_slots(core: &Core, json: bool) -> Outcome {
    let mut by_folder: BTreeMap<String, Vec<DownloadTask>> = BTreeMap::new();
    for task in core.manager.get_all_downloads().await {
        by_folder
            .entry(task.folder_id.clone())
            .or_default()
            .push(task);
    }
    let active = |tasks: &[DownloadTask]| {
        tasks
            .iter()
            .filter(|t| t.status == DownloadStatus::Downloading)
            .count()
    };
    if json {
        let folders: BTreeMap<_, _> = by_folder
            .iter()
            .map(|(id, tasks)| {
                (
                    id,
                    serde_json::json!({
                        "total": tasks.len(),
                        "active": active(tasks),
                        "task_ids": tasks.iter().map(|t| t.id).collect::<Vec<_>>(),
                    }),
                )
            })
            .collect();
        print_json(&folders)?;
        return Ok(error::SUCCESS);
    }
    println!("Folder Slot States\n");
    for (id, tasks) in &by_folder {
        println!(
            "Folder: {id} (Total: {}, Active: {})",
            tasks.len(),
            active(tasks)
        );
        for task in tasks {
            println!("  {} - {} ({:?})", task.id, task.filename, task.status);
        }
        println!();
    }
    Ok(error::SUCCESS)
}

async fn debug_task(core: &Core, id: String, json: bool) -> Outcome {
    let id = parse_task_id(&id)?;
    let task = core
        .manager
        .get_by_id(id)
        .await
        .ok_or_else(|| CliError::new(error::NOT_FOUND, "Task not found"))?;
    if json {
        output::render_task(task, false, true, false);
        return Ok(error::SUCCESS);
    }

    println!("Task Details\n");
    println!("ID: {}", task.id);
    println!("URL: {}", task.url);
    println!("Filename: {}", task.filename);
    println!("Folder: {}", task.folder_id);
    println!("Save Path: {}", task.save_path.display());
    println!("Status: {:?}", task.status);
    println!(
        "Size: {}",
        task.size.map_or_else(|| "Unknown".to_string(), format_size)
    );
    println!("Downloaded: {}", format_size(task.downloaded));
    println!("Priority: {}", task.priority);
    println!("Resume Supported: {}", task.resume_supported);
    println!("Retry Count: {}", task.retry_count);
    println!("\nTimestamps:");
    println!("  Created: {}", output::local_time(task.created_at));
    if let Some(started) = task.started_at {
        println!("  Started: {}", output::local_time(started));
    }
    if let Some(completed) = task.completed_at {
        println!("  Completed: {}", output::local_time(completed));
    }
    if let Some(etag) = &task.etag {
        println!("\nETag: {etag}");
    }
    if let Some(last_modified) = &task.last_modified {
        println!("Last-Modified: {last_modified}");
    }
    if let Some(error) = &task.error_message {
        println!("\nError: {error}");
    }
    if !task.headers.is_empty() {
        println!("\nHeaders:");
        for (name, value) in &task.headers {
            println!("  {name}: {}", display_header_value(name, value));
        }
    }
    Ok(error::SUCCESS)
}

async fn debug_validate_config(core: &Core) -> Outcome {
    let config = core.state.config.read().await;
    let dir = &core.state.config_dir;
    println!("Validating Configuration...\n");

    let mut issues = Vec::new();
    if let Some(e) = &core.config_error {
        issues.push(format!("config.toml could not be loaded: {e}"));
    }
    if !config.download.default_directory.exists() {
        issues.push(format!(
            "Default directory does not exist: {}",
            config.download.default_directory.display()
        ));
    }
    if config.download.max_concurrent == 0 {
        issues.push("max_concurrent cannot be 0".to_string());
    }
    if config.scripts.enabled {
        let scripts = dir.resolve_relative(&config.scripts.directory);
        if !scripts.exists() {
            issues.push(format!(
                "Scripts directory does not exist: {}",
                scripts.display()
            ));
        }
    }
    for (id, folder) in &config.folders {
        if !folder.save_path.exists() {
            issues.push(format!(
                "Folder '{id}' save path does not exist: {}",
                folder.save_path.display()
            ));
        }
    }

    if issues.is_empty() {
        println!("✓ Configuration is valid");
        return Ok(error::SUCCESS);
    }
    println!("✗ Configuration has {} issue(s):\n", issues.len());
    for (i, issue) in issues.iter().enumerate() {
        println!("{}. {issue}", i + 1);
    }
    Ok(error::ERROR)
}

async fn debug_check_queue(core: &Core, json: bool) -> Outcome {
    let tasks = core.manager.get_all_downloads().await;
    let mut issues = Vec::new();
    if let Some(e) = &core.queue_error {
        issues.push(format!("queue.json could not be loaded: {e}"));
    }
    let mut seen = BTreeSet::new();
    for task in &tasks {
        if !seen.insert(task.id) {
            issues.push(format!("Duplicate task ID: {}", task.id));
        }
    }
    for task in &tasks {
        if !task.save_path.exists() && !task.save_path.parent().is_some_and(|p| p.exists()) {
            issues.push(format!(
                "Task {} has invalid save path: {}",
                task.id,
                task.save_path.display()
            ));
        }
    }
    for task in &tasks {
        if task.url.is_empty() {
            issues.push(format!("Task {} has empty URL", task.id));
        }
    }

    if json {
        print_json(&serde_json::json!({
            "total_tasks": tasks.len(),
            "issues": issues,
            "is_valid": issues.is_empty(),
        }))?;
    } else {
        println!("Queue Integrity Check\n");
        println!("Total Tasks: {}", tasks.len());
        if issues.is_empty() {
            println!("\n✓ Queue is valid");
        } else {
            println!("\n✗ Found {} issue(s):\n", issues.len());
            for (i, issue) in issues.iter().enumerate() {
                println!("{}. {issue}", i + 1);
            }
        }
    }
    Ok(if issues.is_empty() {
        error::SUCCESS
    } else {
        error::ERROR
    })
}

// ========== script ==========

async fn script(core: &Core, action: ScriptAction) -> Outcome {
    match action {
        ScriptAction::List { enabled_only, json } => script_list(core, enabled_only, json).await,
        ScriptAction::Enable { name } => script_set_enabled(core, name, true).await,
        ScriptAction::Disable { name } => script_set_enabled(core, name, false).await,
        ScriptAction::Test { name, event, url } => script_test(core, name, event, url).await,
        // Only reached without a daemon: a running one gets the command routed
        // to it, so here there is nothing to reload.
        ScriptAction::Reload => {
            println!("No dwso daemon is running; there is nothing to reload.");
            println!("Start one with 'dwso --headless' to enable live script reload.");
            Ok(error::SUCCESS)
        }
    }
}

async fn script_list(core: &Core, enabled_only: bool, json: bool) -> Outcome {
    let config = core.state.config.read().await;
    if !config.scripts.enabled {
        println!("Scripts are globally disabled");
        return Ok(error::SUCCESS);
    }
    let dir = core
        .state
        .config_dir
        .resolve_relative(&config.scripts.directory);
    if !dir.is_dir() {
        return Err(CliError::new(
            error::ERROR,
            format!("Scripts directory does not exist: {}", dir.display()),
        ));
    }

    // A script that is not listed is enabled.
    let scripts: Vec<(String, bool)> = scan_script_files(&dir)
        .into_iter()
        .map(|name| {
            let enabled = config.scripts.files.get(&name).copied().unwrap_or(true);
            (name, enabled)
        })
        .filter(|(_, enabled)| *enabled || !enabled_only)
        .collect();

    if json {
        let items: Vec<_> = scripts
            .iter()
            .map(|(name, enabled)| serde_json::json!({ "name": name, "enabled": enabled }))
            .collect();
        print_json(&items)?;
        return Ok(error::SUCCESS);
    }
    println!("Scripts ({} total)\n", scripts.len());
    for (name, enabled) in &scripts {
        let status = if *enabled {
            "✓ enabled "
        } else {
            "✗ disabled"
        };
        println!("{status} {name}");
    }
    Ok(error::SUCCESS)
}

async fn script_set_enabled(core: &Core, name: String, enabled: bool) -> Outcome {
    core.require_config_writable()
        .map_err(|message| CliError::new(error::ERROR, message))?;
    let message = match request(core, ControlRequest::SetScriptEnabled { name, enabled }).await? {
        ControlResponse::Ok { message } => message,
        other => {
            return Err(CliError::new(
                error::ERROR,
                format!("unexpected reply: {other:?}"),
            ));
        }
    };
    println!("{message}");
    println!("Saved. Takes effect the next time dwso starts.");
    Ok(error::SUCCESS)
}

/// Loads one script into a fresh engine and runs its beforeRequest handlers on
/// a context that holds only the URL. The enable maps are ignored: the script
/// named is the one under test. The other events are recognized but not run.
async fn script_test(core: &Core, name: String, event: String, url: String) -> Outcome {
    let config = core.state.config.read().await.clone();
    if name.is_empty() || name.contains(['\\', '/']) {
        return Err(CliError::invalid_input(format!(
            "invalid script name: {name:?}"
        )));
    }
    let path = core
        .state
        .config_dir
        .resolve_relative(&config.scripts.directory)
        .join(&name);
    // As the loader does: a symlink is not a script.
    if !std::fs::symlink_metadata(&path).is_ok_and(|m| m.is_file()) {
        return Err(CliError::new(
            error::NOT_FOUND,
            format!("Script not found: {name}"),
        ));
    }
    let Some(hook) = parse_event(&event) else {
        return Err(CliError::invalid_input(format!(
            "Invalid event: {event}. Valid events: beforeRequest, headersReceived, completed, errorOccurred, progress"
        )));
    };

    println!("Testing script: {name}");
    println!("Event: {}", hook.name());
    println!("URL: {url}\n");

    // The VM is not `Send` and runs scripts synchronously, so it gets its own
    // thread, as the script executor does.
    let report = tokio::task::spawn_blocking(move || -> anyhow::Result<String> {
        let mut engine = ScriptEngine::new(
            timeout_from_secs(config.scripts.timeout_secs),
            VmLimits::with_heap_growth_factor(config.scripts.heap_growth_factor()),
        )?;
        engine.load_script(&path)?;
        if hook != HookEvent::BeforeRequest {
            return Ok(
                "Note: Only 'beforeRequest' event is currently supported for testing\n".to_string(),
            );
        }
        let mut ctx = BeforeRequestContext {
            url,
            headers: HashMap::new(),
            user_agent: None,
            download_id: None,
        };
        let proceed = engine.execute_handlers(hook, &mut ctx, &HashMap::new())?;
        let mut report = format!(
            "Execution result: {}\n\nModified context:\n  URL: {}\n",
            if proceed { "Continue" } else { "Stop" },
            ctx.url
        );
        if let Some(user_agent) = &ctx.user_agent {
            report.push_str(&format!("  User-Agent: {user_agent}\n"));
        }
        if !ctx.headers.is_empty() {
            report.push_str("  Headers:\n");
            let sorted: BTreeMap<_, _> = ctx.headers.iter().collect();
            for (name, value) in sorted {
                report.push_str(&format!(
                    "    {name}: {}\n",
                    display_header_value(name, value)
                ));
            }
        }
        Ok(report)
    })
    .await
    .context("script test task failed")??;
    print!("{report}");
    Ok(error::SUCCESS)
}

/// Event names as the command line takes them: the script API's names plus the
/// snake_case spelling.
fn parse_event(arg: &str) -> Option<HookEvent> {
    HookEvent::parse(match arg {
        "before_request" => "beforeRequest",
        "headers_received" => "headersReceived",
        "error_occurred" => "errorOccurred",
        other => other,
    })
}

// ========== folder ==========

async fn folder(core: &Core, action: FolderAction) -> Outcome {
    match action {
        FolderAction::List { json } => folder_list(core, json).await,
        FolderAction::Create {
            id,
            path,
            auto_start,
        } => folder_create(core, id, path, auto_start).await,
        FolderAction::Show { id, json } => folder_show(core, id, json).await,
        FolderAction::Config { id, set } => folder_config(core, id, set).await,
        FolderAction::Delete { id } => folder_delete(core, id).await,
    }
}

async fn folder_list(core: &Core, json: bool) -> Outcome {
    let config = core.state.config.read().await;
    let entries = config.sorted_folder_entries();
    if json {
        let items: Vec<_> = entries
            .iter()
            .map(|(id, _)| {
                let f = &config.folders[id];
                serde_json::json!({
                    "id": id,
                    "name": f.name,
                    "save_path": f.save_path.display().to_string(),
                    "auto_date_directory": f.auto_date_directory,
                    "auto_start_downloads": f.auto_start_downloads,
                    "scripts_enabled": f.scripts_enabled,
                    "max_concurrent": f.max_concurrent,
                })
            })
            .collect();
        print_json(&items)?;
        return Ok(error::SUCCESS);
    }
    if entries.is_empty() {
        println!("No folders configured");
        return Ok(error::SUCCESS);
    }
    println!("Folders ({} total)\n", entries.len());
    for (id, _) in &entries {
        let f = &config.folders[id];
        println!("Name: {}", f.name);
        println!("  ID: {id}");
        println!("  Path: {}", f.save_path.display());
        println!("  Auto-Date Directory: {}", f.auto_date_directory);
        println!("  Auto-Start: {}", f.auto_start_downloads);
        if let Some(enabled) = f.scripts_enabled {
            println!(
                "  Scripts: {}",
                if enabled { "enabled" } else { "disabled" }
            );
        }
        if let Some(max_concurrent) = f.max_concurrent {
            println!("  Max Concurrent: {max_concurrent}");
        }
        println!();
    }
    Ok(error::SUCCESS)
}

async fn folder_create(core: &Core, name: String, path: String, auto_start: bool) -> Outcome {
    // A relative path would mean another directory for a daemon started
    // somewhere else.
    let save_path = std::path::absolute(&path)
        .map_err(|e| CliError::invalid_input(format!("invalid path {path:?}: {e}")))?;
    update_config(core, |config| {
        if config.folders.values().any(|f| f.name == name) {
            return Err(invalid(format!("Folder '{name}' already exists")));
        }
        std::fs::create_dir_all(&save_path).map_err(|e| {
            (
                ControlErrorCode::Internal,
                format!("failed to create {}: {e}", save_path.display()),
            )
        })?;
        config.folders.insert(
            Config::generate_folder_id(),
            Folder {
                name: name.clone(),
                save_path: save_path.clone(),
                auto_start_downloads: auto_start,
                ..Folder::default()
            },
        );
        Ok(())
    })
    .await?;
    println!("Created folder: {name}");
    println!("  Path: {}", save_path.display());
    println!("  Auto-Start: {auto_start}");
    Ok(error::SUCCESS)
}

async fn folder_show(core: &Core, id: String, json: bool) -> Outcome {
    let config = core.state.config.read().await;
    let key = resolve_folder_id(&config, &id)
        .ok_or_else(|| CliError::new(error::NOT_FOUND, format!("Folder '{id}' not found")))?;
    let f = &config.folders[&key];
    // Default headers can hold credentials; mask them like task headers.
    let headers: BTreeMap<&String, &str> = f
        .default_headers
        .iter()
        .map(|(name, value)| (name, display_header_value(name, value)))
        .collect();

    if json {
        print_json(&serde_json::json!({
            "id": key,
            "name": f.name,
            "save_path": f.save_path.display().to_string(),
            "auto_date_directory": f.auto_date_directory,
            "auto_start_downloads": f.auto_start_downloads,
            "scripts_enabled": f.scripts_enabled,
            "max_concurrent": f.max_concurrent,
            "user_agent": f.user_agent,
            "default_headers": headers,
            "script_files": f.script_files,
        }))?;
        return Ok(error::SUCCESS);
    }
    println!("Folder: {}\n", f.name);
    println!("Save Path: {}", f.save_path.display());
    println!("Auto-Date Directory: {}", f.auto_date_directory);
    println!("Auto-Start Downloads: {}", f.auto_start_downloads);
    match f.scripts_enabled {
        Some(enabled) => println!("Scripts Enabled: {enabled}"),
        None => println!("Scripts Enabled: (inherit from application)"),
    }
    match f.max_concurrent {
        Some(max) => println!("Max Concurrent: {max}"),
        None => println!("Max Concurrent: (inherit from application)"),
    }
    if let Some(user_agent) = &f.user_agent {
        println!("User-Agent: {user_agent}");
    }
    if !headers.is_empty() {
        println!("\nDefault Headers:");
        for (name, value) in &headers {
            println!("  {name}: {value}");
        }
    }
    if let Some(files) = f.script_files.as_ref().filter(|files| !files.is_empty()) {
        println!("\nScript Files:");
        for (name, enabled) in files {
            println!(
                "  {name} - {}",
                if *enabled { "enabled" } else { "disabled" }
            );
        }
    }
    Ok(error::SUCCESS)
}

async fn folder_config(core: &Core, id: String, set: String) -> Outcome {
    // Split at the first '=' only, so a value such as a user agent can hold one.
    let (key, value) = set
        .split_once('=')
        .ok_or_else(|| CliError::invalid_input("Invalid format. Expected: key=value"))?;
    let (key, value) = (key.trim(), value.trim());

    update_config(core, |config| {
        let folder_key = resolve_folder_id(config, &id)
            .ok_or_else(|| not_found(format!("Folder '{id}' not found")))?;
        let folder = config
            .folders
            .get_mut(&folder_key)
            .expect("resolve_folder_id returns an existing key");
        let bool_value = || parse_bool(value).map_err(|e| invalid(format!("{e:#}")));
        match key {
            "auto_date_directory" => folder.auto_date_directory = bool_value()?,
            "auto_start_downloads" => folder.auto_start_downloads = bool_value()?,
            "scripts_enabled" => folder.scripts_enabled = Some(bool_value()?),
            "max_concurrent" => {
                folder.max_concurrent =
                    Some(parse_number(value).map_err(|e| invalid(format!("{e:#}")))?);
            }
            "user_agent" => folder.user_agent = Some(value.to_string()),
            _ => {
                return Err(invalid(format!(
                    "Unknown configuration key: {key}. Valid keys: auto_date_directory, auto_start_downloads, max_concurrent, scripts_enabled, user_agent"
                )));
            }
        }
        Ok(())
    })
    .await?;
    println!("Updated {key} to {value}");
    Ok(error::SUCCESS)
}

async fn folder_delete(core: &Core, id: String) -> Outcome {
    // An unloaded queue is empty in memory: saving it would overwrite the
    // file, and the folder's downloads would stay behind unseen.
    require_writable(core)?;
    let (key, name) = {
        let config = core.state.config.read().await;
        let key = resolve_folder_id(&config, &id)
            .ok_or_else(|| refused(not_found(format!("Folder '{id}' not found"))))?;
        // The next load would create a new default folder under another key
        // and leave the tasks of this one without a folder.
        if config.is_default_folder(&key) {
            return Err(refused(invalid("Cannot delete the default folder")));
        }
        let name = config.folder_name(&key);
        (key, name)
    };

    // The downloads go first: if the config cannot be saved, the folder stays
    // and is merely empty, while the other order could leave downloads that no
    // list shows. No host runs for this config directory (see `remote.rs`),
    // so no removal is busy, and there is no undo on the command line.
    let (_, report) = queue_ops::delete_folder_tasks(&core.manager, &key).await;
    if report.busy > 0 {
        return Err(CliError::new(
            error::ERROR,
            format!("{} download(s) of the folder are busy", report.busy),
        ));
    }
    if report.affected > 0 {
        core.manager
            .save_to_store()
            .await
            .context("failed to save the queue")?;
    }
    update_config(core, |config| {
        config.folders.remove(&key);
        Ok(())
    })
    .await?;
    println!("Deleted folder: {name}");
    println!("Removed {} download(s) from the queue", report.affected);
    println!("Note: Files in the folder's save path were not deleted");
    Ok(error::SUCCESS)
}

// ========== export and import ==========

async fn export(core: &Core, action: ExportAction) -> Outcome {
    match action {
        ExportAction::Queue { output } => {
            // A queue that failed to load is empty here, and exporting it would
            // look like a backup of nothing.
            if core.queue_error.is_some() {
                return Err(CliError::new(
                    error::ERROR,
                    "queue.json did not load; nothing to export",
                ));
            }
            let tasks = core.manager.get_all_downloads().await;
            std::fs::write(&output, store::encode(&tasks)?)
                .with_context(|| format!("failed to write {output}"))?;
            println!("Exported {} task(s) to {output}", tasks.len());
        }
        ExportAction::Config { output } => {
            // A configuration that failed to load is only the defaults.
            core.require_config_writable().map_err(|_| {
                CliError::new(error::ERROR, "config.toml did not load; nothing to export")
            })?;
            let data =
                toml::to_string(&*core.state.config.read().await).context("encode config")?;
            std::fs::write(&output, data).with_context(|| format!("failed to write {output}"))?;
            println!("Exported configuration to {output}");
        }
    }
    Ok(error::SUCCESS)
}

async fn import(core: &Core, action: ImportAction) -> Outcome {
    match action {
        ImportAction::Queue { input } => import_queue(core, input).await,
        ImportAction::Config {
            input,
            default_folder,
        } => import_config(core, input, &default_folder).await,
    }
}

/// Checks a whole imported queue before anything is added, so a bad file
/// changes nothing.
fn validate_imported_tasks(tasks: &[DownloadTask]) -> Result<(), CliError> {
    let mut seen = BTreeSet::new();
    for (i, task) in tasks.iter().enumerate() {
        if task.id.is_nil() {
            return Err(CliError::invalid_input(format!("task {} has no id", i + 1)));
        }
        if !seen.insert(task.id) {
            return Err(CliError::invalid_input(format!(
                "task {} repeats id {}",
                i + 1,
                task.id
            )));
        }
        if task.url.is_empty() {
            return Err(CliError::invalid_input(format!(
                "task {} has an empty url",
                task.id
            )));
        }
    }
    Ok(())
}

/// Merges the tasks of a queue file into the queue; it does not replace it. It
/// needs a `queue.json` that loaded: merging into an empty stand-in and saving
/// would erase a file the user may still repair by hand.
async fn import_queue(core: &Core, input: String) -> Outcome {
    let data = read_input(&input)?;
    let tasks =
        store::decode(&data, &input).map_err(|e| CliError::invalid_input(format!("{e:#}")))?;
    validate_imported_tasks(&tasks)?;
    require_writable(core)?;

    let config = core.state.config.read().await.clone();
    let (mut imported, mut existing, mut orphaned) = (0, 0, 0);
    for mut task in tasks {
        if core.manager.get_by_id(task.id).await.is_some() {
            existing += 1;
            continue;
        }
        // Nothing runs in this process, so a stored Downloading status is stale.
        if task.status == DownloadStatus::Downloading {
            task.status = DownloadStatus::Paused;
        }
        if !config.folders.contains_key(&task.folder_id) {
            orphaned += 1;
        }
        core.manager.add_download(task).await;
        imported += 1;
    }
    if imported > 0 {
        core.manager
            .save_to_store()
            .await
            .context("failed to save the queue")?;
    }
    println!("Imported {imported} task(s) from {input}");
    if existing > 0 {
        eprintln!("Skipped {existing} task(s) already in the queue");
    }
    if orphaned > 0 {
        eprintln!(
            "Warning: {orphaned} imported task(s) belong to folders that do not exist in this configuration"
        );
    }
    Ok(error::SUCCESS)
}

/// What `import config` and `test reset-config` do with the current default
/// folder.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum DefaultFolderMode {
    Keep,
    Replace,
}

impl DefaultFolderMode {
    /// Parses `--default-folder`. It is read before any file is touched, so a
    /// bad value changes nothing.
    fn parse(value: &str) -> Result<Self, CliError> {
        match value {
            DEFAULT_FOLDER_KEEP => Ok(Self::Keep),
            DEFAULT_FOLDER_REPLACE => Ok(Self::Replace),
            _ => Err(CliError::invalid_input(format!(
                "invalid --default-folder {value:?}: expected {DEFAULT_FOLDER_KEEP} or {DEFAULT_FOLDER_REPLACE}"
            ))),
        }
    }
}

/// Applies `mode` to `next`, the configuration about to replace `config.toml`,
/// and returns the line that tells the user what happened. `current` is the
/// configuration in use, or `None` when it did not load: that one holds only an
/// in-memory default folder, which is not the user's, so there is nothing to
/// keep.
///
/// Without this, replacing the file would leave `next` without the current
/// default folder, and the next load would create a new one under a new key,
/// orphaning the queued downloads of the old one.
fn carry_default_folder(
    mode: DefaultFolderMode,
    current: Option<&Config>,
    next: &mut Config,
) -> String {
    if mode == DefaultFolderMode::Replace {
        return "Default folder: replaced".to_string();
    }
    let Some(current) = current else {
        return "Default folder: replaced (the current config.toml did not load, so there is nothing to keep)".to_string();
    };
    let Some(key) = current.find_folder_id_by_name(DEFAULT_FOLDER_NAME) else {
        return "Default folder: replaced (the current configuration has none)".to_string();
    };
    next.folders
        .retain(|other, f| f.name != DEFAULT_FOLDER_NAME || *other == key);
    // Inserted last, so it also wins over a new folder that uses the same key.
    next.folders
        .insert(key.clone(), current.folders[&key].clone());
    format!("Default folder: kept {key}")
}

/// Replaces `config.toml` with `next` after carrying the default folder over
/// and validating the merged result. The current file is not read: it only
/// matters through the configuration already in memory, so a broken
/// `config.toml` can still be replaced on purpose. Returns the summary line.
async fn replace_config(
    core: &Core,
    mode: DefaultFolderMode,
    mut next: Config,
) -> Result<String, CliError> {
    let mut current = core.state.config.write().await;
    let summary = carry_default_folder(
        mode,
        core.config_error.is_none().then_some(&*current),
        &mut next,
    );
    if let Err(errors) = next.validate() {
        return Err(CliError::invalid_input(validation_message(&errors)));
    }
    next.save(&core.state.config_dir)
        .map_err(|e| CliError::new(error::ERROR, format!("failed to save config: {e:#}")))?;
    *current = next;
    core.manager.apply_limits(&current);
    Ok(summary)
}

fn validation_message(errors: &[ValidationError]) -> String {
    errors
        .iter()
        .map(ToString::to_string)
        .collect::<Vec<_>>()
        .join(", ")
}

async fn import_config(core: &Core, input: String, default_folder: &str) -> Outcome {
    let mode = DefaultFolderMode::parse(default_folder)?;
    let data = read_input(&input)?;
    let next =
        Config::parse(&data, &input).map_err(|e| CliError::invalid_input(format!("{e:#}")))?;
    let summary = replace_config(core, mode, next).await?;
    println!("Imported configuration from {input}");
    println!("{summary}");
    println!("Note: Application restart may be required for some settings to take effect");
    Ok(error::SUCCESS)
}

// ========== test utilities ==========

async fn test(core: &Core, action: TestAction) -> Outcome {
    match action {
        TestAction::GenerateTasks { count, folder } => {
            test_generate_tasks(core, count, folder).await
        }
        TestAction::ResetQueue => test_reset_queue(core).await,
        TestAction::ResetConfig { default_folder } => {
            let mode = DefaultFolderMode::parse(&default_folder)?;
            let summary = replace_config(core, mode, Config::default()).await?;
            println!("Reset configuration to defaults");
            println!("{summary}");
            println!("Note: Application restart may be required");
            Ok(error::SUCCESS)
        }
    }
}

async fn test_generate_tasks(core: &Core, count: usize, folder: Option<String>) -> Outcome {
    require_writable(core)?;
    let config = core.state.config.read().await.clone();
    let folder_id = resolve_target_folder(&config, folder.as_deref())
        .map_err(|_| CliError::invalid_input("unknown folder"))?;

    println!("Generating {count} test task(s)...");
    for i in 0..count {
        let url = format!("http://example.com/test_file_{i}.zip");
        let task = build_task(&url, &folder_id, &config, &EnqueueOptions::default());
        core.manager.add_download(task).await;
    }
    core.manager
        .save_to_store()
        .await
        .context("failed to save the queue")?;
    println!("Generated {count} test task(s)");
    Ok(error::SUCCESS)
}

async fn test_reset_queue(core: &Core) -> Outcome {
    require_writable(core)?;
    let tasks = core.manager.get_all_downloads().await;
    for task in &tasks {
        if let Err(e) = core.manager.remove_download(task.id).await {
            tracing::warn!("Failed to remove {}: {e}", task.filename);
        }
    }
    core.manager
        .save_to_store()
        .await
        .context("failed to save the queue")?;
    println!("Removed all {} task(s) from queue", tasks.len());
    Ok(error::SUCCESS)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::download::manager::test_support::TestEnv;
    use crate::download::manager::{DownloadManager, ManagerSettings};
    use std::io::Write;

    const DEFAULT_KEY: &str = "default-folder";

    /// A core over a temp config directory with one folder named "default"
    /// whose key is `default-folder`, and a `config.toml` saved from it. Every
    /// path stays inside the temp directory.
    fn fixture_with(tweak: impl FnOnce(&mut Config)) -> (TestEnv, Core) {
        let env = TestEnv::new();
        let downloads = env.dir.path().join("downloads");
        let mut config = Config::default();
        config.download.default_directory = downloads.clone();
        config.scripts.enabled = false;
        config.folders.insert(
            DEFAULT_KEY.to_string(),
            Folder {
                name: DEFAULT_FOLDER_NAME.to_string(),
                save_path: downloads,
                ..Folder::default()
            },
        );
        tweak(&mut config);
        config.save(&env.dir).unwrap();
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

    async fn run(core: &Core, command: Commands) -> i32 {
        handle(command, core).await.expect("a misc command")
    }

    fn config_set(key: &str, value: &str) -> Commands {
        Commands::Config {
            action: ConfigAction::Set {
                key: key.to_string(),
                value: value.to_string(),
            },
        }
    }

    fn folder_config(id: &str, set: &str) -> Commands {
        Commands::Folder {
            action: FolderAction::Config {
                id: id.to_string(),
                set: set.to_string(),
            },
        }
    }

    fn import_config_cmd(input: &std::path::Path, mode: &str) -> Commands {
        Commands::Import {
            action: ImportAction::Config {
                input: input.display().to_string(),
                default_folder: mode.to_string(),
            },
        }
    }

    /// The saved `config.toml`, parsed without the load-time default folder.
    fn saved_config(env: &TestEnv) -> Config {
        let data = std::fs::read_to_string(env.dir.config_file()).unwrap();
        Config::parse(&data, "config.toml").unwrap()
    }

    fn task(env: &TestEnv, folder: &str) -> DownloadTask {
        let mut task = DownloadTask::new(
            "https://example.com/a.bin".to_string(),
            env.dir.path().join("downloads"),
        );
        task.folder_id = folder.to_string();
        task
    }

    #[test]
    fn carry_default_folder_follows_the_mode() {
        let mut current = Config::default();
        current.folders.insert(
            "old".to_string(),
            Folder {
                name: DEFAULT_FOLDER_NAME.to_string(),
                max_concurrent: Some(2),
                ..Folder::default()
            },
        );
        let incoming = |same_key: bool| {
            let mut next = Config::default();
            let key = if same_key { "old" } else { "new" };
            next.folders.insert(
                key.to_string(),
                Folder {
                    name: DEFAULT_FOLDER_NAME.to_string(),
                    max_concurrent: Some(1),
                    ..Folder::default()
                },
            );
            next.folders.insert("extra".to_string(), Folder::default());
            next
        };

        // Another key: the incoming default is dropped, the current one kept.
        let mut next = incoming(false);
        let line = carry_default_folder(DefaultFolderMode::Keep, Some(&current), &mut next);
        assert_eq!(line, "Default folder: kept old");
        assert_eq!(
            next.folders.keys().collect::<Vec<_>>(),
            ["extra", "old"],
            "the incoming default must go"
        );
        assert_eq!(next.folders["old"].max_concurrent, Some(2));

        // The same key: the current settings win over the incoming ones.
        let mut next = incoming(true);
        carry_default_folder(DefaultFolderMode::Keep, Some(&current), &mut next);
        assert_eq!(next.folders["old"].max_concurrent, Some(2));
        assert_eq!(next.folders.len(), 2);

        // Replace writes the incoming content as is.
        let mut next = incoming(false);
        let line = carry_default_folder(DefaultFolderMode::Replace, Some(&current), &mut next);
        assert_eq!(line, "Default folder: replaced");
        assert_eq!(next, incoming(false));

        // Nothing to keep: no current configuration, or none with a default.
        let mut next = incoming(false);
        let line = carry_default_folder(DefaultFolderMode::Keep, None, &mut next);
        assert!(line.starts_with("Default folder: replaced (the current config.toml did not load"));
        let line =
            carry_default_folder(DefaultFolderMode::Keep, Some(&Config::default()), &mut next);
        assert!(line.starts_with("Default folder: replaced (the current configuration has none"));
        assert_eq!(next, incoming(false));
    }

    #[test]
    fn default_folder_mode_accepts_only_keep_and_replace() {
        assert_eq!(
            DefaultFolderMode::parse("keep").unwrap(),
            DefaultFolderMode::Keep
        );
        assert_eq!(
            DefaultFolderMode::parse("replace").unwrap(),
            DefaultFolderMode::Replace
        );
        for bad in ["both", "", "KEEP"] {
            let err = DefaultFolderMode::parse(bad).unwrap_err();
            assert_eq!(err.code, error::INVALID_INPUT, "{bad:?}");
            assert!(err.message.contains("--default-folder"), "{}", err.message);
        }
    }

    #[tokio::test]
    async fn config_set_saves_get_reads_and_a_refused_value_changes_nothing() {
        let (env, core) = fixture();

        assert_eq!(
            run(&core, config_set("download.max_concurrent", "5")).await,
            error::SUCCESS
        );
        assert_eq!(saved_config(&env).download.max_concurrent, 5);
        assert_eq!(
            core.state
                .config
                .read()
                .await
                .get_value("download.max_concurrent")
                .unwrap(),
            "5"
        );

        let before = std::fs::read(env.dir.config_file()).unwrap();
        for (key, value) in [
            ("no.such.key", "1"),
            ("download.max_concurrent", "many"),
            ("download.max_concurrent", "-1"),
        ] {
            assert_eq!(
                run(&core, config_set(key, value)).await,
                error::INVALID_INPUT,
                "{key} = {value}"
            );
        }
        // 4 per folder x 2 folders exceeds the limit of 5: the second setting
        // is refused as a whole.
        assert_eq!(
            run(&core, config_set("download.max_concurrent_per_folder", "4")).await,
            error::SUCCESS
        );
        assert_eq!(
            run(&core, config_set("download.parallel_folder_count", "2")).await,
            error::INVALID_INPUT
        );
        let after = saved_config(&env);
        assert_eq!(after.download.max_concurrent_per_folder, Some(4));
        assert_eq!(after.download.parallel_folder_count, None);
        assert_ne!(std::fs::read(env.dir.config_file()).unwrap(), before);
    }

    #[tokio::test]
    async fn config_set_is_refused_when_config_toml_did_not_load() {
        let (env, mut core) = fixture();
        core.config_error = Some("parse config.toml:1:1: broken".to_string());
        let before = std::fs::read(env.dir.config_file()).unwrap();

        assert_eq!(
            run(&core, config_set("download.max_concurrent", "9")).await,
            error::ERROR
        );
        assert_eq!(std::fs::read(env.dir.config_file()).unwrap(), before);
        assert_eq!(core.state.config.read().await.download.max_concurrent, 3);
    }

    #[test]
    fn config_show_masks_default_headers_and_leaves_out_the_hidden_factor() {
        let mut config = Config::default();
        config.scripts.heap_limit_factor = Some(4.0);
        let mut folder = Folder::default();
        folder
            .default_headers
            .insert("Cookie".to_string(), "sid=SECRET".to_string());
        folder
            .default_headers
            .insert("X-Plain".to_string(), "visible".to_string());
        config.folders.insert("f".to_string(), folder);

        for json in [false, true] {
            let text = render_config(&config, json).unwrap();
            assert!(!text.contains("SECRET"), "{text}");
            assert!(text.contains("visible"), "{text}");
            assert!(!text.contains("heap_limit_factor"), "{text}");
        }
        let json: serde_json::Value =
            serde_json::from_str(&render_config(&config, true).unwrap()).unwrap();
        assert_eq!(json["download"]["max_concurrent"], 3);
        // The setting itself is untouched: it still goes to the file.
        assert_eq!(config.scripts.heap_limit_factor, Some(4.0));
        let toml = render_config(&Config::default(), false).unwrap();
        assert!(toml.contains("[download]"), "{toml}");
    }

    #[tokio::test]
    async fn folder_create_config_and_delete() {
        let (env, core) = fixture();
        let path = env.dir.path().join("made");
        let create = |name: &str| Commands::Folder {
            action: FolderAction::Create {
                id: name.to_string(),
                path: path.display().to_string(),
                auto_start: true,
            },
        };

        assert_eq!(run(&core, create("Extra")).await, error::SUCCESS);
        assert!(path.is_dir());
        let saved = saved_config(&env);
        let key = saved.find_folder_id_by_name("Extra").expect("folder saved");
        assert_eq!(saved.folders[&key].save_path, path);
        assert!(saved.folders[&key].auto_start_downloads);
        // A second folder of that name is invalid input and adds nothing.
        assert_eq!(run(&core, create("Extra")).await, error::INVALID_INPUT);
        assert_eq!(saved_config(&env).folders.len(), 2);

        for (set, code) in [
            ("max_concurrent=2", error::SUCCESS),
            ("scripts_enabled=maybe", error::INVALID_INPUT),
            ("max_concurrent=many", error::INVALID_INPUT),
            // Over the application limit of 3.
            ("max_concurrent=9", error::INVALID_INPUT),
            ("no_such_key=1", error::INVALID_INPUT),
            ("no equals sign", error::INVALID_INPUT),
        ] {
            assert_eq!(run(&core, folder_config("Extra", set)).await, code, "{set}");
        }
        assert_eq!(
            run(&core, folder_config("nope", "max_concurrent=1")).await,
            error::NOT_FOUND
        );
        // A value may hold '='.
        assert_eq!(
            run(&core, folder_config(&key, "user_agent=A/1 (x=y)")).await,
            error::SUCCESS
        );
        let saved = saved_config(&env);
        assert_eq!(saved.folders[&key].max_concurrent, Some(2));
        assert_eq!(saved.folders[&key].user_agent.as_deref(), Some("A/1 (x=y)"));

        let delete = |id: &str| Commands::Folder {
            action: FolderAction::Delete { id: id.to_string() },
        };
        assert_eq!(run(&core, delete("default")).await, error::INVALID_INPUT);
        assert_eq!(run(&core, delete("nope")).await, error::NOT_FOUND);
        assert!(saved_config(&env).folders.contains_key(DEFAULT_KEY));
        assert_eq!(run(&core, delete("Extra")).await, error::SUCCESS);
        let saved = saved_config(&env);
        assert_eq!(saved.folders.len(), 1);
        assert!(saved.folders.contains_key(DEFAULT_KEY));
        assert!(path.is_dir(), "the folder's files are never deleted");
    }

    #[tokio::test]
    async fn folder_delete_removes_the_downloads_of_the_folder_and_saves() {
        let (env, core) = fixture_with(|config| {
            config
                .folders
                .insert("extra".to_string(), Folder::default());
        });
        let mut kept = task(&env, DEFAULT_KEY);
        kept.url = "https://example.com/kept.bin".to_string();
        let tasks = [task(&env, "extra"), task(&env, "extra"), kept.clone()];
        for task in tasks {
            core.manager.add_download(task).await;
        }
        core.manager.save_to_store().await.unwrap();
        let delete = Commands::Folder {
            action: FolderAction::Delete {
                id: "extra".to_string(),
            },
        };

        assert_eq!(run(&core, delete).await, error::SUCCESS);

        assert!(!saved_config(&env).folders.contains_key("extra"));
        let saved = store::load(&env.dir).unwrap();
        assert_eq!(saved.len(), 1);
        assert_eq!(saved[0].id, kept.id);
    }

    #[tokio::test]
    async fn folder_delete_is_refused_when_queue_json_did_not_load() {
        let (env, mut core) = fixture_with(|config| {
            config
                .folders
                .insert("extra".to_string(), Folder::default());
        });
        core.manager.add_download(task(&env, "extra")).await;
        core.queue_error = Some("parse queue.json: broken".to_string());
        let delete = Commands::Folder {
            action: FolderAction::Delete {
                id: "extra".to_string(),
            },
        };

        assert_eq!(run(&core, delete).await, error::ERROR);

        assert!(saved_config(&env).folders.contains_key("extra"));
        assert_eq!(core.manager.get_folder_downloads("extra").await.len(), 1);
        assert!(!env.dir.queue_file().exists());
    }

    #[tokio::test]
    async fn a_refused_folder_change_leaves_the_file_byte_identical() {
        let (env, core) = fixture();
        let before = std::fs::read(env.dir.config_file()).unwrap();
        assert_eq!(
            run(&core, folder_config("default", "max_concurrent=99")).await,
            error::INVALID_INPUT
        );
        assert_eq!(std::fs::read(env.dir.config_file()).unwrap(), before);
        assert_eq!(
            core.state.config.read().await.folders[DEFAULT_KEY].max_concurrent,
            None
        );
    }

    #[tokio::test]
    async fn import_config_keep_replace_and_bad_input() {
        let (env, core) = fixture_with(|config| {
            config.folders.get_mut(DEFAULT_KEY).unwrap().max_concurrent = Some(2);
        });
        let input = env.dir.path().join("in.toml");
        std::fs::write(
            &input,
            "[download]\nretry_count = 8\n\n[folders.other-key]\nname = \"default\"\nsave_path = 'x'\n\n[folders.extra]\nname = \"Extra\"\nsave_path = 'y'\n",
        )
        .unwrap();

        assert_eq!(
            run(&core, import_config_cmd(&input, "keep")).await,
            error::SUCCESS
        );
        let saved = saved_config(&env);
        assert_eq!(saved.download.retry_count, 8);
        assert_eq!(saved.folders.len(), 2);
        assert_eq!(saved.folders[DEFAULT_KEY].max_concurrent, Some(2));
        assert!(saved.folders.contains_key("extra"));
        assert_eq!(core.state.config.read().await.download.retry_count, 8);

        assert_eq!(
            run(&core, import_config_cmd(&input, "replace")).await,
            error::SUCCESS
        );
        let saved = saved_config(&env);
        assert!(saved.folders.contains_key("other-key"));
        assert!(!saved.folders.contains_key(DEFAULT_KEY));

        // A bad flag value or a bad file changes nothing, and the flag is
        // checked before the file is read.
        let before = std::fs::read(env.dir.config_file()).unwrap();
        let missing = env.dir.path().join("missing.toml");
        for (path, mode) in [(&input, "both"), (&missing, "x")] {
            assert_eq!(
                run(&core, import_config_cmd(path, mode)).await,
                error::INVALID_INPUT
            );
        }
        let broken = env.dir.path().join("broken.toml");
        std::fs::write(&broken, "retry_count = = 1").unwrap();
        assert_eq!(
            run(&core, import_config_cmd(&broken, "keep")).await,
            error::INVALID_INPUT
        );
        assert_eq!(
            run(&core, import_config_cmd(&missing, "keep")).await,
            error::ERROR
        );
        assert_eq!(std::fs::read(env.dir.config_file()).unwrap(), before);
    }

    #[tokio::test]
    async fn import_config_keep_with_a_merged_result_that_does_not_validate_changes_nothing() {
        let (env, core) = fixture_with(|config| {
            config.folders.get_mut(DEFAULT_KEY).unwrap().scripts_enabled = Some(true);
            config.scripts.enabled = true;
        });
        let input = env.dir.path().join("noscripts.toml");
        std::fs::write(&input, "[scripts]\nenabled = false\n").unwrap();
        let before = std::fs::read(env.dir.config_file()).unwrap();

        assert_eq!(
            run(&core, import_config_cmd(&input, "keep")).await,
            error::INVALID_INPUT
        );
        assert_eq!(std::fs::read(env.dir.config_file()).unwrap(), before);
        assert_eq!(
            run(&core, import_config_cmd(&input, "replace")).await,
            error::SUCCESS
        );
        assert!(!saved_config(&env).scripts.enabled);
    }

    #[tokio::test]
    async fn import_config_replaces_a_config_that_did_not_load() {
        let (env, mut core) = fixture();
        std::fs::write(env.dir.config_file(), "not toml at all").unwrap();
        core.config_error = Some("parse config.toml: broken".to_string());
        let input = env.dir.path().join("in.toml");
        std::fs::write(&input, "[folders.k]\nname = \"default\"\nsave_path = 'x'\n").unwrap();

        assert_eq!(
            run(&core, import_config_cmd(&input, "keep")).await,
            error::SUCCESS
        );
        // Nothing was kept: the in-memory default folder is not the user's.
        let saved = saved_config(&env);
        assert_eq!(saved.folders.keys().collect::<Vec<_>>(), ["k"]);
    }

    #[tokio::test]
    async fn reset_config_keeps_or_replaces_the_default_folder() {
        let reset = |mode: &str| Commands::Test {
            action: TestAction::ResetConfig {
                default_folder: mode.to_string(),
            },
        };
        let (env, core) = fixture_with(|config| {
            config.download.retry_count = 9;
            config.folders.get_mut(DEFAULT_KEY).unwrap().max_concurrent = Some(2);
            config.folders.insert(
                "extra".to_string(),
                Folder {
                    name: "Extra".to_string(),
                    ..Folder::default()
                },
            );
        });

        assert_eq!(run(&core, reset("keep")).await, error::SUCCESS);
        let saved = saved_config(&env);
        assert_eq!(saved.download.retry_count, 3);
        assert_eq!(saved.folders.keys().collect::<Vec<_>>(), [DEFAULT_KEY]);
        assert_eq!(saved.folders[DEFAULT_KEY].max_concurrent, Some(2));

        assert_eq!(run(&core, reset("replace")).await, error::SUCCESS);
        assert!(saved_config(&env).folders.is_empty());
        assert_eq!(run(&core, reset("sideways")).await, error::INVALID_INPUT);
    }

    #[tokio::test]
    async fn script_enable_disable_validate_the_name_and_save() {
        let (env, core) = fixture();
        let scripts = env.dir.path().join("scripts");
        std::fs::create_dir_all(&scripts).unwrap();
        std::fs::write(scripts.join("a.js"), "// no handlers").unwrap();
        let command = |name: &str, enable: bool| Commands::Script {
            action: if enable {
                ScriptAction::Enable {
                    name: name.to_string(),
                }
            } else {
                ScriptAction::Disable {
                    name: name.to_string(),
                }
            },
        };

        assert_eq!(run(&core, command("a.js", false)).await, error::SUCCESS);
        assert!(!saved_config(&env).scripts.files["a.js"]);
        assert_eq!(run(&core, command("a.js", true)).await, error::SUCCESS);
        assert!(saved_config(&env).scripts.files["a.js"]);
        assert_eq!(
            run(&core, command("missing.js", true)).await,
            error::NOT_FOUND
        );
        for name in ["", "../a.js", "sub/a.js", "sub\\a.js"] {
            assert_eq!(
                run(&core, command(name, true)).await,
                error::INVALID_INPUT,
                "{name:?}"
            );
        }
    }

    #[test]
    fn level_filter_keeps_unparsed_lines_and_the_count_applies_after_it() {
        let text = [
            r#"{"time":"2025-01-01T00:00:00Z","level":"DEBUG","msg":"d"}"#,
            r#"{"time":"2025-01-01T00:00:01Z","level":"INFO","msg":"i"}"#,
            "plain text from a panic",
            r#"{"time":"2025-01-01T00:00:02Z","level":"WARN","msg":"w"}"#,
            r#"{"time":"2025-01-01T00:00:03Z","level":"ERROR","msg":"e"}"#,
            "",
        ]
        .join("\n");

        assert_eq!(last_lines(&text, None, 50).len(), 5);
        let warn = last_lines(&text, Some(LogLevel::Warn), 50);
        assert_eq!(warn.len(), 3, "{warn:?}");
        assert!(warn.contains(&"plain text from a panic"));
        assert!(
            warn.iter()
                .all(|l| !l.contains("\"INFO\"") && !l.contains("\"DEBUG\""))
        );
        let last = last_lines(&text, Some(LogLevel::Warn), 1);
        assert_eq!(last.len(), 1);
        assert!(last[0].contains("\"ERROR\""));
        assert!(last_lines(&text, None, 0).is_empty());
    }

    #[test]
    fn log_tail_reads_new_lines_holds_partial_ones_and_follows_the_next_day() {
        let env = TestEnv::new();
        std::fs::create_dir_all(env.dir.logs_dir()).unwrap();
        let day1 = env.dir.logs_dir().join("app-2025-01-01.jsonl");
        let day2 = env.dir.logs_dir().join("app-2025-01-02.jsonl");
        std::fs::write(&day1, "old line\n").unwrap();
        let append = |path: &std::path::Path, text: &str| {
            let mut file = std::fs::OpenOptions::new().append(true).open(path).unwrap();
            file.write_all(text.as_bytes()).unwrap();
        };

        let mut tail = LogTail::open(day1.clone()).unwrap();
        assert!(tail.poll(&env.dir).unwrap().is_empty(), "starts at the end");

        append(&day1, "a\r\nb");
        assert_eq!(tail.poll(&env.dir).unwrap(), ["a"]);
        append(&day1, "c\n");
        assert_eq!(tail.poll(&env.dir).unwrap(), ["bc"]);

        // The day changes: what the old file gained comes first, then the new
        // file from its start.
        std::fs::write(&day2, "new line\n").unwrap();
        append(&day1, "late\npartial");
        assert_eq!(
            tail.poll(&env.dir).unwrap(),
            ["late", "partial", "new line"]
        );
        append(&day2, "next\n");
        assert_eq!(tail.poll(&env.dir).unwrap(), ["next"]);
    }

    #[test]
    fn completion_log_reads_only_completed_files_and_filters() {
        let env = TestEnv::new();
        let logs = env.dir.logs_dir();
        std::fs::create_dir_all(&logs).unwrap();
        let entry = |folder: &str, status: &str| {
            let mut e = CompletedEntry::from(&task(&env, folder));
            e.status = status.to_string();
            serde_json::to_string(&e).unwrap()
        };
        std::fs::write(
            logs.join("completed-20250101.jsonl"),
            format!(
                "{}\nnot json\n\n{}\n",
                entry("a", "completed"),
                entry("b", "error")
            ),
        )
        .unwrap();
        std::fs::write(
            logs.join("completed-20250102.jsonl"),
            entry("a", "completed") + "\n",
        )
        .unwrap();
        // The app log lives in the same directory and is not a completion log.
        std::fs::write(
            logs.join("app-2025-01-01.jsonl"),
            entry("a", "completed") + "\n",
        )
        .unwrap();

        let all = read_completion_log(&env.dir, None, None).unwrap();
        assert_eq!(all.len(), 3, "the bad line is skipped, the app log ignored");
        assert_eq!(
            read_completion_log(&env.dir, None, Some("a"))
                .unwrap()
                .len(),
            2
        );
        let day2 = "2025-01-02T12:00:00Z".parse::<DateTime<Utc>>().unwrap();
        assert_eq!(
            read_completion_log(&env.dir, Some(day2), None)
                .unwrap()
                .len(),
            1
        );
        let none = TestEnv::new();
        assert!(
            read_completion_log(&none.dir, None, None)
                .unwrap()
                .is_empty()
        );
    }

    #[test]
    fn imported_tasks_are_checked_as_a_whole() {
        let env = TestEnv::new();
        let ok = task(&env, "f");
        assert!(validate_imported_tasks(&[ok.clone(), task(&env, "f")]).is_ok());

        let mut nil = task(&env, "f");
        nil.id = uuid::Uuid::nil();
        let mut empty = task(&env, "f");
        empty.url.clear();
        for bad in [vec![nil], vec![ok.clone(), ok.clone()], vec![empty]] {
            assert_eq!(
                validate_imported_tasks(&bad).unwrap_err().code,
                error::INVALID_INPUT
            );
        }
    }

    #[tokio::test]
    async fn export_then_import_queue_merges_into_another_queue() {
        let (env, core) = fixture();
        let mut running = task(&env, DEFAULT_KEY);
        running.status = DownloadStatus::Downloading;
        let orphan = task(&env, "no-such-folder");
        for t in [running.clone(), orphan.clone()] {
            core.manager.add_download(t).await;
        }
        let file = env.dir.path().join("out").join("queue.json");
        std::fs::create_dir_all(file.parent().unwrap()).unwrap();
        let export = Commands::Export {
            action: ExportAction::Queue {
                output: file.display().to_string(),
            },
        };
        assert_eq!(run(&core, export).await, error::SUCCESS);
        let exported = store::decode(&std::fs::read_to_string(&file).unwrap(), "out").unwrap();
        assert_eq!(exported.len(), 2);

        let (other_env, other) = fixture();
        let import = || Commands::Import {
            action: ImportAction::Queue {
                input: file.display().to_string(),
            },
        };
        assert_eq!(run(&other, import()).await, error::SUCCESS);
        let saved = store::load(&other_env.dir).unwrap();
        assert_eq!(saved.len(), 2);
        // Nothing runs here, so a stored Downloading status is stale.
        let imported = saved.iter().find(|t| t.id == running.id).unwrap();
        assert_eq!(imported.status, DownloadStatus::Paused);
        // A second import adds nothing and leaves the queue as it was.
        assert_eq!(run(&other, import()).await, error::SUCCESS);
        assert_eq!(other.manager.get_all_downloads().await.len(), 2);

        // A file that is not a queue changes nothing.
        let bad = env.dir.path().join("bad.json");
        for content in ["not json", r#"{"version":2,"tasks":[]}"#] {
            std::fs::write(&bad, content).unwrap();
            let command = Commands::Import {
                action: ImportAction::Queue {
                    input: bad.display().to_string(),
                },
            };
            assert_eq!(
                run(&other, command).await,
                error::INVALID_INPUT,
                "{content}"
            );
        }
        assert_eq!(other.manager.get_all_downloads().await.len(), 2);
    }

    #[tokio::test]
    async fn queue_commands_are_refused_when_queue_json_did_not_load() {
        let (env, mut core) = fixture();
        core.queue_error = Some("parse queue.json: broken".to_string());
        let out = env.dir.path().join("q.json");
        let export = Commands::Export {
            action: ExportAction::Queue {
                output: out.display().to_string(),
            },
        };
        assert_eq!(run(&core, export).await, error::ERROR);
        assert!(!out.exists());

        let valid = env.dir.path().join("valid.json");
        std::fs::write(&valid, r#"{"version":1,"tasks":[]}"#).unwrap();
        let import = Commands::Import {
            action: ImportAction::Queue {
                input: valid.display().to_string(),
            },
        };
        assert_eq!(run(&core, import).await, error::ERROR);
        let generate = Commands::Test {
            action: TestAction::GenerateTasks {
                count: 1,
                folder: None,
            },
        };
        assert_eq!(run(&core, generate).await, error::ERROR);
        assert!(core.manager.get_all_downloads().await.is_empty());

        // The configuration is unaffected by a broken queue.
        assert_eq!(
            run(&core, config_set("download.retry_count", "4")).await,
            error::SUCCESS
        );
    }

    #[tokio::test]
    async fn export_config_is_refused_when_config_toml_did_not_load() {
        let (env, mut core) = fixture();
        let out = env.dir.path().join("c.toml");
        let export = || Commands::Export {
            action: ExportAction::Config {
                output: out.display().to_string(),
            },
        };
        assert_eq!(run(&core, export()).await, error::SUCCESS);
        assert!(Config::parse(&std::fs::read_to_string(&out).unwrap(), "c.toml").is_ok());

        std::fs::remove_file(&out).unwrap();
        core.config_error = Some("broken".to_string());
        assert_eq!(run(&core, export()).await, error::ERROR);
        assert!(!out.exists());
    }

    #[tokio::test]
    async fn generate_tasks_and_reset_queue() {
        let (env, core) = fixture();
        let generate = |folder: Option<&str>| Commands::Test {
            action: TestAction::GenerateTasks {
                count: 3,
                folder: folder.map(str::to_string),
            },
        };
        assert_eq!(run(&core, generate(None)).await, error::SUCCESS);
        let saved = store::load(&env.dir).unwrap();
        assert_eq!(saved.len(), 3);
        assert!(saved.iter().all(|t| t.folder_id == DEFAULT_KEY));
        assert_eq!(
            run(&core, generate(Some("nope"))).await,
            error::INVALID_INPUT
        );
        assert_eq!(core.manager.get_all_downloads().await.len(), 3);

        let reset = Commands::Test {
            action: TestAction::ResetQueue,
        };
        assert_eq!(run(&core, reset).await, error::SUCCESS);
        assert!(store::load(&env.dir).unwrap().is_empty());
    }

    #[tokio::test]
    async fn debug_task_distinguishes_unknown_and_malformed_ids() {
        let (env, core) = fixture();
        let known = task(&env, DEFAULT_KEY);
        core.manager.add_download(known.clone()).await;
        let debug = |id: String| Commands::Debug {
            action: DebugAction::Task { id, json: false },
        };
        assert_eq!(
            run(&core, debug(known.id.to_string())).await,
            error::SUCCESS
        );
        assert_eq!(
            run(&core, debug(uuid::Uuid::new_v4().to_string())).await,
            error::NOT_FOUND
        );
        assert_eq!(
            run(&core, debug("nope".to_string())).await,
            error::INVALID_INPUT
        );
    }

    #[tokio::test]
    async fn validate_config_and_check_queue_report_load_errors_as_issues() {
        let (_env, mut core) = fixture();
        let validate = || Commands::Debug {
            action: DebugAction::ValidateConfig,
        };
        let check = || Commands::Debug {
            action: DebugAction::CheckQueue { json: true },
        };
        // The folder and default directories do not exist yet.
        assert_eq!(run(&core, validate()).await, error::ERROR);
        let downloads = core
            .state
            .config
            .read()
            .await
            .download
            .default_directory
            .clone();
        std::fs::create_dir_all(downloads).unwrap();
        assert_eq!(run(&core, validate()).await, error::SUCCESS);
        assert_eq!(run(&core, check()).await, error::SUCCESS);

        core.config_error = Some("broken".to_string());
        core.queue_error = Some("broken".to_string());
        assert_eq!(run(&core, validate()).await, error::ERROR);
        assert_eq!(run(&core, check()).await, error::ERROR);
    }

    #[tokio::test]
    async fn script_test_runs_before_request_handlers_and_validates_its_arguments() {
        let (env, core) = fixture();
        let scripts = env.dir.path().join("scripts");
        std::fs::create_dir_all(&scripts).unwrap();
        std::fs::write(
            scripts.join("ua.js"),
            "dwso.on('beforeRequest', (ctx) => { ctx.headers['X-Test'] = '1'; ctx.userAgent = 'T/1'; });",
        )
        .unwrap();
        let test = |name: &str, event: &str| Commands::Script {
            action: ScriptAction::Test {
                name: name.to_string(),
                event: event.to_string(),
                url: "https://example.com/f".to_string(),
            },
        };

        assert_eq!(
            run(&core, test("ua.js", "beforeRequest")).await,
            error::SUCCESS
        );
        assert_eq!(
            run(&core, test("ua.js", "before_request")).await,
            error::SUCCESS
        );
        // Recognized but not run.
        assert_eq!(run(&core, test("ua.js", "completed")).await, error::SUCCESS);
        assert_eq!(
            run(&core, test("ua.js", "bogus")).await,
            error::INVALID_INPUT
        );
        assert_eq!(
            run(&core, test("nope.js", "completed")).await,
            error::NOT_FOUND
        );
        assert_eq!(
            run(&core, test("../ua.js", "completed")).await,
            error::INVALID_INPUT
        );
    }
}
