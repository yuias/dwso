use chrono::{DateTime, Utc};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::PathBuf;
use uuid::Uuid;

/// Log entry for download events
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct LogEntry {
    pub timestamp: DateTime<Utc>,
    pub level: LogLevel,
    pub message: String,
}

/// Log level for entries
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum LogLevel {
    Info,
    Warn,
    Error,
}

impl LogEntry {
    pub fn info(message: impl Into<String>) -> Self {
        Self {
            timestamp: Utc::now(),
            level: LogLevel::Info,
            message: message.into(),
        }
    }

    pub fn warn(message: impl Into<String>) -> Self {
        Self {
            timestamp: Utc::now(),
            level: LogLevel::Warn,
            message: message.into(),
        }
    }

    pub fn error(message: impl Into<String>) -> Self {
        Self {
            timestamp: Utc::now(),
            level: LogLevel::Error,
            message: message.into(),
        }
    }
}

/// Represents a single download task.
///
/// The serialized form is one entry of `queue.json`; the keys, the omission of
/// unset optional fields, and the lowercase enums are part of that file format.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct DownloadTask {
    pub id: Uuid,
    pub url: String,
    pub filename: String,
    pub save_path: PathBuf,
    pub folder_id: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub size: Option<u64>,
    pub downloaded: u64,
    pub status: DownloadStatus,
    pub priority: i32,
    pub created_at: DateTime<Utc>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub started_at: Option<DateTime<Utc>>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub completed_at: Option<DateTime<Utc>>,
    #[serde(default)]
    pub headers: BTreeMap<String, String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub user_agent: Option<String>,
    pub resume_supported: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub etag: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub last_modified: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub error_message: Option<String>,
    #[serde(default)]
    pub logs: Vec<LogEntry>,
    pub retry_count: u32,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub last_status_code: Option<u16>,
    /// True once some attempt resolved and deduped `filename` for this
    /// task's current `folder_id`/`save_path` -- i.e. `filename` is verified
    /// to identify this task's own on-disk file, not one borrowed from an
    /// unrelated file that happens to share the name a server/redirect would
    /// otherwise re-derive. A retry may only treat itself as resuming when
    /// this is true.
    pub filename_settled: bool,
    /// File name the user chose when adding. When set, a fresh start uses it
    /// instead of the server/redirect name; it is still deduped against
    /// existing files. Kept separately from `filename` because that field may
    /// carry a dedupe suffix valid only in an earlier directory.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub user_filename: Option<String>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum DownloadStatus {
    Pending,
    Downloading,
    Paused,
    Completed,
    Error,
    Deleted,
}

/// Derive a filename from a URL's last path segment, falling back to
/// "download" when the URL ends in `/` (empty segment) or has no path.
fn filename_from_url(url: &str) -> String {
    let name = url
        .rsplit('/')
        .next()
        .unwrap_or("")
        .split('?')
        .next()
        .unwrap_or("");
    if name.is_empty() {
        "download".to_string()
    } else {
        name.to_string()
    }
}

impl DownloadTask {
    pub fn new(url: String, save_path: PathBuf) -> Self {
        Self::build(
            url,
            "default".to_string(),
            save_path,
            BTreeMap::new(),
            None,
            "Download task created".to_string(),
        )
    }

    /// Create a pending task with a folder's defaults applied. The caller
    /// resolves the save path (folder path or app default) and passes the
    /// folder's default headers and user agent; the headers are copied so later
    /// edits to the task never reach the folder.
    pub fn new_with_folder(
        url: String,
        folder_id: String,
        save_path: PathBuf,
        default_headers: &BTreeMap<String, String>,
        user_agent: Option<String>,
    ) -> Self {
        let headers = default_headers
            .iter()
            .map(|(k, v)| (k.clone(), v.clone()))
            .collect();
        let created = format!("Download task created in folder '{folder_id}'");
        Self::build(url, folder_id, save_path, headers, user_agent, created)
    }

    fn build(
        url: String,
        folder_id: String,
        save_path: PathBuf,
        headers: BTreeMap<String, String>,
        user_agent: Option<String>,
        created_message: String,
    ) -> Self {
        let filename = filename_from_url(&url);
        Self {
            id: Uuid::new_v4(),
            url,
            filename,
            save_path,
            folder_id,
            size: None,
            downloaded: 0,
            status: DownloadStatus::Pending,
            priority: 0,
            created_at: Utc::now(),
            started_at: None,
            completed_at: None,
            headers,
            user_agent,
            resume_supported: false,
            etag: None,
            last_modified: None,
            error_message: None,
            logs: vec![LogEntry::info(created_message)],
            retry_count: 0,
            last_status_code: None,
            filename_settled: false,
            user_filename: None,
        }
    }

