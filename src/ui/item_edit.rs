//! Pure model for the item editor dialog (save path, referrer, and file name).
//! Kept free of TUI state so it can be unit-tested without a UI harness.

use std::path::PathBuf;
use uuid::Uuid;

use crate::download::manager::SetFilenameError;
use crate::download::task::DownloadTask;
use crate::ipc::protocol::HeaderEdit;

/// One editable text field; `original` is the prefill used to detect changes.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct TextField {
    pub original: String,
    pub value: String,
}

impl TextField {
    pub fn new(original: impl Into<String>) -> Self {
        let original = original.into();
        let value = original.clone();
        Self { original, value }
    }

    /// Compares trimmed values so surrounding whitespace typed by mistake
    /// does not count as an edit.
    pub fn is_changed(&self) -> bool {
        self.value.trim() != self.original.trim()
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ItemEditorField {
    SavePath,
    Referrer,
}

impl ItemEditorField {
    pub fn next(self) -> Self {
        match self {
            ItemEditorField::SavePath => ItemEditorField::Referrer,
            ItemEditorField::Referrer => ItemEditorField::SavePath,
        }
    }

    pub fn prev(self) -> Self {
        // Only two fields, so prev and next coincide.
        self.next()
    }
}

#[derive(Debug, Clone)]
pub struct ItemEditorState {
    /// From `get_target_download_ids()` at open time (selection or focused item).
    pub targets: Vec<Uuid>,
    pub focus: ItemEditorField,
    pub save_path: TextField,
    pub referrer: TextField,
    /// Current file name. Only edits made while `filename_editable` count.
    pub filename: TextField,
    /// True for a single target whose download has never started; the name is
    /// locked afterwards (the core re-checks on apply).
    pub filename_editable: bool,
    /// Non-Referer headers of the focused task, name-sorted, values already masked.
    pub other_headers: Vec<(String, String)>,
}

impl ItemEditorState {
    /// Prefill from the focused task; `targets` may contain more ids (multi-select).
    pub fn from_task(task: &DownloadTask, targets: Vec<Uuid>) -> Self {
        let referrer = find_header(task, "Referer").unwrap_or("");
        Self {
            focus: ItemEditorField::Referrer,
            save_path: TextField::new(task.save_path.to_string_lossy().into_owned()),
            referrer: TextField::new(referrer),
            filename: TextField::new(task.filename.clone()),
            filename_editable: targets.len() == 1 && task.never_started(),
            targets,
            other_headers: masked_headers(task),
        }
    }

    /// Value of the focused field.
    pub fn focused_mut(&mut self) -> &mut String {
        match self.focus {
            ItemEditorField::SavePath => &mut self.save_path.value,
            ItemEditorField::Referrer => &mut self.referrer.value,
        }
    }

    /// None when the referrer is unchanged. Empty (after trim) => clear_referrer = true,
    /// so the folder/app referrer policy applies again at start time.
    pub fn header_edit(&self) -> Option<HeaderEdit> {
        if !self.referrer.is_changed() {
            return None;
        }
        let trimmed = self.referrer.value.trim();
        if trimmed.is_empty() {
            Some(HeaderEdit {
                clear_referrer: true,
                ..Default::default()
            })
        } else {
            Some(HeaderEdit {
                referrer: Some(trimmed.to_string()),
                ..Default::default()
            })
        }
    }

    /// None when unchanged or empty (empty save path is not a valid edit).
    pub fn new_save_path(&self) -> Option<PathBuf> {
        if !self.save_path.is_changed() {
            return None;
        }
        let trimmed = self.save_path.value.trim();
        if trimmed.is_empty() {
            None
        } else {
            Some(PathBuf::from(trimmed))
        }
    }

    /// The new file name (trimmed) when the field is editable and was changed.
    /// Validity is checked by `validate`; the core checks it again.
    pub fn new_filename(&self) -> Option<String> {
        if self.filename_editable && self.filename.is_changed() {
            Some(self.filename.value.trim().to_string())
        } else {
            None
        }
    }

    /// Err(message id) when the referrer contains control characters (CR/LF etc.),
    /// which would fail in `HttpClient::build_headers` at download time, or when
    /// a changed file name is not a valid bare file name.
    pub fn validate(&self) -> Result<(), &'static str> {
        if !is_valid_referrer(&self.referrer.value) {
            return Err("dialog-item-edit-invalid-referrer");
        }
        if self
            .new_filename()
            .is_some_and(|name| !is_valid_filename(&name))
        {
            return Err("dialog-item-edit-invalid-filename");
        }
        Ok(())
    }
}

/// Case-insensitive lookup of a header in `task.headers`. `DownloadTask` has
/// no such getter (only `set_header`/`remove_header`, which mutate).
pub fn find_header<'a>(task: &'a DownloadTask, name: &str) -> Option<&'a str> {
    task.headers
        .iter()
        .find(|(k, _)| k.eq_ignore_ascii_case(name))
        .map(|(_, v)| v.as_str())
}

