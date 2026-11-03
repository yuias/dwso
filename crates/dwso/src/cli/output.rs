//! Text and JSON rendering of tasks for the command line.

use super::error;
use crate::download::task::{DownloadStatus, DownloadTask};
use crate::ipc::protocol::{AddedTask, SkippedUrl, WaitOutcome};
use crate::util::format::format_size;
use crate::util::redact::{REDACTED, is_sensitive_header};

const TIME_FORMAT: &str = "%Y-%m-%d %H:%M:%S";

/// `downloaded / total` as a whole percentage. The float-to-integer cast
/// saturates at 255 and maps NaN (nothing downloaded of a zero total) to 0.
pub fn percent(downloaded: u64, total: u64) -> u8 {
    (downloaded as f64 / total as f64 * 100.0) as u8
}

pub(super) fn local_time(t: chrono::DateTime<chrono::Utc>) -> String {
    t.with_timezone(&chrono::Local)
        .format(TIME_FORMAT)
        .to_string()
}

/// One task: a one-line summary, or with `detailed` the block `status` prints.
/// Headers are part of neither form.
pub fn format_download(task: &DownloadTask, detailed: bool) -> String {
    if !detailed {
        let status_icon = match task.status {
            DownloadStatus::Pending | DownloadStatus::Paused => "⏸",
            DownloadStatus::Downloading => "⬇",
            DownloadStatus::Completed => "✓",
            DownloadStatus::Error => "✗",
            DownloadStatus::Deleted => "🗑",
        };
        let progress = match task.size {
            Some(total) => format!("{}%", percent(task.downloaded, total)),
            None => format_size(task.downloaded),
        };
        return format!("{status_icon} {} [{progress}] {}", task.id, task.filename);
    }

    let mut output = String::new();
    output.push_str(&format!("ID: {}\n", task.id));
    output.push_str(&format!("URL: {}\n", task.url));
    output.push_str(&format!("Filename: {}\n", task.filename));
    output.push_str(&format!("Folder: {}\n", task.folder_id));
    output.push_str(&format!("Status: {:?}\n", task.status));
    if let Some(total) = task.size {
        output.push_str(&format!("Size: {}\n", format_size(total)));
    }
    if task.downloaded > 0 {
        output.push_str(&format!("Downloaded: {}\n", format_size(task.downloaded)));
        if let Some(total) = task.size {
            output.push_str(&format!("Progress: {}%\n", percent(task.downloaded, total)));
        }
    }
    if task.resume_supported {
        output.push_str("Resume: Supported\n");
    }
    output.push_str(&format!("Created: {}\n", local_time(task.created_at)));
    if let Some(started) = task.started_at {
        output.push_str(&format!("Started: {}\n", local_time(started)));
    }
    if let Some(completed) = task.completed_at {
        output.push_str(&format!("Completed: {}\n", local_time(completed)));
    }
    output
}

/// Several tasks, as JSON or as one summary line each.
pub fn format_downloads(tasks: &[DownloadTask], json: bool) -> String {
    if json {
        // A serialization failure is shown as an error object, because "[]"
        // would look like an empty queue.
        serde_json::to_string_pretty(tasks)
            .unwrap_or_else(|e| format!("{{\"error\": \"failed to serialize downloads: {e}\"}}"))
    } else if tasks.is_empty() {
        "No downloads in queue.".to_string()
    } else {
        tasks
            .iter()
            .map(|task| format_download(task, false))
            .collect::<Vec<_>>()
            .join("\n")
    }
}

/// Masks credential-like header values (`util::redact`) before a task is
/// printed, whether the task came from a host or from the local queue. Names
/// and harmless values such as `Referer` stay visible so a `--header` or
/// `--referrer` edit can be confirmed.
pub fn redact_task_headers(mut task: DownloadTask) -> DownloadTask {
    for (name, value) in task.headers.iter_mut() {
        if is_sensitive_header(name) {
            *value = REDACTED.to_string();
        }
    }
    task
}

