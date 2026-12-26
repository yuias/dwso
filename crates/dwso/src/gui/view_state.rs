//! What the window remembers between runs, in `gui-state.json` of the config
//! directory: its size, whether it was maximised, the sizes of the panes and
//! columns, and which of the lower panes are shown. The position is not
//! stored, so the window cannot open on a monitor that is gone. Sizes are
//! points, so a file written at another scale factor still fits.
//!
//! A reader never fails: a file that is missing or cannot be read gives the
//! defaults, and a value that is out of range is moved into it. A writer that
//! fails only logs.

use crate::gui::style::tokens::{PAGE_HEIGHT, PAGE_WIDTH, WINDOW_MIN_HEIGHT, WINDOW_MIN_WIDTH};
use crate::gui::view::layout::{Panes, within};
use crate::gui::view::list::{COLUMN_MIN_WIDTH, Columns, NAME_MIN_WIDTH};
use crate::util::atomic_write::write_atomic;
use anyhow::{Context, Result};
use serde::{Deserialize, Serialize};
use std::path::Path;

/// The name of the file in the config directory.
pub const FILE_NAME: &str = "gui-state.json";

/// The largest window, pane or column that a file may ask for. No monitor
/// gets near it, and it keeps a typo such as an extra digit from making the
/// window unusable.
const MAX_EXTENT: f32 = 16_384.0;

/// How much of the monitor a window may take in each direction, so that its
/// title bar, its border and the task bar stay within reach.
const MONITOR_SHARE: f32 = 0.9;

/// The saved state. A key that is missing gets its default and an unknown key
/// is ignored, so older and newer versions can read each other's files.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct SavedState {
    /// The size of the window when it is not maximised, in points.
    pub width: f32,
    pub height: f32,
    pub maximised: bool,
    /// `None` is the width that the density gives, as for the others below.
    pub tree_width: Option<f32>,
    pub lower_height: Option<f32>,
    pub details_share: f32,
    pub details: bool,
    pub log: bool,
    pub name_column: Option<f32>,
    /// Size, Downloaded, Progress, Elapsed, Remaining, Speed and Retries. A
    /// number is a width that was dragged, which is also what an earlier version
    /// wrote for every column; `null` is the width of the density.
    pub columns: [Option<f32>; 7],
}

impl Default for SavedState {
    fn default() -> Self {
        let panes = Panes::default();
        let columns = Columns::default();
        Self {
            width: PAGE_WIDTH,
            height: PAGE_HEIGHT,
            maximised: false,
            tree_width: panes.tree_width,
            lower_height: panes.lower_height,
            details_share: panes.details_share,
            details: panes.details,
            log: panes.log,
            name_column: columns.name,
            columns: columns.widths,
        }
    }
}

impl SavedState {
    /// The state of a window that is closing.
    pub fn of(size: (f32, f32), maximised: bool, panes: &Panes, columns: &Columns) -> Self {
        Self {
            width: size.0,
            height: size.1,
            maximised,
            tree_width: panes.tree_width,
            lower_height: panes.lower_height,
            details_share: panes.details_share,
            details: panes.details,
            log: panes.log,
            name_column: columns.name,
            columns: columns.widths,
        }
        .clamped()
    }

    /// Every value moved into the range that the window can show. A value
    /// that is no number gets its default.
    pub fn clamped(mut self) -> Self {
        let defaults = Self::default();
        self.width = within(self.width, WINDOW_MIN_WIDTH, MAX_EXTENT, defaults.width);
        self.height = within(self.height, WINDOW_MIN_HEIGHT, MAX_EXTENT, defaults.height);
        let panes = Panes {
            tree_width: self.tree_width,
            lower_height: self.lower_height,
            details_share: self.details_share,
            details: self.details,
            log: self.log,
        }
        .clamped(MAX_EXTENT);
        self.tree_width = panes.tree_width;
        self.lower_height = panes.lower_height;
        self.details_share = panes.details_share;
        self.name_column = self
            .name_column
            .map(|width| within(width, NAME_MIN_WIDTH, MAX_EXTENT, NAME_MIN_WIDTH));
        for width in self.columns.iter_mut().flatten() {
            *width = within(*width, COLUMN_MIN_WIDTH, MAX_EXTENT, COLUMN_MIN_WIDTH);
        }
        self
    }

    pub fn panes(&self) -> Panes {
        Panes {
            tree_width: self.tree_width,
            lower_height: self.lower_height,
            details_share: self.details_share,
            details: self.details,
            log: self.log,
        }
    }

    pub fn columns(&self) -> Columns {
        Columns {
            name: self.name_column,
            widths: self.columns,
        }
    }
}

/// The size to open the window with: `size`, or less where the monitor is
/// smaller, but never below the smallest window. `monitor` is the size of the
/// monitor in points, if it is known.
pub fn fit_to_monitor(size: (f32, f32), monitor: Option<(f32, f32)>) -> (f32, f32) {
    let fit = |size: f32, room: Option<f32>, min: f32| {
        room.map_or(size, |room| size.min(room * MONITOR_SHARE))
            .max(min)
    };
    (
        fit(size.0, monitor.map(|m| m.0), WINDOW_MIN_WIDTH),
        fit(size.1, monitor.map(|m| m.1), WINDOW_MIN_HEIGHT),
    )
}

