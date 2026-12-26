//! The line that decides which download may run.
//!
//! Every started download enters one line, whatever its folder. A download
//! runs when it holds a slot; it gets one when it is the earliest waiting
//! download that fits the limits: the application-wide count, its folder's
//! count, and the number of folders that run at the same time. A download that
//! does not fit is passed over, so a full folder never keeps the others from
//! downloading.
//!
//! This module does no I/O. All state sits behind one mutex, and every
//! change of it ends by handing out the free slots and waking the downloads
//! that got one.

use crate::app::config::Config;
use crate::app::settings::folder_limit;
use chrono::{DateTime, Utc};
use std::collections::HashMap;
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use tokio::sync::oneshot;
use uuid::Uuid;

/// How many downloads may run at the same time.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Limits {
    /// Across all folders.
    pub total: usize,
    /// In one folder that has no entry in `folders`.
    pub per_folder: usize,
    /// In one folder, by folder id.
    pub folders: HashMap<String, usize>,
    /// Folders that may have running downloads at the same time; `None` for no
    /// limit.
    pub max_folders: Option<usize>,
}

impl Default for Limits {
    fn default() -> Self {
        Self {
            total: 3,
            per_folder: 3,
            folders: HashMap::new(),
            max_folders: None,
        }
    }
}

impl Limits {
    /// Reads the limits of `config`.
    pub fn from_config(config: &Config) -> Self {
        let download = &config.download;
        Self {
            total: download.max_concurrent as usize,
            per_folder: folder_limit(download, None) as usize,
            folders: config
                .folders
                .iter()
                .map(|(id, folder)| (id.clone(), folder_limit(download, Some(folder)) as usize))
                .collect(),
            max_folders: download.parallel_folder_count.map(|count| count as usize),
        }
    }

    /// A limit of 0 would keep every download waiting for ever, so it counts
    /// as 1.
    fn at_least_one(mut self) -> Self {
        self.total = self.total.max(1);
        self.per_folder = self.per_folder.max(1);
        for limit in self.folders.values_mut() {
            *limit = (*limit).max(1);
        }
        self.max_folders = self.max_folders.map(|max| max.max(1));
        self
    }

    fn folder(&self, folder_id: &str) -> usize {
        self.folders
            .get(folder_id)
            .copied()
            .unwrap_or(self.per_folder)
    }
}

struct Waiter {
    /// Names this entry for its [`Slot`]; never reused.
    seq: u64,
    id: Uuid,
    folder: String,
    /// The place of this entry in the line. The place stays when the folder's
    /// downloads are reordered; only which download stands there changes.
    added: DateTime<Utc>,
    wake: oneshot::Sender<()>,
}

struct Line {
    limits: Limits,
    running: usize,
    /// Running downloads by folder; a folder without any has no entry.
    running_in: HashMap<String, usize>,
    /// In the order the slots are handed out.
    waiting: Vec<Waiter>,
    next_seq: u64,
}

impl Line {
    fn fits(&self, folder: &str) -> bool {
        let in_folder = self.running_in.get(folder).copied().unwrap_or(0);
        // Compared, never subtracted: lowering a limit leaves more running than
        // the new limit allows, and nothing is stopped for that.
        in_folder < self.limits.folder(folder)
            && (in_folder > 0
                || self
                    .limits
                    .max_folders
                    .is_none_or(|max| self.running_in.len() < max))
    }

    /// Gives a slot to every waiting download that fits, earliest first. One
    /// pass is enough: a grant only makes the limits tighter for the entries
    /// after it.
    fn dispatch(&mut self) {
        let mut i = 0;
        while i < self.waiting.len() {
            if self.running >= self.limits.total {
                break;
            }
            if !self.fits(&self.waiting[i].folder) {
                i += 1;
                continue;
            }
            let waiter = self.waiting.remove(i);
            self.running += 1;
            *self.running_in.entry(waiter.folder).or_insert(0) += 1;
            // The receiver is dropped only after the `Drop` of its `Slot` has
            // taken the entry out of the line, so a woken entry always has one.
            let _ = waiter.wake.send(());
        }
    }

