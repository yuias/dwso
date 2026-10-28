//! Text and JSON rendering of tasks for the command line.

use crate::download::task::{DownloadStatus, DownloadTask};
use crate::util::format::format_size;

const TIME_FORMAT: &str = "%Y-%m-%d %H:%M:%S";

/// `downloaded / total` as a whole percentage. The float-to-integer cast
/// saturates at 255 and maps NaN (nothing downloaded of a zero total) to 0.
fn percent(downloaded: u64, total: u64) -> u8 {
    (downloaded as f64 / total as f64 * 100.0) as u8
}

fn local_time(t: chrono::DateTime<chrono::Utc>) -> String {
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
}