/// Reads the file. A file that is missing gives the defaults silently; one
/// that cannot be read or parsed gives them and a line in the log.
pub fn load(path: &Path) -> SavedState {
    let text = match std::fs::read_to_string(path) {
        Ok(text) => text,
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
            return SavedState::default();
        }
        Err(error) => {
            tracing::warn!("cannot read {FILE_NAME}, so the defaults are used: {error}");
            return SavedState::default();
        }
    };
    match serde_json::from_str::<SavedState>(&text) {
        Ok(state) => state.clamped(),
        Err(error) => {
            tracing::warn!("cannot parse {FILE_NAME}, so the defaults are used: {error}");
            SavedState::default()
        }
    }
}

pub fn save(path: &Path, state: &SavedState) -> Result<()> {
    let text = serde_json::to_string_pretty(state).context("write the window state")?;
    write_atomic(path, text.as_bytes())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn file(dir: &tempfile::TempDir) -> std::path::PathBuf {
        dir.path().join(FILE_NAME)
    }

    #[test]
    fn what_is_written_is_read_back() {
        let dir = tempfile::tempdir().unwrap();
        let state = SavedState {
            width: 900.0,
            height: 610.5,
            maximised: true,
            tree_width: Some(240.0),
            lower_height: Some(180.0),
            details_share: 0.25,
            details: false,
            log: true,
            name_column: Some(300.0),
            columns: [
                Some(80.0),
                Some(90.0),
                None,
                Some(70.0),
                Some(75.0),
                Some(85.0),
                Some(60.0),
            ],
        };

        save(&file(&dir), &state).unwrap();

        assert_eq!(load(&file(&dir)), state);
    }

    #[test]
    fn a_missing_file_and_a_broken_one_give_the_defaults() {
        let dir = tempfile::tempdir().unwrap();
        assert_eq!(load(&file(&dir)), SavedState::default());

        for broken in ["", "{not json", "42", r#"{"width": "wide"}"#] {
            std::fs::write(file(&dir), broken).unwrap();
            assert_eq!(load(&file(&dir)), SavedState::default(), "{broken}");
        }
    }

    #[test]
    fn missing_keys_get_defaults_and_unknown_keys_are_ignored() {
        let dir = tempfile::tempdir().unwrap();
        std::fs::write(file(&dir), r#"{"width": 800, "from_a_later_version": [1]}"#).unwrap();

        let state = load(&file(&dir));

        assert_eq!(state.width, 800.0);
        assert_eq!(state.height, SavedState::default().height);
        assert_eq!(state.panes(), Panes::default());
    }

    #[test]
    fn the_numbers_of_an_earlier_file_stay_and_the_defaults_follow_the_density() {
        let dir = tempfile::tempdir().unwrap();
        // An earlier version wrote a number for the tree and every column.
        std::fs::write(
            file(&dir),
            r#"{"tree_width": 200, "columns": [80, 80, 120, 72, 72, 80, 56]}"#,
        )
        .unwrap();

        let state = load(&file(&dir));

        assert_eq!(state.tree_width, Some(200.0));
        assert_eq!(
            state.columns,
            [80.0, 80.0, 120.0, 72.0, 72.0, 80.0, 56.0].map(Some)
        );

        // What was never dragged is written as `null`, so it follows the density.
        let defaults = SavedState::default();
        assert_eq!(defaults.tree_width, None);
        assert_eq!(defaults.columns, [None; 7]);
        let text = serde_json::to_string(&defaults).unwrap();
        assert!(text.contains(r#""columns":[null,null,null,null,null,null,null]"#));
    }

    #[test]
    fn sizes_outside_what_the_window_can_show_are_clamped() {
        let dir = tempfile::tempdir().unwrap();
        std::fs::write(
            file(&dir),
            r#"{"width": 90000, "height": -5, "tree_width": 90000, "lower_height": -5,
                "details_share": 7, "name_column": -5, "columns": [90000, -5, 1, 2, 3, 4, 5]}"#,
        )
        .unwrap();

        let state = load(&file(&dir));

        assert_eq!(state.width, MAX_EXTENT);
        assert_eq!(state.height, WINDOW_MIN_HEIGHT);
        assert_eq!(state.tree_width, Some(MAX_EXTENT));
        assert_eq!(state.lower_height, Some(0.0));
        assert_eq!(state.details_share, 1.0);
        assert_eq!(state.name_column, Some(NAME_MIN_WIDTH));
        assert_eq!(state.columns[0], Some(MAX_EXTENT));
        assert_eq!(state.columns[1], Some(COLUMN_MIN_WIDTH));
    }

    #[test]
    fn a_window_larger_than_the_monitor_opens_smaller_and_never_below_the_minimum() {
        let large = (3000.0, 2000.0);
        assert_eq!(fit_to_monitor(large, None), large);
        assert_eq!(
            fit_to_monitor(large, Some((1920.0, 1080.0))),
            (1920.0 * MONITOR_SHARE, 1080.0 * MONITOR_SHARE)
        );
        // A saved size that fits is left alone.
        let page = (PAGE_WIDTH, PAGE_HEIGHT);
        assert_eq!(fit_to_monitor(page, Some((1920.0, 1080.0))), page);
        // A tiny monitor does not make the window smaller than it can be.
        assert_eq!(
            fit_to_monitor(large, Some((400.0, 300.0))),
            (WINDOW_MIN_WIDTH, WINDOW_MIN_HEIGHT)
        );
    }
}
