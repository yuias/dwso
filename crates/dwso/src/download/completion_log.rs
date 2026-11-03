//! Completion logging.
//!
//! Appends finished downloads to `logs/completed-YYYYMMDD.jsonl` in the config
//! directory, one JSON line per download. Optional fields are written as
//! `null` so every line has the same ten keys.

use super::task::DownloadTask;
use crate::paths::ConfigDir;
use anyhow::Result;
use chrono::{DateTime, Utc};
use serde::{Deserialize, Serialize};
use std::io::Write;
use uuid::Uuid;

/// Entry in completion log (subset of DownloadTask fields)
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CompletedEntry {
    pub id: Uuid,
    pub url: String,
    pub filename: String,
    pub folder_id: String,
    pub size: Option<u64>,
    pub started_at: Option<DateTime<Utc>>,
    pub completed_at: Option<DateTime<Utc>>,
    /// Set only when both timestamps are present.
    pub duration_secs: Option<f64>,
    /// Final status as a lowercase string ("completed" or "error").
    pub status: String,
    pub error_message: Option<String>,
}

impl From<&DownloadTask> for CompletedEntry {
    fn from(task: &DownloadTask) -> Self {
        let duration_secs = match (task.started_at, task.completed_at) {
            (Some(start), Some(end)) => Some((end - start).num_milliseconds() as f64 / 1000.0),
            _ => None,
        };

        Self {
            id: task.id,
            url: task.url.clone(),
            filename: task.filename.clone(),
            folder_id: task.folder_id.clone(),
            size: task.size,
            started_at: task.started_at,
            completed_at: task.completed_at,
            duration_secs,
            status: format!("{:?}", task.status).to_lowercase(),
            error_message: task.error_message.clone(),
        }
    }
}

/// Appends one line for `task` to `<config>/logs/completed-YYYYMMDD.jsonl`,
/// creating the logs directory if needed.
///
/// The file is chosen by the UTC date of `now`, matching the UTC timestamps in
/// each entry; callers pass `Utc::now()` and tests pass a fixed time.
pub async fn append_completion(
    dir: &ConfigDir,
    task: &DownloadTask,
    now: DateTime<Utc>,
) -> Result<()> {
    let logs_dir = dir.logs_dir();
    let log_file = logs_dir.join(format!("completed-{}.jsonl", now.format("%Y%m%d")));
    let json_line = serde_json::to_string(&CompletedEntry::from(task))?;

    // create_dir_all, the append, and especially the fsync can block for many
    // milliseconds; keep them off the async runtime so other downloads'
    // progress is not stalled on each completion.
    let log_file_for_msg = log_file.clone();
    tokio::task::spawn_blocking(move || -> Result<()> {
        std::fs::create_dir_all(&logs_dir)?;
        let mut file = std::fs::OpenOptions::new()
            .create(true)
            .append(true)
            .open(&log_file)?;
        // One write per line keeps concurrent appends from interleaving.
        file.write_all(format!("{json_line}\n").as_bytes())?;
        file.sync_all()?;
        Ok(())
    })
    .await??;

    tracing::debug!(
        filename = task.filename.as_str(),
        path = %log_file_for_msg.display(),
        "appended completion log"
    );

    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::download::task::DownloadStatus;
    use crate::paths::{Lookup, resolve};
    use chrono::TimeZone;
    use std::path::PathBuf;
    use tempfile::TempDir;

    const KEYS: [&str; 10] = [
        "id",
        "url",
        "filename",
        "folder_id",
        "size",
        "started_at",
        "completed_at",
        "duration_secs",
        "status",
        "error_message",
    ];

    fn config_dir() -> (TempDir, ConfigDir) {
        let tmp = TempDir::new().unwrap();
        let dir = resolve(&Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        })
        .unwrap();
        (tmp, dir)
    }

    fn completed_task() -> DownloadTask {
        let mut task = DownloadTask::new(
            "https://example.com/file.zip".to_string(),
            PathBuf::from("downloads"),
        );
        task.status = DownloadStatus::Completed;
        task.size = Some(1_024_000);
        task.started_at = Some(Utc.with_ymd_and_hms(2026, 3, 4, 10, 0, 0).unwrap());
        task.completed_at = Some(Utc.with_ymd_and_hms(2026, 3, 4, 10, 5, 0).unwrap());
        task
    }

    #[test]
    fn test_completed_entry_from_task() {
        let task = completed_task();

        let entry = CompletedEntry::from(&task);

        assert_eq!(entry.id, task.id);
        assert_eq!(entry.url, "https://example.com/file.zip");
        assert_eq!(entry.filename, "file.zip");
        assert_eq!(entry.folder_id, "default");
        assert_eq!(entry.size, Some(1_024_000));
        assert_eq!(entry.status, "completed");
        assert_eq!(entry.duration_secs, Some(300.0));

        // No duration without both timestamps.
        let mut unfinished = completed_task();
        unfinished.completed_at = None;
        assert_eq!(CompletedEntry::from(&unfinished).duration_secs, None);
    }

    #[tokio::test]
    async fn test_append_completion_writes_all_keys_with_nulls() {
        let (_tmp, dir) = config_dir();
        let mut task = DownloadTask::new(
            "https://example.com/a.bin".to_string(),
            PathBuf::from("downloads"),
        );
        task.status = DownloadStatus::Error;
        task.error_message = Some("boom".to_string());
        let now = Utc.with_ymd_and_hms(2026, 3, 4, 23, 59, 59).unwrap();

        // The logs directory does not exist yet.
        assert!(!dir.logs_dir().exists());
        append_completion(&dir, &task, now).await.unwrap();

        let path = dir.logs_dir().join("completed-20260304.jsonl");
        let content = std::fs::read_to_string(path).unwrap();
        // A single line, with unknown optionals written out as null.
        assert_eq!(content.lines().count(), 1);
        assert!(content.ends_with('\n'));
        assert!(content.contains("\"size\":null"));
        assert!(content.contains("\"started_at\":null"));
        assert!(content.contains("\"duration_secs\":null"));
        assert!(content.contains("\"status\":\"error\""));
        assert!(content.contains("\"error_message\":\"boom\""));

        let value: serde_json::Value = serde_json::from_str(content.trim_end()).unwrap();
        let object = value.as_object().unwrap();
        assert_eq!(object.len(), KEYS.len());
        for key in KEYS {
            assert!(object.contains_key(key), "missing key {key}");
        }
    }

    #[tokio::test]
    async fn test_append_completion_appends_and_rotates_by_utc_date() {
        let (_tmp, dir) = config_dir();
        let task = completed_task();
        let late = Utc.with_ymd_and_hms(2026, 3, 4, 23, 59, 59).unwrap();
        let after_midnight = Utc.with_ymd_and_hms(2026, 3, 5, 0, 0, 0).unwrap();

        append_completion(&dir, &task, late).await.unwrap();
        append_completion(&dir, &task, late).await.unwrap();
        append_completion(&dir, &task, after_midnight)
            .await
            .unwrap();

        let first =
            std::fs::read_to_string(dir.logs_dir().join("completed-20260304.jsonl")).unwrap();
        let second =
            std::fs::read_to_string(dir.logs_dir().join("completed-20260305.jsonl")).unwrap();
        assert_eq!(first.lines().count(), 2);
        assert_eq!(second.lines().count(), 1);

        let entry: CompletedEntry = serde_json::from_str(first.lines().next().unwrap()).unwrap();
        assert_eq!(entry.id, task.id);
        assert_eq!(entry.size, Some(1_024_000));
        assert_eq!(entry.duration_secs, Some(300.0));
    }
}