    /// Puts the waiting downloads of `folder` in the order of `order`, in the
    /// places the folder has in the line. Downloads missing from `order` go
    /// last.
    fn arrange(&mut self, folder: &str, order: &[Uuid]) {
        let places: Vec<usize> = (0..self.waiting.len())
            .filter(|&i| self.waiting[i].folder == folder)
            .collect();
        if places.len() < 2 {
            return;
        }
        let rank: HashMap<Uuid, usize> = order.iter().enumerate().map(|(i, id)| (*id, i)).collect();
        let stamps: Vec<DateTime<Utc>> = places.iter().map(|&i| self.waiting[i].added).collect();
        // Highest index first, so the indexes still to take stay valid.
        let mut taken: Vec<Waiter> = places
            .iter()
            .rev()
            .map(|&i| self.waiting.remove(i))
            .collect();
        taken.reverse();
        taken.sort_by_key(|waiter| rank.get(&waiter.id).copied().unwrap_or(usize::MAX));
        for ((&place, added), mut waiter) in places.iter().zip(stamps).zip(taken) {
            waiter.added = added;
            self.waiting.insert(place, waiter);
        }
    }
}

fn lock(line: &Mutex<Line>) -> MutexGuard<'_, Line> {
    // A panic elsewhere must not stop slots from being released by `Drop`.
    line.lock().unwrap_or_else(PoisonError::into_inner)
}

/// The shared line. Clones refer to the same line.
#[derive(Clone)]
pub struct Slots {
    line: Arc<Mutex<Line>>,
}

impl Slots {
    pub fn new(limits: Limits) -> Self {
        Self {
            line: Arc::new(Mutex::new(Line {
                limits: limits.at_least_one(),
                running: 0,
                running_in: HashMap::new(),
                waiting: Vec::new(),
                next_seq: 0,
            })),
        }
    }

    pub fn limits(&self) -> Limits {
        lock(&self.line).limits.clone()
    }

    /// Replaces the limits. A raised limit hands out slots at once; a lowered
    /// one stops nothing, it only keeps waiting downloads waiting until fewer
    /// run than it allows.
    pub fn set_limits(&self, limits: Limits) {
        let mut line = lock(&self.line);
        line.limits = limits.at_least_one();
        line.dispatch();
    }

    /// Puts download `id` of `folder` in the line, after the downloads that
    /// were added before `added`, and hands out slots. `folder_order` is the
    /// order of the folder's queue: among the folder's waiting downloads, that
    /// order decides who goes first. The caller keeps the returned [`Slot`] for
    /// as long as the download runs or waits.
    pub fn enqueue(
        &self,
        folder: &str,
        id: Uuid,
        added: DateTime<Utc>,
        folder_order: &[Uuid],
    ) -> Slot {
        let (wake, woken) = oneshot::channel();
        let mut line = lock(&self.line);
        let seq = line.next_seq;
        line.next_seq += 1;
        let at = line.waiting.partition_point(|waiter| waiter.added <= added);
        line.waiting.insert(
            at,
            Waiter {
                seq,
                id,
                folder: folder.to_string(),
                added,
                wake,
            },
        );
        line.arrange(folder, folder_order);
        line.dispatch();
        drop(line);
        Slot {
            line: self.line.clone(),
            seq,
            folder: folder.to_string(),
            woken: Some(woken),
        }
    }

    /// Puts the waiting downloads of `folder` in the order of `folder_order`,
    /// in the places the folder already has in the line.
    pub fn reorder_folder(&self, folder: &str, folder_order: &[Uuid]) {
        lock(&self.line).arrange(folder, folder_order);
    }
}

/// A place in the line, then a running slot. Dropping it leaves the line, or
/// gives the slot back and hands it to the next download that fits. Pause and
/// remove abort the download's task, which drops this; so it must stay inside
/// that task.
pub struct Slot {
    line: Arc<Mutex<Line>>,
    seq: u64,
    folder: String,
    woken: Option<oneshot::Receiver<()>>,
}

impl Slot {
    /// Whether the download still waits for its slot.
    pub fn waits(&self) -> bool {
        lock(&self.line)
            .waiting
            .iter()
            .any(|waiter| waiter.seq == self.seq)
    }

    /// Returns once the download has its slot.
    pub async fn granted(&mut self) {
        if let Some(woken) = self.woken.take() {
            // The sender is dropped only with the entry, which leaves the line
            // only in `Drop`; so an error cannot happen while this is alive.
            let _ = woken.await;
        }
    }
}

impl Drop for Slot {
    fn drop(&mut self) {
        let mut line = lock(&self.line);
        if let Some(at) = line
            .waiting
            .iter()
            .position(|waiter| waiter.seq == self.seq)
        {
            line.waiting.remove(at);
            return;
        }
        line.running = line.running.saturating_sub(1);
        if let Some(count) = line.running_in.get_mut(&self.folder) {
            *count -= 1;
            if *count == 0 {
                line.running_in.remove(&self.folder);
            }
        }
        line.dispatch();
    }
}

