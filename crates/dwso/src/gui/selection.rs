//! Which rows of the shown list are selected, and which one has the focus.
//! Pure: every operation gets the rows of the list, so the keyboard and the
//! menus use the same rules as a click.
//!
//! The focus is the row that the details and the log follow, and the one that
//! a start or pause is sent for; it can be a row that is not selected, for
//! example after the selection was cleared. The anchor is where a range that
//! is extended with Shift begins.

use crate::ui::queue_view::QueueView;
use crate::ui::snapshot::Row;
use std::collections::BTreeSet;
use uuid::Uuid;

/// Where a key moves the focus to.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Step {
    /// Up (negative) or down by rows; a page is as many rows as the list shows.
    Rows(isize),
    First,
    Last,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Selection {
    view: QueueView,
    selected: BTreeSet<Uuid>,
    focus: Option<Uuid>,
    /// Where the focus was in the list, so that when its row goes the focus
    /// can stay at the same place.
    focus_index: usize,
    anchor: Option<Uuid>,
    /// The focus that `take_focus_change` last gave out.
    reported: Option<Uuid>,
}

impl Selection {
    pub fn new(view: QueueView) -> Self {
        Self {
            view,
            selected: BTreeSet::new(),
            focus: None,
            focus_index: 0,
            anchor: None,
            reported: None,
        }
    }

    /// The view that the selection belongs to.
    pub fn view(&self) -> &QueueView {
        &self.view
    }

    /// A selection belongs to one list: another view starts empty.
    pub fn set_view(&mut self, view: QueueView) {
        if self.view != view {
            *self = Self {
                reported: self.reported,
                ..Self::new(view)
            };
        }
    }

    pub fn contains(&self, id: Uuid) -> bool {
        self.selected.contains(&id)
    }

    pub fn len(&self) -> usize {
        self.selected.len()
    }

    pub fn is_empty(&self) -> bool {
        self.selected.is_empty()
    }

    pub fn focus(&self) -> Option<Uuid> {
        self.focus
    }

    /// The selected rows in queue order, which is the order that a command
    /// acts in; the set itself has none.
    pub fn targets(&self, rows: &[Row]) -> Vec<Uuid> {
        rows.iter()
            .map(|row| row.id)
            .filter(|id| self.selected.contains(id))
            .collect()
    }

    /// The focus, if it changed since the last call. `Some(None)` is a focus
    /// that went away. The window sends `Intent::Focus` for it.
    pub fn take_focus_change(&mut self) -> Option<Option<Uuid>> {
        (self.focus != self.reported).then(|| {
            self.reported = self.focus;
            self.focus
        })
    }

    fn index_of(rows: &[Row], id: Uuid) -> Option<usize> {
        rows.iter().position(|row| row.id == id)
    }

    fn focus_on(&mut self, rows: &[Row], index: usize) {
        self.focus = Some(rows[index].id);
        self.focus_index = index;
    }

    /// Plain click: this row alone.
    pub fn click(&mut self, rows: &[Row], id: Uuid) {
        let Some(index) = Self::index_of(rows, id) else {
            return;
        };
        self.selected.clear();
        self.selected.insert(id);
        self.anchor = Some(id);
        self.focus_on(rows, index);
    }

    /// Ctrl+click: this row is added to the selection or taken from it.
    pub fn toggle(&mut self, rows: &[Row], id: Uuid) {
        let Some(index) = Self::index_of(rows, id) else {
            return;
        };
        if !self.selected.remove(&id) {
            self.selected.insert(id);
        }
        self.anchor = Some(id);
        self.focus_on(rows, index);
    }

    /// Shift+click: the rows from the anchor to this one, and no others.
    pub fn extend_to(&mut self, rows: &[Row], id: Uuid) {
        let Some(index) = Self::index_of(rows, id) else {
            return;
        };
        let from = self
            .anchor
            .and_then(|anchor| Self::index_of(rows, anchor))
            .or_else(|| self.focus.and_then(|focus| Self::index_of(rows, focus)))
            .unwrap_or(index);
        self.anchor.get_or_insert(rows[from].id);
        self.selected = rows[from.min(index)..=from.max(index)]
            .iter()
            .map(|row| row.id)
            .collect();
        self.focus_on(rows, index);
    }

    /// Right click: a row that is selected keeps the selection, so that a
    /// menu can act on all of it; another row is selected alone.
    pub fn right_click(&mut self, rows: &[Row], id: Uuid) {
        if self.selected.contains(&id) {
            if let Some(index) = Self::index_of(rows, id) {
                self.focus_on(rows, index);
            }
        } else {
            self.click(rows, id);
        }
    }

    pub fn select_all(&mut self, rows: &[Row]) {
        let Some(first) = rows.first() else {
            return;
        };
        self.selected = rows.iter().map(|row| row.id).collect();
        if self.focus.and_then(|id| Self::index_of(rows, id)).is_none() {
            self.focus_on(rows, 0);
        }
        self.anchor.get_or_insert(first.id);
    }

    /// Clears the selection and leaves the focus where it is.
    pub fn clear(&mut self) {
        self.selected.clear();
    }