/// Non-Referer headers, sorted by name (case-insensitive), values masked with
/// `crate::util::redact::display_header_value`.
pub fn masked_headers(task: &DownloadTask) -> Vec<(String, String)> {
    let mut headers: Vec<(String, String)> = task
        .headers
        .iter()
        .filter(|(k, _)| !k.eq_ignore_ascii_case("Referer"))
        .map(|(k, v)| {
            (
                k.clone(),
                crate::util::redact::display_header_value(k, v).to_string(),
            )
        })
        .collect();
    headers.sort_by_cached_key(|(name, _)| name.to_ascii_lowercase());
    headers
}

/// Referrer check shared by the editor and the add dialog: true when it has no control chars.
pub fn is_valid_referrer(value: &str) -> bool {
    !value.chars().any(|c| c.is_control())
}

/// File name check shared with the add dialog: non-empty and unchanged by
/// `sanitize_filename`, so it cannot leave the save directory or hit a
/// reserved name.
pub fn is_valid_filename(name: &str) -> bool {
    !name.is_empty() && crate::file::naming::sanitize_filename(name) == name
}

/// Sets `Referer` on a newly built task when `referrer` (trimmed) is non-empty; no-op otherwise.
pub fn apply_add_referrer(task: &mut DownloadTask, referrer: &str) {
    let trimmed = referrer.trim();
    if !trimmed.is_empty() {
        task.set_header("Referer", trimmed);
    }
}

/// Outcome of applying an edit to several targets.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct ItemEditReport {
    pub changed: usize,
    pub busy: usize,
    pub not_found: usize,
    pub failed: usize,
}