/// The order in which `downloads`, given as `(folder id, id, added)` with each
/// folder's downloads in its queue order, would stand in the line: by `added`
/// across folders, and within a folder by its queue order. A batch start
/// enqueues in this order, so that the first folder in the list does not take
/// every free slot.
pub fn line_order(downloads: &[(String, Uuid, DateTime<Utc>)]) -> Vec<Uuid> {
    let mut places: Vec<usize> = (0..downloads.len()).collect();
    // Stable: downloads added at the same moment keep the order they came in.
    places.sort_by_key(|&i| downloads[i].2);
    let mut queued: HashMap<&str, std::collections::VecDeque<Uuid>> = HashMap::new();
    for (folder, id, _) in downloads {
        queued.entry(folder).or_default().push_back(*id);
    }
    places
        .into_iter()
        .filter_map(|i| queued.get_mut(downloads[i].0.as_str())?.pop_front())
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use chrono::Duration;

    /// A line with a clock, as the manager uses it: every download is added one
    /// second after the one before, and the queue of each folder is passed along.
    struct Fixture {
        slots: Slots,
        start: DateTime<Utc>,
        added: i64,
        queues: HashMap<String, Vec<Uuid>>,
    }

    impl Fixture {
        fn new(limits: Limits) -> Self {
            Self {
                slots: Slots::new(limits),
                start: Utc::now(),
                added: 0,
                queues: HashMap::new(),
            }
        }

        /// Adds a download at the end of its folder's queue.
        fn add(&mut self, folder: &str) -> (Uuid, Slot) {
            self.add_at(folder, usize::MAX)
        }

        /// Adds a download at `place` in its folder's queue.
        fn add_at(&mut self, folder: &str, place: usize) -> (Uuid, Slot) {
            let id = Uuid::new_v4();
            self.added += 1;
            let at = self.start + Duration::seconds(self.added);
            let queue = self.queues.entry(folder.to_string()).or_default();
            queue.insert(place.min(queue.len()), id);
            (id, self.slots.enqueue(folder, id, at, queue))
        }
    }

    fn limits(total: usize, per_folder: usize, max_folders: Option<usize>) -> Limits {
        Limits {
            total,
            per_folder,
            max_folders,
            ..Limits::default()
        }
    }

    fn running(slots: &[&Slot]) -> Vec<bool> {
        slots.iter().map(|slot| !slot.waits()).collect()
    }

    /// Folder A allows 1, folder B allows 2, 3 in all; items arrive as
    /// A A B A B B. One A and the first two B run, and the rest start as
    /// slots come free, in the order they were added.
    #[test]
    fn full_folder_does_not_hold_back_the_others() {
        let mut limits = limits(3, 3, None);
        limits.folders.insert("a".into(), 1);
        limits.folders.insert("b".into(), 2);
        let mut line = Fixture::new(limits);
        let (_, a1) = line.add("a");
        let (_, a2) = line.add("a");
        let (_, b1) = line.add("b");
        let (_, a3) = line.add("a");
        let (_, b2) = line.add("b");
        let (_, b3) = line.add("b");

        assert_eq!(
            running(&[&a1, &a2, &b1, &a3, &b2, &b3]),
            [true, false, true, false, true, false]
        );

        drop(a1);
        assert_eq!(running(&[&a2, &a3, &b3]), [true, false, false]);
        drop(b1);
        // A is full again, so B takes the free slot although A3 is earlier.
        assert_eq!(running(&[&a2, &a3, &b3]), [true, false, true]);
    }

    #[test]
    fn folder_count_limit_makes_other_folders_wait_without_refusing() {
        let mut line = Fixture::new(limits(4, 2, Some(1)));
        let (_, a1) = line.add("a");
        let (_, b1) = line.add("b");
        let (_, a2) = line.add("a");

        // B waits for A to end although a slot is free; A2 goes ahead of it.
        assert_eq!(running(&[&a1, &b1, &a2]), [true, false, true]);
        drop(a1);
        assert_eq!(running(&[&b1, &a2]), [false, true]);
        drop(a2);
        assert_eq!(running(&[&b1]), [true]);
    }

    #[test]
    fn reorder_changes_who_goes_first_in_the_places_of_the_folder() {
        let mut line = Fixture::new(limits(1, 1, None));
        let (_, running_a) = line.add("a");
        let (b1, slot_b1) = line.add("b");
        let (_, slot_a) = line.add("a");
        let (b2, slot_b2) = line.add("b");

        // B2 moves ahead of B1; A keeps its place between them.
        line.slots.reorder_folder("b", &[b2, b1]);
        drop(running_a);
        assert_eq!(
            running(&[&slot_b2, &slot_a, &slot_b1]),
            [true, false, false]
        );
        drop(slot_b2);
        assert_eq!(running(&[&slot_a, &slot_b1]), [true, false]);
    }

    #[test]
    fn enqueue_follows_the_queue_order_of_its_folder() {
        let mut line = Fixture::new(limits(1, 1, None));
        let (_, busy) = line.add("a");
        let (_, waiting_first) = line.add("b");
        // The second download stands before the first in its folder's queue.
        let (_, waiting_second) = line.add_at("b", 0);
        drop(busy);
        assert_eq!(running(&[&waiting_first, &waiting_second]), [false, true]);
    }

    #[test]
    fn limits_apply_live() {
        let mut line = Fixture::new(limits(3, 3, None));
        let (_, a1) = line.add("a");
        let (_, a2) = line.add("a");
        let (_, a3) = line.add("a");
        let (_, a4) = line.add("a");
        assert_eq!(running(&[&a1, &a2, &a3, &a4]), [true, true, true, false]);

        // Lowering stops nothing and lets nothing in until fewer run.
        line.slots.set_limits(limits(1, 1, None));
        assert_eq!(running(&[&a1, &a2, &a3, &a4]), [true, true, true, false]);
        drop(a1);
        drop(a2);
        assert_eq!(running(&[&a3, &a4]), [true, false]);
        drop(a3);
        assert_eq!(running(&[&a4]), [true]);

        let (_, a5) = line.add("a");
        let (_, a6) = line.add("a");
        assert_eq!(running(&[&a5, &a6]), [false, false]);
        line.slots.set_limits(limits(3, 3, None));
        assert_eq!(running(&[&a5, &a6]), [true, true]);
    }

    /// A limit of 0 counts as 1, so that nothing waits for ever.
    #[test]
    fn zero_limits_count_as_one() {
        let zero = |limits: Limits| Limits {
            total: 0,
            per_folder: 0,
            max_folders: Some(0),
            ..limits
        };
        let mut folders = Limits::default();
        folders.folders.insert("a".into(), 0);
        let mut line = Fixture::new(zero(folders.clone()));
        let (_, a1) = line.add("a");
        let (_, a2) = line.add("a");
        assert_eq!(running(&[&a1, &a2]), [true, false]);
        drop(a1);
        assert_eq!(running(&[&a2]), [true]);

        // The same when a limit is lowered to 0 later.
        line.slots.set_limits(zero(folders));
        let (_, a3) = line.add("a");
        let (_, a4) = line.add("a");
        drop(a2);
        assert_eq!(running(&[&a3, &a4]), [true, false]);
    }

    #[tokio::test]
    async fn dropped_entries_leave_no_slot_behind() {
        let mut line = Fixture::new(limits(1, 1, None));
        let (_, first) = line.add("a");
        let (_, second) = line.add("a");
        let (_, mut third) = line.add("a");

        // A waiting entry leaves the line without taking a slot.
        drop(second);
        // A granted slot that nobody has awaited yet is given back too.
        drop(first);
        third.granted().await;
        assert!(!third.waits());

        drop(third);
        let (_, mut fourth) = line.add("a");
        fourth.granted().await;
        assert!(!fourth.waits());
    }

    #[test]
    fn line_order_follows_added_across_folders_and_queue_order_within_one() {
        let at = |seconds| Utc::now() + Duration::seconds(seconds);
        let (a1, a2, b1, b2) = (
            Uuid::new_v4(),
            Uuid::new_v4(),
            Uuid::new_v4(),
            Uuid::new_v4(),
        );
        let t = at(0);
        // Folder A's queue holds A2 before A1, although A1 was added first.
        let downloads = vec![
            ("a".to_string(), a2, t + Duration::seconds(3)),
            ("a".to_string(), a1, t + Duration::seconds(1)),
            ("b".to_string(), b1, t + Duration::seconds(2)),
            ("b".to_string(), b2, t + Duration::seconds(4)),
        ];
        assert_eq!(line_order(&downloads), [a2, b1, a1, b2]);
    }
}