/// A `list` result: the same filter output and redaction whether the tasks came
/// from a host or from the local queue, so `list --json` never differs by mode.
pub fn render_tasks(tasks: Vec<DownloadTask>, json: bool) {
    let tasks: Vec<DownloadTask> = tasks.into_iter().map(redact_task_headers).collect();
    println!("{}", format_downloads(&tasks, json));
}

/// A `status` result. `in_history` only affects the text form; the JSON form is
/// the task alone.
pub fn render_task(task: DownloadTask, in_history: bool, json: bool, show_secrets: bool) {
    let task = if show_secrets {
        task
    } else {
        redact_task_headers(task)
    };
    if json {
        match serde_json::to_string_pretty(&task) {
            Ok(s) => println!("{s}"),
            Err(e) => eprintln!("failed to format task: {e}"),
        }
    } else {
        println!("{}", format_download(&task, true));
        if in_history {
            println!("(from history)");
        }
    }
}

/// A `modify` result: the only thing `modify` changes is headers, so those are
/// printed (redacted) instead of the full `status` block.
pub fn render_modified(task: DownloadTask) {
    let task = redact_task_headers(task);
    println!("Modified download: {} (ID: {})", task.filename, task.id);
    if task.headers.is_empty() {
        println!("Headers: (none)");
    } else {
        println!("Headers:");
        for (name, value) in &task.headers {
            println!("  {name}: {value}");
        }
    }
}

/// An `add` result, and the exit code. `quiet` and `json` are mutually
/// exclusive in the command line. A per-task `start_error` is a warning, not a
/// failure: the task is queued, so it never changes the exit code. Only header
/// names ever reach this function, so a secret passed via `--header` is never
/// printed.
pub fn render_added(added: &[AddedTask], skipped: &[SkippedUrl], quiet: bool, json: bool) -> i32 {
    if json {
        #[derive(serde::Serialize)]
        struct AddedPayload<'a> {
            added: &'a [AddedTask],
            skipped: &'a [SkippedUrl],
        }
        match serde_json::to_string_pretty(&AddedPayload { added, skipped }) {
            Ok(s) => println!("{s}"),
            Err(e) => eprintln!("failed to format add result: {e}"),
        }
    } else if quiet {
        for task in added {
            println!("{}", task.id);
        }
    } else {
        for task in added {
            println!("Added download: {} (ID: {})", task.url, task.id);
        }
    }

    for task in added {
        if let Some(err) = &task.start_error {
            eprintln!("Warning: could not start {}: {}", task.url, err);
        }
    }
    eprint_skipped(skipped);

    if !added.is_empty() {
        error::SUCCESS
    } else if !skipped.is_empty() && skipped.iter().all(|s| s.reason == "invalid_url") {
        error::INVALID_INPUT
    } else {
        error::ERROR
    }
}

/// One warning line per URL that was not queued.
pub fn eprint_skipped(skipped: &[SkippedUrl]) {
    for skip in skipped {
        if skip.reason == "duplicate" {
            eprintln!("Skipped duplicate URL: {}", skip.url);
        } else {
            eprintln!("Skipping invalid URL: {}", skip.url);
        }
    }
}