    /// Moves the focus. Without `extend` the row is selected alone; with it
    /// the selection becomes the range from the anchor to the row.
    pub fn step(&mut self, rows: &[Row], to: Step, extend: bool) {
        let Some(last) = rows.len().checked_sub(1) else {
            return;
        };
        let current = self.focus.and_then(|id| Self::index_of(rows, id));
        let target = match (to, current) {
            (Step::First, _) => 0,
            (Step::Last, _) => last,
            // With no focus a step down starts at the top and a step up at the end.
            (Step::Rows(n), None) => {
                if n >= 0 {
                    0
                } else {
                    last
                }
            }
            (Step::Rows(n), Some(index)) => index.saturating_add_signed(n).min(last),
        };
        if extend {
            self.extend_to(rows, rows[target].id);
        } else {
            self.click(rows, rows[target].id);
        }
    }

    /// Takes in a new list: rows that are gone leave the selection. A focus
    /// whose row is gone moves to the row that took its place, or the last
    /// one, and nothing when the list is empty.
    pub fn reconcile(&mut self, rows: &[Row]) {
        if !self.selected.is_empty() {
            let present: BTreeSet<Uuid> = rows.iter().map(|row| row.id).collect();
            self.selected.retain(|id| present.contains(id));
        }
        let Some(last) = rows.len().checked_sub(1) else {
            self.focus = None;
            self.anchor = None;
            self.focus_index = 0;
            return;
        };
        match self.focus {
            None => {}
            Some(id) => match Self::index_of(rows, id) {
                Some(index) => self.focus_index = index,
                None => self.focus_on(rows, self.focus_index.min(last)),
            },
        }
        if let Some(anchor) = self.anchor
            && Self::index_of(rows, anchor).is_none()
        {
            self.anchor = self.focus;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::download::task::DownloadStatus;

    fn rows(n: usize) -> Vec<Row> {
        (0..n)
            .map(|i| Row {
                id: Uuid::from_u128(i as u128 + 1),
                url: String::new(),
                name: format!("file{i}"),
                status: DownloadStatus::Pending,
                waiting: false,
                in_flight: false,
                size: None,
                downloaded: 0,
                speed: None,
                remaining: None,
                elapsed: None,
                retries: 0,
            })
            .collect()
    }

    fn id(rows: &[Row], index: usize) -> Uuid {
        rows[index].id
    }

    fn selection() -> Selection {
        Selection::new(QueueView::Folder("k".into()))
    }

    fn selected_names(selection: &Selection, rows: &[Row]) -> Vec<String> {
        selection
            .targets(rows)
            .iter()
            .map(|id| rows.iter().find(|r| r.id == *id).unwrap().name.clone())
            .collect()
    }

    #[test]
    fn a_click_selects_one_row_and_takes_the_focus() {
        let rows = rows(4);
        let mut s = selection();
        s.click(&rows, id(&rows, 1));
        s.click(&rows, id(&rows, 2));
        assert_eq!(selected_names(&s, &rows), ["file2"]);
        assert_eq!(s.focus(), Some(id(&rows, 2)));
        // A row that is not in the list is ignored.
        s.click(&rows, Uuid::from_u128(99));
        assert_eq!(selected_names(&s, &rows), ["file2"]);
    }

    #[test]
    fn ctrl_click_toggles_and_shift_click_takes_the_range_from_the_anchor() {
        let rows = rows(6);
        let mut s = selection();
        s.click(&rows, id(&rows, 1));
        s.toggle(&rows, id(&rows, 3));
        assert_eq!(selected_names(&s, &rows), ["file1", "file3"]);
        s.toggle(&rows, id(&rows, 1));
        assert_eq!(selected_names(&s, &rows), ["file3"]);
        assert_eq!(s.focus(), Some(id(&rows, 1)));

        // The anchor is the row of the last click or Ctrl+click.
        s.click(&rows, id(&rows, 4));
        s.extend_to(&rows, id(&rows, 2));
        assert_eq!(selected_names(&s, &rows), ["file2", "file3", "file4"]);
        // Another Shift+click moves the end of the range, not its start.
        s.extend_to(&rows, id(&rows, 5));
        assert_eq!(selected_names(&s, &rows), ["file4", "file5"]);
        assert_eq!(s.focus(), Some(id(&rows, 5)));
    }

    #[test]
    fn shift_click_without_an_anchor_starts_at_the_focus() {
        let rows = rows(4);
        let mut s = selection();
        s.extend_to(&rows, id(&rows, 2));
        assert_eq!(selected_names(&s, &rows), ["file2"]);
        s.extend_to(&rows, id(&rows, 0));
        assert_eq!(selected_names(&s, &rows), ["file0", "file1", "file2"]);
    }

    #[test]
    fn a_right_click_keeps_a_selection_that_it_hits_and_replaces_one_that_it_misses() {
        let rows = rows(4);
        let mut s = selection();
        s.click(&rows, id(&rows, 0));
        s.toggle(&rows, id(&rows, 1));
        s.right_click(&rows, id(&rows, 0));
        assert_eq!(selected_names(&s, &rows), ["file0", "file1"]);
        assert_eq!(s.focus(), Some(id(&rows, 0)));
        s.right_click(&rows, id(&rows, 3));
        assert_eq!(selected_names(&s, &rows), ["file3"]);
    }

    #[test]
    fn select_all_and_clear_keep_the_focus() {
        let rows = rows(3);
        let mut s = selection();
        s.select_all(&rows);
        assert_eq!(selected_names(&s, &rows), ["file0", "file1", "file2"]);
        assert_eq!(s.focus(), Some(id(&rows, 0)));
        s.click(&rows, id(&rows, 2));
        s.select_all(&rows);
        assert_eq!(s.focus(), Some(id(&rows, 2)));
        s.clear();
        assert!(s.is_empty());
        assert_eq!(s.focus(), Some(id(&rows, 2)));
        // An empty list has nothing to select.
        let mut none = selection();
        none.select_all(&[]);
        assert!(none.is_empty() && none.focus().is_none());
    }

    #[test]
    fn steps_move_by_rows_pages_and_to_the_ends() {
        let rows = rows(10);
        let mut s = selection();
        // No focus: down starts at the top, up at the end.
        s.step(&rows, Step::Rows(1), false);
        assert_eq!(s.focus(), Some(id(&rows, 0)));
        let mut up = selection();
        up.step(&rows, Step::Rows(-1), false);
        assert_eq!(up.focus(), Some(id(&rows, 9)));

        s.step(&rows, Step::Rows(4), false);
        assert_eq!(selected_names(&s, &rows), ["file4"]);
        // Past the ends it stops at the end.
        s.step(&rows, Step::Rows(100), false);
        assert_eq!(s.focus(), Some(id(&rows, 9)));
        s.step(&rows, Step::Rows(-100), false);
        assert_eq!(s.focus(), Some(id(&rows, 0)));
        s.step(&rows, Step::Last, false);
        assert_eq!(selected_names(&s, &rows), ["file9"]);
        s.step(&rows, Step::First, false);
        assert_eq!(selected_names(&s, &rows), ["file0"]);

        // With Shift the range grows from the anchor.
        s.step(&rows, Step::Rows(2), true);
        assert_eq!(selected_names(&s, &rows), ["file0", "file1", "file2"]);
        s.step(&rows, Step::Rows(-1), true);
        assert_eq!(selected_names(&s, &rows), ["file0", "file1"]);
        s.step(&[], Step::Last, false);
        assert_eq!(selected_names(&s, &rows), ["file0", "file1"]);
    }

    #[test]
    fn reconcile_drops_rows_that_are_gone_and_keeps_the_focus_at_its_place() {
        let all = rows(6);
        let mut s = selection();
        s.click(&all, id(&all, 2));
        s.toggle(&all, id(&all, 4));
        assert_eq!(s.take_focus_change(), Some(Some(id(&all, 4))));

        // The focused row leaves from the middle: the row that follows it is
        // focused, and the other selected row stays.
        let mut left = all.clone();
        left.remove(4);
        s.reconcile(&left);
        assert_eq!(selected_names(&s, &left), ["file2"]);
        assert_eq!(s.focus(), Some(id(&left, 4)));
        assert_eq!(s.take_focus_change(), Some(Some(id(&left, 4))));
        assert_eq!(s.take_focus_change(), None);

        // The focused row was the last one: the new last row takes the focus.
        let mut short = left.clone();
        short.truncate(4);
        s.reconcile(&short);
        assert_eq!(s.focus(), Some(id(&short, 3)));

        // A list that only grew changes nothing, and an empty one clears all.
        let mut grown = short.clone();
        grown.extend(rows(9).into_iter().skip(7));
        s.reconcile(&grown);
        assert_eq!(s.focus(), Some(id(&short, 3)));
        s.reconcile(&[]);
        assert!(s.is_empty());
        assert_eq!(s.focus(), None);
        assert_eq!(s.take_focus_change(), Some(None));
    }

    #[test]
    fn rows_that_come_and_go_before_the_focus_do_not_move_it() {
        let all = rows(5);
        let mut s = selection();
        s.click(&all, id(&all, 3));
        let mut fewer = all.clone();
        fewer.remove(0);
        s.reconcile(&fewer);
        assert_eq!(s.focus(), Some(id(&all, 3)));
        // Its place is now one row earlier, and it keeps that place if it goes.
        let mut gone = fewer.clone();
        gone.remove(2);
        s.reconcile(&gone);
        assert_eq!(s.focus(), Some(id(&gone, 2)));
    }

    #[test]
    fn another_view_starts_without_a_selection() {
        let rows = rows(3);
        let mut s = selection();
        s.click(&rows, id(&rows, 1));
        assert!(s.take_focus_change().is_some());
        s.set_view(QueueView::Folder("k".into()));
        assert_eq!(s.len(), 1);
        s.set_view(QueueView::History);
        assert!(s.is_empty() && s.focus().is_none());
        assert_eq!(s.view(), &QueueView::History);
        // The window has to be told that the focus went away.
        assert_eq!(s.take_focus_change(), Some(None));
    }
}