    /// Records a user-chosen file name, sanitized to a bare file name so it
    /// cannot leave the save directory. `filename` is set too so the queue
    /// shows the chosen name before the download starts.
    pub fn set_user_filename(&mut self, name: String) {
        let safe_name = crate::file::naming::sanitize_filename(&name);
        self.filename = safe_name.clone();
        self.user_filename = Some(safe_name);
    }

    /// True while no attempt has written or settled a name for this task: it
    /// is still pending, nothing is on disk and `filename` was never deduped.
    /// A user-chosen name may only be changed in this state.
    pub fn never_started(&self) -> bool {
        self.status == DownloadStatus::Pending && self.downloaded == 0 && !self.filename_settled
    }

    /// Add an info log entry
    pub fn log_info(&mut self, message: String) {
        self.logs.push(LogEntry::info(message));
    }

    /// Add a warning log entry
    pub fn log_warn(&mut self, message: String) {
        self.logs.push(LogEntry::warn(message));
    }

    /// Add an error log entry
    pub fn log_error(&mut self, message: String) {
        self.logs.push(LogEntry::error(message));
    }

    /// Calculate current download speed in bytes per second
    /// Returns None if the task is not actively downloading
    pub fn speed(&self) -> Option<f64> {
        if self.status != DownloadStatus::Downloading {
            return None;
        }

        let started = self.started_at?;
        let elapsed = Utc::now().signed_duration_since(started);
        let elapsed_secs = elapsed.num_milliseconds() as f64 / 1000.0;

        if elapsed_secs > 0.0 && self.downloaded > 0 {
            Some(self.downloaded as f64 / elapsed_secs)
        } else {
            None
        }
    }

    /// Calculate estimated time remaining in seconds
    /// Returns None if speed is zero, size is unknown, or already completed
    pub fn eta_seconds(&self) -> Option<u64> {
        if self.status != DownloadStatus::Downloading {
            return None;
        }

        let total_size = self.size?;
        let remaining = total_size.saturating_sub(self.downloaded);

        if remaining == 0 {
            return Some(0);
        }

        let speed = self.speed()?;
        if speed > 0.0 {
            Some((remaining as f64 / speed) as u64)
        } else {
            None
        }
    }

    /// Format ETA as human-readable string (e.g., "2h 15m", "45s")
    pub fn eta_display(&self) -> Option<String> {
        let seconds = self.eta_seconds()?;
        Some(format_duration(seconds))
    }

    /// Replace any existing key equal ignoring ASCII case, then insert `name`
    /// as given (so a later lookup sees the caller's exact casing).
    pub fn set_header(&mut self, name: &str, value: &str) {
        self.remove_header(name);
        self.headers.insert(name.to_string(), value.to_string());
    }

    /// Remove a header matching `name` case-insensitively. Returns whether a
    /// header was removed.
    pub fn remove_header(&mut self, name: &str) -> bool {
        let existing_key = self
            .headers
            .keys()
            .find(|k| k.eq_ignore_ascii_case(name))
            .cloned();
        match existing_key {
            Some(key) => {
                self.headers.remove(&key);
                true
            }
            None => false,
        }
    }
}

/// Format duration in seconds to human-readable string
pub fn format_duration(seconds: u64) -> String {
    if seconds < 60 {
        format!("{}s", seconds)
    } else if seconds < 3600 {
        let mins = seconds / 60;
        let secs = seconds % 60;
        if secs > 0 {
            format!("{}m {}s", mins, secs)
        } else {
            format!("{}m", mins)
        }
    } else {
        let hours = seconds / 3600;
        let mins = (seconds % 3600) / 60;
        if mins > 0 {
            format!("{}h {}m", hours, mins)
        } else {
            format!("{}h", hours)
        }
    }
}

#[cfg(test)]
mod filename_tests {
    use super::filename_from_url;

    #[test]
    fn derives_last_path_segment_or_falls_back() {
        let cases = [
            ("https://host/path/file.zip", "file.zip"),
            ("https://host/file.zip?a=1", "file.zip"),
            // A URL ending in '/' yields an empty segment -> fallback.
            ("https://host/path/", "download"),
            ("https://host/", "download"),
        ];
        for (url, want) in cases {
            assert_eq!(filename_from_url(url), want, "url: {url}");
        }
    }
}

