//! In-memory download history.
//!
//! Holds finished (completed, failed, or deleted) tasks for the Completed
//! view. It is not persisted; completed downloads are written to the daily
//! completion log instead.

use uuid::Uuid;

use super::task::DownloadTask;

/// Maximum number of history items kept. Older entries are evicted first so a
/// long-running session can't grow history without bound. Evicted completions
/// are still in the completion log.
const MAX_HISTORY: usize = 1000;

/// Finished tasks, oldest first.
#[derive(Debug, Clone, Default)]
pub struct DownloadHistory {
    items: Vec<DownloadTask>,
    /// Successful downloads added this session. Unlike `len()` it keeps
    /// growing after the cap evicts entries, so the TUI can show that a
    /// download finished even when it never appeared in the queue view.
    completed_count: usize,
}

impl DownloadHistory {
    pub fn new() -> Self {
        Self::default()
    }

    /// Adds a task unless one with the same ID is already present, then evicts
    /// the oldest entries beyond the cap. Returns whether it was added.
    pub fn add(&mut self, task: DownloadTask) -> bool {
        if self.items.iter().any(|t| t.id == task.id) {
            return false;
        }
        self.items.push(task);
        if self.items.len() > MAX_HISTORY {
            let overflow = self.items.len() - MAX_HISTORY;
            self.items.drain(0..overflow);
        }
        true
    }

    /// Adds a successfully downloaded task and counts it.
    pub fn add_completed(&mut self, task: DownloadTask) {
        if self.add(task) {
            self.completed_count += 1;
        }
    }

    pub fn completed_count(&self) -> usize {
        self.completed_count
    }

    pub fn remove(&mut self, id: Uuid) -> Option<DownloadTask> {
        let pos = self.items.iter().position(|t| t.id == id)?;
        Some(self.items.remove(pos))
    }

    pub fn get(&self, id: Uuid) -> Option<&DownloadTask> {
        self.items.iter().find(|t| t.id == id)
    }

    pub fn get_mut(&mut self, id: Uuid) -> Option<&mut DownloadTask> {
        self.items.iter_mut().find(|t| t.id == id)
    }

    pub fn all(&self) -> &[DownloadTask] {
        &self.items
    }

    pub fn len(&self) -> usize {
        self.items.len()
    }

    pub fn is_empty(&self) -> bool {
        self.items.is_empty()
    }

    pub fn clear(&mut self) {
        self.items.clear();
    }
}

#[cfg(test)]
mod tests {
    use super::super::task::DownloadStatus;
    use super::*;
    use std::path::PathBuf;

    fn create_test_task(status: DownloadStatus) -> DownloadTask {
        let mut task = DownloadTask::new(
            "http://example.com/file.txt".to_string(),
            PathBuf::from("downloads"),
        );
        task.status = status;
        task
    }

    #[test]
    fn test_history_clear() {
        let mut history = DownloadHistory::new();
        assert!(history.is_empty());

        history.add(create_test_task(DownloadStatus::Completed));
        history.add(create_test_task(DownloadStatus::Error));
        assert_eq!(history.len(), 2);

        history.clear();

        assert!(history.is_empty());
    }

    #[test]
    fn test_history_no_duplicates() {
        let mut history = DownloadHistory::new();
        let task = create_test_task(DownloadStatus::Completed);
        let id = task.id;

        history.add(task.clone());
        history.add(task);

        assert_eq!(history.len(), 1);
        assert!(history.get(id).is_some());
    }

    #[test]
    fn test_history_remove() {
        let mut history = DownloadHistory::new();
        let task = create_test_task(DownloadStatus::Completed);
        let id = task.id;

        history.add(task);
        let removed = history.remove(id);

        assert!(removed.is_some());
        assert!(history.is_empty());
    }

    #[test]
    fn test_history_caps_at_max() {
        let mut history = DownloadHistory::new();
        let first = create_test_task(DownloadStatus::Completed);
        let first_id = first.id;
        history.add(first);
        for _ in 0..(MAX_HISTORY + 49) {
            history.add(create_test_task(DownloadStatus::Completed));
        }
        assert_eq!(history.len(), MAX_HISTORY);
        // The oldest entry is the one evicted.
        assert!(history.get(first_id).is_none());
    }

    #[test]
    fn test_completed_count_survives_eviction() {
        let mut history = DownloadHistory::new();
        let task = create_test_task(DownloadStatus::Completed);
        history.add_completed(task.clone());
        history.add_completed(task);
        history.add(create_test_task(DownloadStatus::Deleted));
        assert_eq!(history.completed_count(), 1);
        for _ in 0..MAX_HISTORY {
            history.add_completed(create_test_task(DownloadStatus::Completed));
        }
        assert_eq!(history.len(), MAX_HISTORY);
        assert_eq!(history.completed_count(), MAX_HISTORY + 1);
    }
}