/// A `wait` result. The JSON form redacts header values like every other task
/// render: a waited-on task can carry a `Cookie` or `Authorization` header.
pub fn render_waited(outcome: WaitOutcome, task: Option<DownloadTask>, json: bool) {
    if json {
        #[derive(serde::Serialize)]
        struct WaitedPayload {
            outcome: WaitOutcome,
            task: Option<DownloadTask>,
        }
        let payload = WaitedPayload {
            outcome,
            task: task.map(redact_task_headers),
        };
        match serde_json::to_string_pretty(&payload) {
            Ok(s) => println!("{s}"),
            Err(e) => eprintln!("failed to format wait result: {e}"),
        }
        return;
    }
    match outcome {
        WaitOutcome::Completed => println!("Download completed"),
        WaitOutcome::Failed => println!("Download failed"),
        WaitOutcome::Paused => println!("Download paused"),
        WaitOutcome::Removed => println!("Download removed"),
        WaitOutcome::Timeout => println!("Timed out waiting for download"),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use pretty_assertions::assert_eq;

    fn task() -> DownloadTask {
        DownloadTask::new_with_folder(
            "https://example.com/a.bin".to_string(),
            "folder-1".to_string(),
            std::path::PathBuf::from("downloads"),
            &Default::default(),
            None,
        )
    }

    #[test]
    fn percent_saturates_and_maps_nan_to_zero() {
        assert_eq!(percent(50, 200), 25);
        assert_eq!(percent(1000, 1), 255);
        assert_eq!(percent(0, 0), 0);
    }

    #[test]
    fn compact_line_shows_percentage_or_bytes() {
        let mut t = task();
        t.downloaded = 512;
        assert_eq!(
            format_download(&t, false),
            format!("⏸ {} [512 B] a.bin", t.id)
        );
        t.size = Some(1024);
        t.status = DownloadStatus::Downloading;
        assert_eq!(
            format_download(&t, false),
            format!("⬇ {} [50%] a.bin", t.id)
        );
    }

    #[test]
    fn detailed_block_lists_progress_only_when_something_was_downloaded() {
        let mut t = task();
        let idle = format_download(&t, true);
        assert!(idle.contains("Status: Pending\n"), "{idle}");
        assert!(!idle.contains("Downloaded:") && !idle.contains("Progress:"));

        t.size = Some(2048);
        t.downloaded = 1024;
        t.resume_supported = true;
        let busy = format_download(&t, true);
        assert!(busy.contains("Size: 2.00 KB\n"), "{busy}");
        assert!(busy.contains("Downloaded: 1.00 KB\n"), "{busy}");
        assert!(busy.contains("Progress: 50%\n"), "{busy}");
        assert!(busy.contains("Resume: Supported\n"), "{busy}");
        assert!(busy.contains("Folder: folder-1\n"), "{busy}");
    }

    #[test]
    fn empty_list_has_a_message_and_json_stays_an_array() {
        assert_eq!(format_downloads(&[], false), "No downloads in queue.");
        assert_eq!(format_downloads(&[], true), "[]");
        let t = task();
        assert_eq!(
            format_downloads(&[t.clone(), t.clone()], false),
            format!("{0}\n{0}", format_download(&t, false))
        );
    }

    #[test]
    fn redaction_masks_sensitive_header_values_only() {
        let mut t = task();
        t.headers
            .insert("Cookie".to_string(), "sid=SECRET".to_string());
        t.headers
            .insert("Referer".to_string(), "https://example.com/".to_string());
        let redacted = redact_task_headers(t);
        assert_eq!(redacted.headers["Cookie"], REDACTED);
        assert_eq!(redacted.headers["Referer"], "https://example.com/");
    }

    #[test]
    fn add_exit_code_follows_what_was_queued_and_why_not() {
        let added = AddedTask {
            id: uuid::Uuid::new_v4(),
            url: "https://example.com/a".to_string(),
            folder_id: "f".to_string(),
            started: false,
            start_error: Some("could not start".to_string()),
        };
        let skip = |reason: &str| SkippedUrl {
            url: "u".to_string(),
            reason: reason.to_string(),
        };
        // A start error is only a warning; the task is queued.
        assert_eq!(render_added(&[added], &[skip("duplicate")], true, false), 0);
        assert_eq!(render_added(&[], &[skip("invalid_url")], false, true), 3);
        assert_eq!(render_added(&[], &[skip("duplicate")], false, false), 1);
        assert_eq!(render_added(&[], &[], false, false), 1);
    }
}