#[cfg(test)]
mod header_tests {
    use super::{DownloadTask, PathBuf};

    #[test]
    fn set_header_replaces_case_insensitive() {
        let mut task = DownloadTask::new("https://host/f".to_string(), PathBuf::from("."));
        task.headers
            .insert("referer".to_string(), "https://old/".to_string());
        task.set_header("Referer", "https://new/");

        assert_eq!(
            task.headers.get("Referer").map(String::as_str),
            Some("https://new/")
        );
        assert!(!task.headers.contains_key("referer"));
        assert_eq!(task.headers.len(), 1);
    }

    #[test]
    fn remove_header_case_insensitive() {
        let mut task = DownloadTask::new("https://host/f".to_string(), PathBuf::from("."));
        task.headers.insert("X-Test".to_string(), "1".to_string());

        assert!(task.remove_header("x-test"));
        assert!(task.headers.is_empty());
        assert!(!task.remove_header("x-test"));
    }
}

#[cfg(test)]
mod model_tests {
    use super::*;
    use chrono::Duration;

    fn new_task() -> DownloadTask {
        DownloadTask::new("https://host/f".to_string(), PathBuf::from("."))
    }

    #[test]
    fn new_applies_defaults() {
        let task = DownloadTask::new("https://host/dir/a.bin".to_string(), PathBuf::from("save"));
        assert_eq!(task.filename, "a.bin");
        assert_eq!(task.save_path, PathBuf::from("save"));
        assert_eq!(task.folder_id, "default");
        assert_eq!(task.status, DownloadStatus::Pending);
        assert_eq!(task.logs.len(), 1);
        assert_eq!(task.logs[0].message, "Download task created");
        assert_eq!(task.logs[0].level, LogLevel::Info);
        assert!(task.never_started());
    }

    #[test]
    fn new_with_folder_applies_folder_defaults_and_copies_headers() {
        let defaults = BTreeMap::from([("Cookie".to_string(), "a=b".to_string())]);
        let mut task = DownloadTask::new_with_folder(
            "https://host/f.bin".to_string(),
            "work".to_string(),
            PathBuf::from("folder"),
            &defaults,
            Some("agent/1".to_string()),
        );

        assert_eq!(task.folder_id, "work");
        assert_eq!(task.save_path, PathBuf::from("folder"));
        assert_eq!(task.user_agent.as_deref(), Some("agent/1"));
        assert_eq!(task.headers.get("Cookie").map(String::as_str), Some("a=b"));
        assert_eq!(
            task.logs[0].message,
            "Download task created in folder 'work'"
        );

        task.set_header("X-New", "1");
        assert!(!defaults.contains_key("X-New"));
    }

    #[test]
    fn never_started_requires_pending_empty_and_unsettled() {
        let mut task = new_task();
        assert!(task.never_started());

        task.downloaded = 1;
        assert!(!task.never_started());
        task.downloaded = 0;

        task.filename_settled = true;
        assert!(!task.never_started());
        task.filename_settled = false;

        task.status = DownloadStatus::Paused;
        assert!(!task.never_started());
    }

    #[test]
    fn log_helpers_append_in_order_with_levels() {
        let mut task = new_task();
        task.log_info("i".to_string());
        task.log_warn("w".to_string());
        task.log_error("e".to_string());

        let got: Vec<_> = task.logs[1..]
            .iter()
            .map(|l| (l.level, l.message.as_str()))
            .collect();
        assert_eq!(
            got,
            [
                (LogLevel::Info, "i"),
                (LogLevel::Warn, "w"),
                (LogLevel::Error, "e")
            ]
        );
    }

    #[test]
    fn set_user_filename_sanitizes_both_names() {
        let mut task = new_task();
        task.set_user_filename("my<file>.bin".to_string());
        assert_eq!(task.filename, "my_file_.bin");
        assert_eq!(task.user_filename.as_deref(), Some("my_file_.bin"));
    }

    #[test]
    fn format_duration_units() {
        let cases = [
            (0, "0s"),
            (45, "45s"),
            (60, "1m"),
            (185, "3m 5s"),
            (3599, "59m 59s"),
            (3600, "1h"),
            (8100, "2h 15m"),
            (7230, "2h"),
        ];
        for (secs, want) in cases {
            assert_eq!(format_duration(secs), want, "secs: {secs}");
        }
    }