/// Applies `header_edit`/`new_save_path`/`new_filename` to every target, mirroring the CLI
/// `modify` path (`edit_task_headers` + `apply_header_edit`) for the referrer and
/// `change_save_path` for the path. `new_filename` goes through `set_user_filename`, which
/// refuses a task that has started; that counts as `failed`. A busy or not-found referrer
/// edit skips the path for that target, since the task either does not exist or is about
/// to overwrite this edit on its own. Does not persist; the caller saves the queue when
/// `changed > 0`.
pub async fn apply_item_edit(
    manager: &crate::download::manager::DownloadManager,
    targets: &[Uuid],
    header_edit: Option<&HeaderEdit>,
    new_save_path: Option<&std::path::Path>,
    new_filename: Option<&str>,
) -> ItemEditReport {
    let mut report = ItemEditReport::default();
    for &id in targets {
        let mut applied = false;
        if let Some(edit) = header_edit {
            match manager
                .edit_task_headers(id, |task| crate::host::apply_header_edit(task, edit))
                .await
            {
                Ok(_) => applied = true,
                Err(crate::download::manager::EditHeadersError::Busy(_, _)) => {
                    report.busy += 1;
                    continue;
                }
                Err(crate::download::manager::EditHeadersError::NotFound) => {
                    report.not_found += 1;
                    continue;
                }
            }
        }
        if let Some(path) = new_save_path {
            match manager.change_save_path(id, path.to_path_buf()).await {
                Ok(()) => applied = true,
                Err(crate::download::manager::ChangeSavePathError::Busy(_)) => report.busy += 1,
                Err(_) => report.failed += 1,
            }
        }
        if let Some(name) = new_filename {
            match manager.set_user_filename(id, name).await {
                Ok(()) => applied = true,
                Err(SetFilenameError::Busy(_)) => report.busy += 1,
                Err(SetFilenameError::NotFound) => report.not_found += 1,
                Err(SetFilenameError::AlreadyStarted | SetFilenameError::InvalidName) => {
                    report.failed += 1;
                }
            }
        }
        if applied {
            report.changed += 1;
        }
    }
    report
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::download::manager::test_support::{TestEnv, test_manager};
    use crate::download::manager::{DownloadManager, SetFilenameError};
    use crate::download::task::DownloadStatus;

    fn task_with_headers(headers: &[(&str, &str)]) -> DownloadTask {
        let mut task = DownloadTask::new("https://example.org/f".to_string(), PathBuf::from("dir"));
        for (name, value) in headers {
            task.set_header(name, value);
        }
        task
    }

    fn referrer_edit(url: &str) -> HeaderEdit {
        HeaderEdit {
            referrer: Some(url.to_string()),
            ..Default::default()
        }
    }

    #[test]
    fn referrer_edit_maps_to_header_edit() {
        // A lower-case `referer` still prefills; blanks around it are no change.
        let task = task_with_headers(&[("referer", "https://a.example/")]);
        let mut state = ItemEditorState::from_task(&task, vec![task.id]);
        assert_eq!(state.referrer.original, "https://a.example/");
        assert_eq!(state.header_edit(), None);
        state.referrer.value = "  https://a.example/  ".to_string();
        assert_eq!(state.header_edit(), None);

        state.referrer.value = "https://b.example/".to_string();
        assert_eq!(
            state.header_edit(),
            Some(referrer_edit("https://b.example/"))
        );
        state.referrer.value = String::new();
        assert_eq!(
            state.header_edit(),
            Some(HeaderEdit {
                clear_referrer: true,
                ..Default::default()
            })
        );
    }

    #[test]
    fn save_path_edit_ignores_unchanged_and_blank() {
        let task = task_with_headers(&[]);
        let mut state = ItemEditorState::from_task(&task, vec![task.id]);
        assert_eq!(state.new_save_path(), None);
        state.save_path.value = "   ".to_string();
        assert_eq!(state.new_save_path(), None);
        state.save_path.value = " elsewhere ".to_string();
        assert_eq!(state.new_save_path(), Some(PathBuf::from("elsewhere")));
    }

    #[test]
    fn validate_rejects_control_chars_and_changed_bad_names() {
        let task = task_with_headers(&[]);
        let mut state = ItemEditorState::from_task(&task, vec![task.id]);
        assert_eq!(state.new_filename(), None);
        assert_eq!(state.validate(), Ok(()));

        state.referrer.value = "https://a.example/\r\nEvil-Header: x".to_string();
        assert_eq!(state.validate(), Err("dialog-item-edit-invalid-referrer"));
        state.referrer.value.clear();

        state.filename.value = "  mine.bin ".to_string();
        assert_eq!(state.new_filename().as_deref(), Some("mine.bin"));
        assert_eq!(state.validate(), Ok(()));
        for bad in ["", "   ", "a/b", "bad."] {
            state.filename.value = bad.to_string();
            assert_eq!(
                state.validate(),
                Err("dialog-item-edit-invalid-filename"),
                "{bad:?}"
            );
        }
    }

    #[test]
    fn file_name_is_editable_only_for_one_unstarted_target() {
        let task = task_with_headers(&[]);
        assert!(ItemEditorState::from_task(&task, vec![task.id]).filename_editable);
        assert!(
            !ItemEditorState::from_task(&task, vec![task.id, Uuid::new_v4()]).filename_editable
        );

        let mut started = task_with_headers(&[]);
        started.downloaded = 1;
        let mut state = ItemEditorState::from_task(&started, vec![started.id]);
        state.filename.value = "other.bin".to_string();
        assert_eq!(
            state.new_filename(),
            None,
            "a locked field never produces an edit"
        );
    }

    #[test]
    fn masked_headers_hides_cookie_and_excludes_referer() {
        let task = task_with_headers(&[
            ("Referer", "https://a.example/"),
            ("Cookie", "session=secret"),
            ("X-Custom", "value"),
        ]);
        assert_eq!(
            masked_headers(&task),
            vec![
                ("Cookie".to_string(), "<redacted>".to_string()),
                ("X-Custom".to_string(), "value".to_string()),
            ]
        );
    }

    #[test]
    fn focus_wraps_both_ways() {
        assert_eq!(ItemEditorField::SavePath.next(), ItemEditorField::Referrer);
        assert_eq!(ItemEditorField::Referrer.next(), ItemEditorField::SavePath);
        assert_eq!(ItemEditorField::SavePath.prev(), ItemEditorField::Referrer);
        assert_eq!(ItemEditorField::Referrer.prev(), ItemEditorField::SavePath);
    }

    #[test]
    fn add_referrer_sets_trimmed_header_only_when_non_empty() {
        let mut task = task_with_headers(&[]);
        apply_add_referrer(&mut task, "   ");
        assert_eq!(find_header(&task, "Referer"), None);
        apply_add_referrer(&mut task, "  https://a.example/  ");
        assert_eq!(find_header(&task, "Referer"), Some("https://a.example/"));
    }

    async fn manager_with_task(headers: &[(&str, &str)]) -> (TestEnv, DownloadManager, Uuid) {
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let task = task_with_headers(headers);
        let id = task.id;
        manager.add_download(task).await;
        (env, manager, id)
    }

    #[tokio::test]
    async fn apply_both_fields_on_one_target_counts_as_one_changed() {
        let (_env, manager, id) = manager_with_task(&[]).await;
        let new_path = PathBuf::from("moved");
        let edit = referrer_edit("https://a.example/");
        let report = apply_item_edit(&manager, &[id], Some(&edit), Some(&new_path), None).await;
        assert_eq!(
            report,
            ItemEditReport {
                changed: 1,
                ..Default::default()
            },
            "a target counts as changed once, not per applied field"
        );
        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(task.save_path, new_path);
        assert_eq!(find_header(&task, "Referer"), Some("https://a.example/"));
    }

    #[tokio::test]
    async fn apply_multiple_targets_counts_each() {
        let (_env, manager, id) = manager_with_task(&[]).await;
        let edit = referrer_edit("https://a.example/");
        let report =
            apply_item_edit(&manager, &[id, Uuid::new_v4()], Some(&edit), None, None).await;
        assert_eq!(
            report,
            ItemEditReport {
                changed: 1,
                not_found: 1,
                ..Default::default()
            }
        );
    }

    #[tokio::test]
    async fn apply_skips_running_task_as_busy() {
        let (_env, manager, id) = manager_with_task(&[]).await;
        let original_path = manager.get_by_id(id).await.expect("task queued").save_path;
        let handle = tokio::spawn(std::future::pending::<()>());
        manager.insert_active_handle_for_test(id, handle).await;

        // The referrer edit is refused first, so the path is not applied either.
        let edit = referrer_edit("https://a.example/");
        let new_path = PathBuf::from("moved");
        let busy = ItemEditReport {
            busy: 1,
            ..Default::default()
        };
        assert_eq!(
            apply_item_edit(&manager, &[id], Some(&edit), Some(&new_path), None).await,
            busy
        );
        // A path-only edit reaches `change_save_path`'s own busy check.
        assert_eq!(
            apply_item_edit(&manager, &[id], None, Some(&new_path), None).await,
            busy
        );

        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(find_header(&task, "Referer"), None);
        assert_eq!(task.save_path, original_path);

        manager.abort_active_handle_for_test(id).await;
    }

    #[tokio::test]
    async fn file_name_edit_sets_user_filename_on_unstarted_task() {
        let (_env, manager, id) = manager_with_task(&[]).await;
        let report = apply_item_edit(&manager, &[id], None, None, Some("mine.bin")).await;
        assert_eq!(
            report,
            ItemEditReport {
                changed: 1,
                ..Default::default()
            }
        );
        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(task.filename, "mine.bin");
        assert_eq!(task.user_filename.as_deref(), Some("mine.bin"));
    }

    #[tokio::test]
    async fn file_name_edit_is_rejected_after_download_started() {
        // Every state a started download can be in, including ones with no
        // live handle (the check must not depend on the handle).
        type MakeStarted = fn(&mut DownloadTask);
        let cases: [(&str, MakeStarted); 5] = [
            ("downloading", |t| t.status = DownloadStatus::Downloading),
            ("paused with bytes", |t| {
                t.status = DownloadStatus::Paused;
                t.downloaded = 10;
            }),
            ("pending but bytes on disk", |t| t.downloaded = 10),
            ("pending but name settled", |t| t.filename_settled = true),
            ("error", |t| t.status = DownloadStatus::Error),
        ];
        let env = TestEnv::new();
        let manager = test_manager(&env);
        for (label, started) in cases {
            let mut task = task_with_headers(&[]);
            started(&mut task);
            let id = task.id;
            let original = task.filename.clone();
            manager.add_download(task).await;

            let report = apply_item_edit(&manager, &[id], None, None, Some("mine.bin")).await;
            assert_eq!(
                report,
                ItemEditReport {
                    failed: 1,
                    ..Default::default()
                },
                "{label}"
            );
            let task = manager.get_by_id(id).await.expect("task still queued");
            assert_eq!(task.filename, original, "{label}");
            assert_eq!(task.user_filename, None, "{label}");
        }
    }

    #[tokio::test]
    async fn file_name_edit_is_rejected_while_claim_or_handle_is_held() {
        let (_env, manager, id) = manager_with_task(&[]).await;
        {
            let _claim = manager.hold_claim_for_test(id);
            assert_eq!(
                manager.set_user_filename(id, "mine.bin").await,
                Err(SetFilenameError::Busy(id))
            );
        }
        let handle = tokio::spawn(std::future::pending::<()>());
        manager.insert_active_handle_for_test(id, handle).await;
        assert_eq!(
            manager.set_user_filename(id, "mine.bin").await,
            Err(SetFilenameError::Busy(id))
        );
        manager.abort_active_handle_for_test(id).await;
        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(task.user_filename, None);
    }

    #[tokio::test]
    async fn file_name_edit_rejects_unknown_id_and_invalid_names() {
        let (_env, manager, id) = manager_with_task(&[]).await;
        assert_eq!(
            manager.set_user_filename(Uuid::new_v4(), "mine.bin").await,
            Err(SetFilenameError::NotFound)
        );
        for bad in ["", "a/b.bin", "..\\x", "trailing.", "NUL"] {
            assert_eq!(
                manager.set_user_filename(id, bad).await,
                Err(SetFilenameError::InvalidName),
                "{bad:?}"
            );
        }
        let task = manager.get_by_id(id).await.expect("task still queued");
        assert_eq!(task.user_filename, None);
    }
}