    #[test]
    fn speed_and_eta_need_a_downloading_task_with_progress() {
        let mut task = new_task();
        assert_eq!(task.speed(), None);

        task.status = DownloadStatus::Downloading;
        task.started_at = Some(Utc::now() - Duration::seconds(10));
        task.downloaded = 1000;
        task.size = Some(5000);

        // Elapsed time is at least 10 s, so the speed is at most 100 B/s; the
        // lower bound only guards against a stalled test runner.
        let speed = task.speed().expect("speed with progress");
        assert!((10.0..=100.0).contains(&speed), "speed: {speed}");
        assert!(task.eta_seconds().is_some());
        assert!(task.eta_display().is_some_and(|s| s.ends_with('s')));

        task.downloaded = 0;
        assert_eq!(task.speed(), None);
        assert_eq!(task.eta_seconds(), None);

        task.downloaded = 5000;
        assert_eq!(task.eta_seconds(), Some(0));
        task.downloaded = 6000; // overshoot must not underflow
        assert_eq!(task.eta_seconds(), Some(0));

        task.size = None;
        assert_eq!(task.eta_seconds(), None);
    }
}

#[cfg(test)]
mod json_tests {
    use super::*;
    use chrono::TimeZone;
    use serde_json::{Value, json};

    fn full_task() -> DownloadTask {
        let ts = Utc.with_ymd_and_hms(2026, 3, 4, 5, 6, 7).unwrap()
            + chrono::Duration::milliseconds(123);
        let mut task = DownloadTask::new("https://host/f.bin".to_string(), PathBuf::from("save"));
        task.folder_id = "folder-1".to_string();
        task.size = Some(1 << 40);
        task.downloaded = 12345;
        task.status = DownloadStatus::Error;
        task.priority = -7;
        task.created_at = ts;
        task.started_at = Some(ts + chrono::Duration::seconds(1));
        task.completed_at = Some(ts + chrono::Duration::minutes(1));
        task.headers = BTreeMap::from([
            ("Referer".to_string(), "https://r/".to_string()),
            ("X-A".to_string(), "b".to_string()),
        ]);
        task.user_agent = Some("agent/2".to_string());
        task.resume_supported = true;
        task.etag = Some("\"abc\"".to_string());
        task.last_modified = Some("Wed, 21 Oct 2015 07:28:00 GMT".to_string());
        task.error_message = Some("boom".to_string());
        task.log_warn("careful".to_string());
        task.retry_count = 4;
        task.last_status_code = Some(503);
        task.filename_settled = true;
        task.user_filename = Some("mine.bin".to_string());
        task
    }

    #[test]
    fn unset_optionals_are_omitted_and_required_keys_written() {
        let value = serde_json::to_value(DownloadTask::new(
            "https://host/f".to_string(),
            PathBuf::from("."),
        ))
        .unwrap();
        let obj = value.as_object().unwrap();

        for key in [
            "size",
            "started_at",
            "completed_at",
            "user_agent",
            "etag",
            "last_modified",
            "error_message",
            "last_status_code",
            "user_filename",
        ] {
            assert!(!obj.contains_key(key), "unset {key} was serialized");
        }
        for key in [
            "id",
            "url",
            "filename",
            "save_path",
            "folder_id",
            "downloaded",
            "status",
            "priority",
            "created_at",
            "headers",
            "resume_supported",
            "logs",
            "retry_count",
            "filename_settled",
        ] {
            assert!(obj.contains_key(key), "{key} missing");
        }
        assert_eq!(obj["headers"], json!({}));
        assert_eq!(obj["filename_settled"], json!(false));
    }

    #[test]
    fn enums_serialize_lowercase() {
        let task = full_task();
        let value = serde_json::to_value(&task).unwrap();
        assert_eq!(value["status"], "error");
        assert_eq!(value["logs"][0]["level"], "info");
        assert_eq!(value["logs"][1]["level"], "warn");
        assert_eq!(
            serde_json::to_value(LogLevel::Error).unwrap(),
            Value::from("error")
        );
    }

    #[test]
    fn full_round_trip_is_lossless() {
        let orig = full_task();
        let data = serde_json::to_string_pretty(&orig).unwrap();

        let value: Value = serde_json::from_str(&data).unwrap();
        assert_eq!(value["created_at"], "2026-03-04T05:06:07.123Z");
        for key in [
            "size",
            "started_at",
            "completed_at",
            "user_agent",
            "etag",
            "last_modified",
            "error_message",
            "last_status_code",
            "user_filename",
        ] {
            assert!(value.get(key).is_some(), "{key} missing");
        }

        let back: DownloadTask = serde_json::from_str(&data).unwrap();
        assert_eq!(back, orig);
    }
}
