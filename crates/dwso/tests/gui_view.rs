//! The view drawn without a window: egui_kittest runs the frame function, and
//! the off-screen renderer draws it to pixels.
#![cfg(windows)]

mod gui_fixture;
mod offscreen;

use dwso::app::config::Gui;
use dwso::download::task::{DownloadStatus, DownloadTask, LogLevel};
use dwso::gui::close::{CloseAction, CloseSource};
use dwso::gui::command::{self, UiCommand};
use dwso::gui::icons::Icon;
use dwso::gui::parts;
use dwso::gui::style::LookState;
use dwso::gui::style::tokens::{DARK, LOG_PADDING, SCROLLBAR_WIDTH, SPACE_1, SPACE_3, Sizes};
use dwso::gui::view::details::error_box;
use dwso::gui::view::layout::{Panes, Regions, regions};
use dwso::gui::view::list::{self, Columns};
use dwso::gui::view::{Output, ViewState, rows_of};
use dwso::ui::commands::CommandError;
use dwso::ui::intent::{Intent, Notice, UiEvent};
use dwso::ui::item_edit::ItemEditorState;
use dwso::ui::queue_view::QueueView;
use dwso::ui::session::AddSummary;
use dwso::ui::snapshot::Row;
use dwso::ui::url_source::{Captured, UrlInput};
use dwso::util::i18n::Translator;
use egui::{Id, Key, Modifiers, Pos2, Rect, Role, pos2, vec2};
use egui_kittest::Harness;
use egui_kittest::kittest::{NodeT, Queryable};
use gui_fixture::{
    GIB, MIB, PAGE, Screen, World, bytes, folder, harness, mock, mock_empty, painted_icons,
    painted_text, row, snapshot,
};
use offscreen::OffscreenRenderer;
use std::path::Path;
use std::sync::Arc;
use uuid::Uuid;

fn sizes(density: &str) -> Sizes {
    Sizes::new(&Gui {
        density: density.to_string(),
        ..Gui::default()
    })
}

/// The sizes of the mock, whose text is 12 px and not the default 13.
fn mock_sizes(density: &str) -> Sizes {
    Sizes::new(&Gui {
        density: density.to_string(),
        font_size: 12,
        ..Gui::default()
    })
}

fn rect(left: f32, top: f32, right: f32, bottom: f32) -> Rect {
    Rect::from_min_max(pos2(left, top), pos2(right, bottom))
}

fn window(width: f32, height: f32) -> Rect {
    Rect::from_min_size(Pos2::ZERO, vec2(width, height))
}

fn all(regions: &Regions) -> Vec<Rect> {
    [
        Some(regions.menu_bar),
        Some(regions.toolbar),
        Some(regions.tree),
        Some(regions.tree_splitter),
        Some(regions.summary),
        Some(regions.list),
        regions.lower_splitter,
        regions.lower,
        regions.details,
        regions.details_splitter,
        regions.log,
        Some(regions.status_bar),
    ]
    .into_iter()
    .flatten()
    .collect()
}

fn selected_folder(out: &[Output]) -> Vec<&str> {
    out.iter()
        .filter_map(|output| match output {
            Output::Intent(Intent::SelectFolder(id)) => Some(id.as_str()),
            _ => None,
        })
        .collect()
}

#[test]
fn the_regions_of_the_page_are_where_the_mock_puts_them() {
    // The numbers are those of `tokens.css` laid out by `window.css`, worked
    // out by hand: 40, 36 and 24 high bars, a tree of 200, a lower area of 200.
    let compact = regions(
        window(1120.0, 700.0),
        &Panes::default(),
        &mock_sizes("compact"),
    );
    assert_eq!(compact.menu_bar, rect(0.0, 0.0, 1120.0, 40.0));
    assert_eq!(compact.toolbar, rect(0.0, 40.0, 1120.0, 76.0));
    assert_eq!(compact.tree, rect(0.0, 76.0, 200.0, 676.0));
    assert_eq!(compact.tree_splitter, rect(200.0, 76.0, 201.0, 676.0));
    assert_eq!(compact.summary, rect(201.0, 76.0, 1120.0, 100.0));
    assert_eq!(compact.list, rect(201.0, 100.0, 1120.0, 475.0));
    assert_eq!(
        compact.lower_splitter,
        Some(rect(201.0, 475.0, 1120.0, 476.0))
    );
    assert_eq!(compact.lower, Some(rect(201.0, 476.0, 1120.0, 676.0)));
    // The two panes share 918 points: 459 each, with one for the line.
    assert_eq!(compact.details, Some(rect(201.0, 476.0, 660.0, 676.0)));
    assert_eq!(
        compact.details_splitter,
        Some(rect(660.0, 476.0, 661.0, 676.0))
    );
    assert_eq!(compact.log, Some(rect(661.0, 476.0, 1120.0, 676.0)));
    assert_eq!(compact.status_bar, rect(0.0, 676.0, 1120.0, 700.0));

    // Comfortable, the default: 40, 48 and 32 high bars, a summary of 36, a tree of
    // 216 and a lower area of 264.
    let comfortable = regions(
        window(1120.0, 700.0),
        &Panes::default(),
        &mock_sizes("comfortable"),
    );
    assert_eq!(comfortable.menu_bar, rect(0.0, 0.0, 1120.0, 40.0));
    assert_eq!(comfortable.toolbar, rect(0.0, 40.0, 1120.0, 88.0));
    assert_eq!(comfortable.tree, rect(0.0, 88.0, 216.0, 668.0));
    assert_eq!(comfortable.summary, rect(217.0, 88.0, 1120.0, 124.0));
    assert_eq!(comfortable.list, rect(217.0, 124.0, 1120.0, 403.0));
    assert_eq!(comfortable.lower, Some(rect(217.0, 404.0, 1120.0, 668.0)));
    assert_eq!(comfortable.status_bar, rect(0.0, 668.0, 1120.0, 700.0));
}

#[test]
fn the_four_values_of_lower_give_the_described_regions() {
    let sizes = mock_sizes("compact");
    let with = |details, log| {
        regions(
            window(1120.0, 700.0),
            &Panes {
                details,
                log,
                ..Panes::default()
            },
            &sizes,
        )
    };

    let shown = with(true, true);
    assert!(shown.details.is_some() && shown.log.is_some() && shown.details_splitter.is_some());

    // One pane takes the whole lower area.
    let details = with(true, false);
    assert_eq!(details.details, details.lower);
    assert!(details.log.is_none() && details.details_splitter.is_none());
    let log = with(false, true);
    assert_eq!(log.log, log.lower);
    assert!(log.details.is_none() && log.details_splitter.is_none());
    assert_eq!(details.list, shown.list);

    // Neither: the list takes the height down to the status bar.
    let hidden = with(false, false);
    assert!(hidden.lower.is_none() && hidden.lower_splitter.is_none());
    assert_eq!(hidden.list, rect(201.0, 100.0, 1120.0, 676.0));
}

#[test]
fn at_the_smallest_window_no_region_is_negative_and_the_list_keeps_five_rows() {
    for density in ["compact", "comfortable"] {
        let sizes = sizes(density);
        for (details, log) in [(true, true), (true, false), (false, true), (false, false)] {
            let panes = Panes {
                details,
                log,
                ..Panes::default()
            };
            let regions = regions(window(720.0, 512.0), &panes, &sizes);
            for region in all(&regions) {
                assert!(
                    region.width() >= 0.0 && region.height() >= 0.0,
                    "{density} {details} {log}: {region:?}"
                );
            }
            let rows = (regions.list.height() - sizes.header_height) / sizes.row_height;
            assert!(rows >= 5.0, "{density} {details} {log}: {rows} rows");
            // Nothing sticks out of the window.
            assert!(window(720.0, 512.0).contains_rect(regions.list));
        }
    }
    // A pane that was dragged far is held back the same way.
    let panes = Panes {
        tree_width: Some(5000.0),
        lower_height: Some(5000.0),
        details_share: 0.99,
        ..Panes::default()
    };
    let compact = sizes("compact");
    let regions = regions(window(720.0, 512.0), &panes, &compact);
    assert!(regions.list.width() >= 321.0);
    assert!((regions.list.height() - compact.header_height) / compact.row_height >= 5.0);
    let (details, log) = (regions.details.unwrap(), regions.log.unwrap());
    assert!(details.width() >= 160.0 && log.width() >= 160.0);
}

#[test]
fn a_click_on_a_folder_selects_it_and_history_is_only_shown() {
    let mut world = World::new(mock());
    // The first snapshot selects the folder named "default".
    assert_eq!(selected_folder(&world.out), ["k3"]);
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // The rows of the folder, with the width of the mock and its height of 30
    // grown by the one point of the default font.
    let movies = harness.get_by_role_and_label(Role::TreeItem, "Movies");
    assert_eq!(movies.rect().size(), vec2(216.0, 31.0));
    movies.click();
    harness.run();
    let world = harness.state();
    assert_eq!(selected_folder(&world.out), ["k1"]);
    assert_eq!(world.state.view, QueueView::Folder("k1".to_string()));
    harness.get_by_label("lecture-recording-2026-11.mp4");
    assert!(harness.query_by_label("setup-1.2.0-x64.exe").is_none());

    harness.state_mut().out.clear();
    harness
        .get_by_role_and_label(Role::TreeItem, "History")
        .click();
    harness.run();
    let world = harness.state();
    assert!(world.out.is_empty(), "History sends nothing");
    assert_eq!(world.state.view, QueueView::History);
    harness.get_by_label("notes.pdf");

    // Back to a folder: it is selected again, and told to the core.
    harness
        .get_by_role_and_label(Role::TreeItem, "Music")
        .click();
    harness.run();
    assert_eq!(selected_folder(&harness.state().out), ["k2"]);
}

#[test]
fn the_tree_shows_the_counts_and_the_ids_of_its_rows_follow_the_folders() {
    let world = World::new(mock());
    let mut harness = harness(world, PAGE, None);
    harness.run();
    // The number of queued items at the right edge of each row, 12 points
    // inside it (the text is placed on a whole pixel, so within half a point);
    // History counts its own list.
    let counts = |harness: &Harness<'_, World>| -> Vec<String> {
        painted_text(harness)
            .into_iter()
            .filter(|text| (text.rect.right() - 204.0).abs() <= 0.5 && text.rect.left() < 204.0)
            .map(|text| text.text)
            .collect()
    };
    assert_eq!(counts(&harness), ["7", "2", "3", "5"]);
    let id = |name: &str| {
        harness
            .get_by_role_and_label(Role::TreeItem, name)
            .accesskit_node()
            .id()
    };
    let (movies, default) = (id("Movies"), id("default"));

    // A folder that goes does not change the ids of the others.
    let ctx = harness.ctx.clone();
    let world = harness.state_mut();
    world.snapshot.folders.remove(1);
    let event = UiEvent::Snapshot(Arc::new(world.snapshot.clone()));
    world.state.on_event(event, &mut Vec::new());
    ctx.request_repaint();
    harness.run();
    assert!(
        harness
            .query_by_role_and_label(Role::TreeItem, "Music")
            .is_none()
    );
    let id = |name: &str| {
        harness
            .get_by_role_and_label(Role::TreeItem, name)
            .accesskit_node()
            .id()
    };
    assert_eq!((id("Movies"), id("default")), (movies, default));
    assert_eq!(counts(&harness), ["7", "3", "5"]);
}

#[test]
fn a_splitter_that_is_dragged_moves_its_line_and_stops_at_the_limit() {
    let world = World::new(mock());
    let mut harness = harness(world, PAGE, None);
    harness.run();

    let line = harness
        .get_by_role_and_label(Role::Splitter, "Folders")
        .rect()
        .center();
    harness.hover_at(line);
    harness.run();
    harness.drag_at(line);
    harness.run();
    harness.hover_at(line + vec2(40.0, 0.0));
    harness.run();
    harness.drop_at(line + vec2(40.0, 0.0));
    harness.run();
    assert_eq!(harness.state().state.panes.tree_width, Some(256.0));

    // Far past the window: the tree keeps the room that the list needs.
    harness.hover_at(line + vec2(40.0, 0.0));
    harness.run();
    harness.drag_at(line + vec2(40.0, 0.0));
    harness.run();
    harness.hover_at(pos2(1100.0, line.y));
    harness.run();
    harness.drop_at(pos2(1100.0, line.y));
    harness.run();
    let panes = harness.state().state.panes.clone();
    let shown = regions(window(1120.0, 700.0), &panes, &sizes("comfortable"));
    assert_eq!(shown.tree.width(), 1120.0 - 1.0 - 321.0);
}

#[test]
fn an_icon_button_is_named_and_a_disabled_one_sends_nothing() {
    let mut harness = Harness::builder().with_size((120.0, 40.0)).build_ui_state(
        |ui, clicks: &mut [u32; 2]| {
            let look = LookState::new();
            for (i, enabled) in [true, false].into_iter().enumerate() {
                let at = rect(4.0 + 32.0 * i as f32, 4.0, 32.0 + 32.0 * i as f32, 32.0);
                let name = ["Start", "Pause"][i];
                let id = Id::unique(("button", i));
                if parts::icon_button(ui, id, at, Icon::Start, name, enabled, look.look()).clicked()
                {
                    clicks[i] += 1;
                }
            }
        },
        [0; 2],
    );
    harness.get_by_role_and_label(Role::Button, "Start").click();
    harness.get_by_role_and_label(Role::Button, "Pause").click();
    harness.run();
    assert_eq!(*harness.state(), [1, 0]);
}

#[test]
fn the_root_ui_of_the_window_is_the_whole_screen() {
    // The window draws in the whole root rectangle, which the harness of the
    // other tests moves in by a margin of its own.
    let screen = window(1120.0, 700.0);
    let ctx = egui::Context::default();
    let input = egui::RawInput {
        screen_rect: Some(screen),
        ..Default::default()
    };
    let mut seen = None;
    let mut output = ctx.run_ui(input, |ui| seen = Some((ui.max_rect(), ui.clip_rect())));
    // Nothing draws these textures, and egui insists that they are taken.
    output.textures_delta.clear();
    assert_eq!(seen, Some((screen, screen)));
}

#[test]
fn a_snapshot_without_the_selected_folder_selects_another() {
    let mut state = ViewState {
        view: QueueView::Folder("gone".to_string()),
        ..ViewState::default()
    };
    let mut out = Vec::new();

    // Neither folder is named "default": the first one is taken.
    let named = snapshot(
        vec![
            folder("k2", "Movies", vec![]),
            folder("k3", "Music", vec![]),
        ],
        Vec::new(),
    );
    state.on_event(UiEvent::Snapshot(Arc::new(named)), &mut out);
    assert_eq!(selected_folder(&out), ["k2"]);

    out.clear();
    state.view = QueueView::Folder("gone".to_string());
    state.on_event(UiEvent::Snapshot(Arc::new(mock())), &mut out);
    assert_eq!(selected_folder(&out), ["k3"]);

    // A folder that exists is kept, and nothing is sent.
    out.clear();
    state.view = QueueView::Folder("k2".to_string());
    state.on_event(UiEvent::Snapshot(Arc::new(mock())), &mut out);
    assert!(out.is_empty());
}

#[test]
fn the_offscreen_renderer_draws_names_in_three_scripts() {
    let renderer = OffscreenRenderer::new().expect("the off-screen test needs a DX12 adapter");
    let snapshot = snapshot(
        vec![
            folder(
                "k1",
                "default",
                vec![
                    row("ダウンロード.zip", DownloadStatus::Downloading, 300, 1000),
                    row("한국어 파일.mkv", DownloadStatus::Paused, 100, 400),
                    row("Movies.mkv", DownloadStatus::Completed, 50, 50),
                ],
            ),
            folder("k2", "映画", vec![]),
            folder("k3", "음악", vec![]),
        ],
        Vec::new(),
    );
    let mut world = World::new(snapshot);
    world.out.clear();
    let mut harness = harness(
        world,
        Screen {
            width: 640.0,
            height: 360.0,
            scale: 1.0,
        },
        Some(renderer.clone()),
    );
    harness.run();
    harness.get_by_label("ダウンロード.zip");
    harness.get_by_label("한국어 파일.mkv");
    harness.get_by_role_and_label(Role::TreeItem, "映画");

    let image = renderer.draw(&harness).expect("draw");
    assert_eq!((image.width, image.height), (640, 360));
    assert!(
        image.distinct_colours() > 4,
        "the frame has {} colours",
        image.distinct_colours()
    );
}

/// The texts of the row that has `name`, left to right.
fn row_texts<S>(harness: &Harness<'_, S>, name: &str) -> Vec<String> {
    let all = painted_text(harness);
    let name_cell = all
        .iter()
        .find(|text| text.text == name)
        .unwrap_or_else(|| panic!("{name} is not painted"));
    let y = name_cell.rect.center().y;
    let mut cells: Vec<_> = all
        .iter()
        .filter(|text| (text.rect.center().y - y).abs() < 1.0 && text.rect.left() >= 201.0)
        .collect();
    cells.sort_by(|a, b| a.rect.left().total_cmp(&b.rect.left()));
    cells.into_iter().map(|text| text.shown.clone()).collect()
}

fn focus_sent(out: &[Output]) -> Vec<Option<Uuid>> {
    out.iter()
        .filter_map(|output| match output {
            Output::Intent(Intent::Focus(id)) => Some(*id),
            _ => None,
        })
        .collect()
}

fn id_of(number: u128) -> Uuid {
    Uuid::from_u128(number)
}

#[test]
fn a_click_on_a_row_sends_focus_and_the_modifiers_extend_the_selection() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let row = |harness: &Harness<'_, World>, name: &str| {
        harness
            .get_by_role_and_label(Role::ListBoxOption, name)
            .rect()
    };
    // The rows are 31 points high, under the header of 33.
    assert_eq!(row(&harness, "documentary-s01e03-2160p.mkv").height(), 31.0);

    harness
        .get_by_role_and_label(Role::ListBoxOption, "documentary-s01e03-2160p.mkv")
        .click();
    harness.run();
    assert_eq!(focus_sent(&harness.state().out), [Some(id_of(101))]);
    let selection = &harness.state().state.selection;
    assert_eq!(
        selection.targets(&harness.state().snapshot.folders[0].rows),
        [id_of(101)]
    );

    // Shift: the range from the anchor, and the focus follows the click.
    harness.state_mut().out.clear();
    harness
        .get_by_role_and_label(Role::ListBoxOption, "family-trip-2025.mov")
        .click_modifiers(Modifiers::SHIFT);
    harness.run();
    assert_eq!(focus_sent(&harness.state().out), [Some(id_of(105))]);
    let rows = harness.state().snapshot.folders[0].rows.clone();
    let targets = |harness: &Harness<'_, World>| harness.state().state.selection.targets(&rows);
    assert_eq!(targets(&harness), [101, 102, 103, 104, 105].map(id_of));

    // Ctrl: one row leaves the selection.
    harness
        .get_by_role_and_label(Role::ListBoxOption, "lecture-recording-2026-11.mp4")
        .click_modifiers(Modifiers::COMMAND);
    harness.run();
    assert_eq!(targets(&harness), [101, 103, 104, 105].map(id_of));
    assert_eq!(harness.state().state.selection.focus(), Some(id_of(102)));

    // A right click on a row that is not selected selects it alone.
    harness
        .get_by_role_and_label(Role::ListBoxOption, "sample-video-4k.mkv")
        .click_secondary();
    harness.run();
    assert_eq!(targets(&harness), [id_of(106)]);
}

#[test]
fn a_row_that_leaves_moves_the_focus_and_tells_the_core() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select("lecture-recording-2026-11.mp4");
    world.state.report_focus(&mut Vec::new());
    world.out.clear();

    // The row finished and left the folder: the one after it takes its place.
    world.snapshot.folders[0].rows.remove(2);
    let event = UiEvent::Snapshot(Arc::new(world.snapshot.clone()));
    world.state.on_event(event, &mut world.out);
    assert_eq!(focus_sent(&world.out), [Some(id_of(103))]);
    assert!(world.state.selection.is_empty());

    // Another folder has no selection, and the core is told that nothing is focused.
    world.out.clear();
    world.state.show(QueueView::Folder("k2".to_string()));
    world.state.report_focus(&mut world.out);
    assert_eq!(focus_sent(&world.out), [None]);
}

#[test]
fn a_list_of_thousands_draws_only_what_is_visible() {
    let rows: Vec<_> = (0..5000)
        .map(|i| row(&format!("file{i:04}.bin"), DownloadStatus::Pending, 0, 100))
        .collect();
    let mut world = World::new(snapshot(vec![folder("k1", "default", rows)], Vec::new()));
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let drawn = harness.query_all_by_role(Role::ListBoxOption).count();
    // The list is 283 points high: 32 for the header, and 30 for each row.
    assert!((8..100).contains(&drawn), "{drawn} rows are drawn");
    // Text is laid out only for them as well: 8 cells and 2 tree rows each.
    assert!(painted_text(&harness).len() < 100 * 9 + 50);
    harness.get_by_label("file0000.bin");
    assert!(harness.query_by_label("file4999.bin").is_none());
}

#[test]
fn the_cells_of_a_waiting_a_running_and_a_completed_row_read_as_the_mock_writes_them() {
    let mut waiting = row("waits.bin", DownloadStatus::Downloading, 0, 2048);
    waiting.waiting = true;
    waiting.in_flight = true;
    waiting.speed = None;
    waiting.remaining = None;
    let mut snapshot = mock();
    snapshot.folders[0].rows.push(waiting.clone());
    let mut world = World::new(snapshot);
    world.state.show(QueueView::Folder("k1".to_string()));
    let mut harness = harness(world, PAGE, None);
    harness.run();

    assert_eq!(
        row_texts(&harness, "documentary-s01e03-2160p.mkv"),
        [
            "documentary-s01e03-2160p.mkv",
            "4.20 GB",
            "1.02 GB",
            "24%",
            "0:09:12",
            "0:28:40",
            "1.9 MB/s",
            "0"
        ]
    );
    // It waits for a slot: the engine says Downloading, the row says Pending.
    assert_eq!(
        row_texts(&harness, "waits.bin"),
        [
            "waits.bin",
            "2.00 KB",
            "0 B",
            "0%",
            "\u{2013}",
            "\u{2013}",
            "\u{2013}",
            "0"
        ]
    );
    assert_eq!(parts::status_icon(waiting.shown_status()), Icon::Pending);
    // And it is drawn in the colour of Pending, not of Downloading.
    let icon_colour = |name: &str| {
        let y = painted_text(&harness)
            .into_iter()
            .find(|text| text.text == name)
            .unwrap()
            .rect
            .center()
            .y;
        painted_icons(&harness)
            .into_iter()
            .find(|(rect, _)| (rect.center().y - y).abs() < 1.0 && rect.center().x < 250.0)
            .map(|(_, colour)| colour)
            .unwrap_or_else(|| panic!("no icon at {name}"))
    };
    assert_eq!(icon_colour("waits.bin"), DARK.status_pending.to_color32());
    assert_eq!(
        icon_colour("documentary-s01e03-2160p.mkv"),
        DARK.status_downloading.to_color32()
    );
    assert_eq!(
        row_texts(&harness, "sample-video-4k.mkv"),
        [
            "sample-video-4k.mkv",
            "\u{2013}",
            "0 B",
            "\u{2013}",
            "\u{2013}",
            "\u{2013}",
            "\u{2013}",
            "3"
        ]
    );

    harness
        .get_by_role_and_label(Role::TreeItem, "History")
        .click();
    harness.run();
    assert_eq!(
        row_texts(&harness, "notes.pdf"),
        [
            "notes.pdf",
            "18.40 MB",
            "18.40 MB",
            "100%",
            "0:00:11",
            "\u{2013}",
            "\u{2013}",
            "0"
        ]
    );

    // A download that is not complete never shows 100 %.
    let almost = row("almost.bin", DownloadStatus::Downloading, 999, 1000);
    assert_eq!(list::percent(&almost), Some(99));
    assert_eq!(list::cells(&almost)[2], "99%");
    assert_eq!(
        list::percent(&row("a", DownloadStatus::Pending, 5, 0)),
        None
    );
}

#[test]
fn a_name_that_does_not_fit_ends_with_an_ellipsis_and_the_tooltip_has_all_of_it() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let long = &mock().folders[0].rows[0].name;
    let painted = painted_text(&harness);
    let name = painted
        .iter()
        .find(|text| &text.text == long)
        .expect("the long name is painted");
    assert!(name.elided && name.shown.ends_with('…'), "{}", name.shown);
    assert!(name.shown.starts_with("【公式配信】2026年度"));
    // It stays inside its column: the icon and a padding on each side.
    assert!(name.rect.right() <= 201.0 + 359.0 - 6.0 + 0.5);
    // The short names are whole.
    let short = painted
        .iter()
        .find(|text| text.text == "documentary-s01e03-2160p.mkv")
        .unwrap();
    assert!(!short.elided && short.shown == short.text);

    // The pointer over the name shows the whole name.
    let over = name.rect.center();
    harness.hover_at(over);
    for _ in 0..40 {
        harness.step();
    }
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| &text.text == long && !text.elided),
        "the tooltip shows the whole name"
    );
}

#[test]
fn numbers_end_at_the_edge_of_their_column_and_the_columns_do_not_move_with_them() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let find = |harness: &Harness<'_, World>, text: &str| {
        painted_text(harness)
            .into_iter()
            .find(|painted| painted.text == text)
            .unwrap_or_else(|| panic!("{text} is not painted"))
            .rect
    };
    // Sizes of different length end at the same place: the padding of a cell
    // inside the column, which ends 664 - 88 points left of the right edge.
    let look = sizes("comfortable");
    let columns = look.columns();
    let size_right = 1120.0 - columns.iter().sum::<f32>() + look.col_size - look.cell_padding;
    for text in ["1.84 GB", "412.70 MB"] {
        let rect = find(&harness, text);
        assert!(
            (rect.right() - size_right).abs() <= 0.5,
            "{text}: {}",
            rect.right()
        );
    }
    let headers = [
        "Size",
        "Downloaded",
        "Progress",
        "Elapsed",
        "Remaining",
        "Speed",
    ];
    let before: Vec<_> = headers.iter().map(|text| find(&harness, text)).collect();

    // A download that runs: every number changes, down to the unit.
    let world = harness.state_mut();
    let first = &mut world.snapshot.folders[0].rows[0];
    first.size = Some(bytes(9.99, GIB));
    first.downloaded = bytes(1.5, GIB);
    first.elapsed = Some(36_001);
    first.remaining = Some(59);
    first.speed = Some(10.1 * MIB);
    let event = UiEvent::Snapshot(Arc::new(world.snapshot.clone()));
    world.state.on_event(event, &mut Vec::new());
    harness.run();
    let after: Vec<_> = headers.iter().map(|text| find(&harness, text)).collect();
    assert_eq!(before, after);
    for text in ["9.99 GB", "1.50 GB", "10:00:01", "0:00:59", "10.1 MB/s"] {
        let rect = find(&harness, text);
        assert!(rect.right() <= 1120.0 - look.cell_padding + 0.5, "{text}");
    }
}

#[test]
fn the_longest_headers_of_the_list_are_whole_in_both_densities() {
    for density in ["comfortable", "compact"] {
        for (language, headers) in [
            ("en", &["Downloaded", "Remaining"][..]),
            ("ja", &["取得済み"]),
        ] {
            let mut world = World::new(mock()).with_gui(Gui {
                density: density.to_string(),
                ..Gui::default()
            });
            world.snapshot.translator = Arc::new(Translator::new(language, None));
            world.state.show(QueueView::Folder("k1".to_string()));
            let mut harness = harness(world, PAGE, None);
            harness.run();
            let painted = painted_text(&harness);
            for header in headers {
                let header = painted
                    .iter()
                    .find(|painted| painted.text == *header)
                    .unwrap_or_else(|| panic!("{density}: {header} is not painted"));
                assert!(!header.elided, "{density}: {}", header.shown);
            }
        }
    }
}

#[test]
fn the_edge_of_a_column_is_dragged_and_the_name_keeps_its_minimum() {
    // The name takes what the others leave, and not less than 160.
    let comfortable = sizes("comfortable");
    let columns = Columns::default();
    let wide = columns.layout(903.0, &comfortable);
    assert_eq!(wide, [251.0, 88.0, 120.0, 124.0, 80.0, 84.0, 88.0, 68.0]);
    // A column that was not dragged follows the density.
    assert_eq!(
        columns.layout(919.0, &sizes("compact"))[1..],
        [80.0, 88.0, 120.0, 72.0, 76.0, 80.0, 56.0]
    );
    assert_eq!(columns.layout(300.0, &comfortable)[0], 160.0);
    let fixed = Columns {
        name: Some(10.0),
        ..Columns::default()
    };
    assert_eq!(fixed.layout(903.0, &comfortable)[0], 160.0);
    let narrow = Columns {
        widths: [Some(10.0); 7],
        ..Columns::default()
    };
    assert_eq!(narrow.layout(903.0, &comfortable)[1..], [56.0; 7]);

    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let drag = |harness: &mut Harness<'_, World>, column: &str, by: f32| {
        let start = harness
            .get_by_role_and_label(Role::Splitter, column)
            .rect()
            .center();
        harness.hover_at(start);
        harness.run();
        harness.drag_at(start);
        harness.run();
        harness.hover_at(start + vec2(by, 0.0));
        harness.run();
        harness.drop_at(start + vec2(by, 0.0));
        harness.run();
    };
    drag(&mut harness, "Size", 20.0);
    assert_eq!(harness.state().state.columns.widths[0], Some(108.0));
    drag(&mut harness, "Name", -30.0);
    assert_eq!(
        harness.state().state.columns.name,
        Some(251.0 - 20.0 - 30.0)
    );
    // The other columns did not move.
    let moved = harness.state().state.columns.layout(903.0, &comfortable);
    assert_eq!(moved[2..], columns.layout(903.0, &comfortable)[2..]);
    // No click on a header sorts: the order of the rows is the queue's.
    harness.get_by_label("Size");
    assert_eq!(harness.state().out.len(), 0);
}

#[test]
fn at_the_smallest_window_the_list_scrolls_sideways_and_the_header_goes_with_the_rows() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    let screen = Screen {
        width: 720.0,
        height: 512.0,
        scale: 1.0,
    };
    let mut harness = harness(world, screen, None);
    harness.run();
    let left = |harness: &Harness<'_, World>, text: &str| {
        painted_text(harness)
            .into_iter()
            .find(|painted| painted.text == text)
            .unwrap_or_else(|| panic!("{text} is not painted"))
            .rect
            .left()
    };
    // The name keeps 160 points, so the columns need more room than there is.
    let (header, cell) = (left(&harness, "Size"), left(&harness, "1.84 GB"));
    harness.hover_at(pos2(500.0, 200.0));
    harness.event(egui::Event::MouseWheel {
        unit: egui::MouseWheelUnit::Point,
        delta: vec2(-120.0, 0.0),
        phase: egui::TouchPhase::Move,
        source: egui::MouseWheelSource::Wheel,
        modifiers: Modifiers::NONE,
    });
    harness.run();
    let (moved_header, moved_cell) = (left(&harness, "Size"), left(&harness, "1.84 GB"));
    assert!(moved_header < header - 50.0, "{header} to {moved_header}");
    assert!(
        ((moved_header - header) - (moved_cell - cell)).abs() < 0.5,
        "the header moved by {} and the row by {}",
        moved_header - header,
        moved_cell - cell
    );
    // The edge of the tree and the rows stay where they are.
    assert_eq!(left(&harness, "Folders"), 12.0);
}

#[test]
fn at_the_smallest_window_the_progress_column_is_whole_before_the_bar() {
    // Name at its least, Size, Downloaded and Progress fill the list; the share
    // of the first row ends before the lane of the vertical bar.
    for density in ["comfortable", "compact"] {
        let mut world = World::new(mock()).with_gui(Gui {
            density: density.to_string(),
            ..Gui::default()
        });
        world.state.show(QueueView::Folder("k1".to_string()));
        let screen = Screen {
            width: 720.0,
            height: 512.0,
            scale: 1.0,
        };
        let mut harness = harness(world, screen, None);
        harness.run();
        let list = regions(window(720.0, 512.0), &Panes::default(), &sizes(density)).list;
        let share = painted_text(&harness)
            .into_iter()
            .find(|painted| painted.text == "17%")
            .expect("the share of the first row is painted")
            .rect;
        assert!(
            share.right() <= list.right() - SCROLLBAR_WIDTH,
            "{density}: the share ends at {} and the bar begins at {}",
            share.right(),
            list.right() - SCROLLBAR_WIDTH
        );
    }
}

#[test]
fn at_the_smallest_window_the_last_row_can_be_scrolled_above_the_horizontal_scroll_bar() {
    // Movies has seven rows, which do not fit; History has five, which fit
    // in the comfortable density only until the bar takes its lane.
    for (density, view, last) in [
        (
            "compact",
            QueueView::Folder("k1".to_string()),
            gui_fixture::ERROR_ROW,
        ),
        ("comfortable", QueueView::History, "holiday-photos-2025.zip"),
        (
            "comfortable",
            QueueView::Folder("k1".to_string()),
            gui_fixture::ERROR_ROW,
        ),
    ] {
        let mut world = World::new(mock()).with_gui(Gui {
            density: density.to_string(),
            ..Gui::default()
        });
        world.state.show(view);
        let screen = Screen {
            width: 720.0,
            height: 512.0,
            scale: 1.0,
        };
        let mut harness = harness(world, screen, None);
        harness.run();
        let list = regions(window(720.0, 512.0), &Panes::default(), &sizes(density)).list;
        harness.hover_at(pos2(500.0, 150.0));
        for _ in 0..3 {
            harness.event(egui::Event::MouseWheel {
                unit: egui::MouseWheelUnit::Point,
                delta: vec2(0.0, -400.0),
                phase: egui::TouchPhase::Move,
                source: egui::MouseWheelSource::Wheel,
                modifiers: Modifiers::NONE,
            });
            harness.run();
        }
        // The lane of the horizontal bar is the bottom of the list.
        let bar = list.bottom() - dwso::gui::style::tokens::SCROLLBAR_WIDTH;
        let end = harness
            .get_by_role_and_label(Role::ListBoxOption, last)
            .rect()
            .bottom();
        assert!(
            end <= bar + 0.5,
            "{density}: the last row ends at {end} and the bar begins at {bar}"
        );
    }
}

#[test]
fn the_ids_of_rows_follow_the_downloads_not_their_places() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let node_id = |harness: &Harness<'_, World>, name: &str| {
        harness
            .get_by_role_and_label(Role::ListBoxOption, name)
            .accesskit_node()
            .locate()
            .0
            .0
    };
    let name = "lecture-recording-2026-11.mp4";
    assert_eq!(
        node_id(&harness, name),
        list::row_id(id_of(102)).accesskit_id().0
    );

    // The first row goes, and the one under the pointer is still that download.
    let world = harness.state_mut();
    world.snapshot.folders[0].rows.remove(0);
    let event = UiEvent::Snapshot(Arc::new(world.snapshot.clone()));
    world.state.on_event(event, &mut Vec::new());
    harness.run();
    assert_eq!(
        node_id(&harness, name),
        list::row_id(id_of(102)).accesskit_id().0
    );
    harness.state_mut().out.clear();
    harness
        .get_by_role_and_label(Role::ListBoxOption, name)
        .click();
    harness.run();
    assert_eq!(focus_sent(&harness.state().out), [Some(id_of(102))]);
}

#[test]
fn an_empty_folder_says_what_to_do_and_an_empty_history_says_nothing() {
    let hint = "Drop links here, or press Ctrl+V to paste them.";
    let mut harness = harness(World::new(mock_empty()), PAGE, None);
    harness.run();
    assert!(painted_text(&harness).iter().any(|text| text.text == hint));

    harness
        .get_by_role_and_label(Role::TreeItem, "History")
        .click();
    harness.run();
    assert!(painted_text(&harness).iter().all(|text| text.text != hint));
    // The header is there in both.
    harness.get_by_role_and_label(Role::Splitter, "Size");
}

/// A world with the Error row of the mock focused, and its task changed by `edit`.
fn world_with_task(edit: impl FnOnce(&mut DownloadTask)) -> World {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select(gui_fixture::ERROR_ROW);
    let mut task = (**world.snapshot.focused.as_ref().unwrap()).clone();
    edit(&mut task);
    world.snapshot.focused = Some(Arc::new(task));
    world.out.clear();
    world
}

/// Every text that a screen reader or a tooltip could give: the painted texts
/// and the names and values in the accessibility tree.
fn every_text<S>(harness: &Harness<'_, S>) -> Vec<String> {
    let mut all: Vec<String> = painted_text(harness)
        .into_iter()
        .flat_map(|text| [text.text, text.shown])
        .collect();
    for node in harness.root().children_recursive() {
        let node = node.accesskit_node();
        all.extend(node.label());
        all.extend(node.value());
    }
    all
}

#[test]
fn the_error_box_explains_the_last_error_status_and_otherwise_shows_the_error_text() {
    let texts = |edit: fn(&mut DownloadTask)| {
        let mut world = world_with_task(edit);
        // The log of the mock's task says the same.
        world.state.panes.log = false;
        let mut harness = harness(world, PAGE, None);
        harness.run();
        painted_text(&harness)
            .into_iter()
            .map(|text| text.text)
            .collect::<Vec<_>>()
    };

    let shown = texts(|_| {});
    assert!(shown.contains(&"HTTP 404 - Not Found".to_string()));
    assert!(shown.contains(&"The file no longer exists at this URL.".to_string()));

    // A connection error has no status: its own text, and no advice of a status.
    let shown = texts(|task| {
        task.last_status_code = None;
        task.error_message = Some("connection reset by peer".to_string());
    });
    assert!(shown.contains(&"connection reset by peer".to_string()));
    assert!(shown.iter().all(|text| !text.starts_with("HTTP ")));
    assert!(shown.iter().all(|text| !text.contains("Check network")));

    // The server answered 200 before the connection broke: that status is no explanation.
    let shown = texts(|task| {
        task.last_status_code = Some(200);
        task.error_message = Some("connection reset by peer".to_string());
    });
    assert!(shown.contains(&"connection reset by peer".to_string()));
    assert!(shown.iter().all(|text| !text.starts_with("HTTP ")));

    // No error, no box.
    let shown = texts(|task| task.error_message = None);
    assert!(shown.iter().all(|text| !text.contains("HTTP 404")));

    // A download that waits for a slot says so; the engine's status is Downloading.
    let shown = texts(|task| {
        task.status = DownloadStatus::Downloading;
        task.started_at = None;
        task.error_message = None;
    });
    assert!(shown.contains(&"Waiting for a free slot".to_string()));
}

#[test]
fn the_error_box_takes_the_height_of_its_wrapped_text_and_the_rows_below_follow() {
    // The advice of a status, and an error text without one.
    type Edit = fn(&mut DownloadTask);
    let cases: [(&str, Edit); 3] = [
        ("en", |task| task.last_status_code = Some(401)),
        ("ja", |task| task.last_status_code = Some(403)),
        ("ja", |task| {
            task.last_status_code = None;
            task.error_message = Some("指定されたパスが見つかりません。保存先のフォルダが存在するか、書き込みの権限があるかを確認してください。 (os error 3)".to_string());
        }),
    ];
    let mut beside = 0;
    let mut below = 0;
    for (language, edit) in cases {
        for (width, log, size) in [
            (1120.0, false, 12),
            (720.0, false, 12),
            (720.0, true, 12),
            (1120.0, true, 24),
        ] {
            let mut world = world_with_task(edit).with_gui(Gui {
                font_size: size,
                ..Gui::default()
            });
            world.snapshot.translator = Arc::new(Translator::new(language, None));
            world.state.panes.log = log;
            let screen = Screen {
                width,
                height: 700.0,
                scale: 1.0,
            };
            let mut harness = harness(world, screen, None);
            harness.run();
            let case = format!("{language} {width} {log} {size}");
            let (row, pane_padding) = {
                let sizes = &harness.state().look.look().sizes;
                (sizes.row_height, sizes.pane_padding)
            };
            let details = regions(
                window(width, 700.0),
                &harness.state().state.panes,
                &harness.state().look.look().sizes,
            )
            .details
            .expect("the details are shown");
            let error = error_box(harness.state().snapshot.focused.as_ref().unwrap())
                .expect("the task has an error");
            let texts = painted_text(&harness);
            let find = |text: &str| texts.iter().find(|painted| painted.text == text);
            let advice = find(&error.text).unwrap_or_else(|| panic!("{case}: no text"));
            // The whole text is there, wrapped, and inside the box.
            let squeezed = |text: &str| text.split_whitespace().collect::<String>();
            assert!(!advice.elided, "{case}");
            assert_eq!(squeezed(&advice.shown), squeezed(&error.text), "{case}");
            assert!(
                advice.rect.right() <= details.right() - pane_padding + 0.5,
                "{case}"
            );
            // The row after the box is one margin below it, whatever the
            // number of lines, and a one-line text leaves the box a row high.
            // The header of the list has the same word.
            let label = harness.state().snapshot.translator.t("gui-column-progress");
            let progress = texts
                .iter()
                .find(|painted| painted.text == label && painted.rect.top() > details.top())
                .unwrap_or_else(|| panic!("{case}: no Progress label"));
            let line = progress.rect.height();
            let gap = progress.rect.top() - advice.rect.bottom();
            assert!(
                (gap - ((row - line) + SPACE_1)).abs() <= 1.0,
                "{case}: {gap}"
            );
            let wrapped = advice.rect.height() > line * 1.5;
            if let Some(title) = error.title.as_deref().and_then(find) {
                if (advice.rect.top() - title.rect.top()).abs() < 1.0 {
                    // In the line of the title, and after it: the rectangle of
                    // the text begins at its first row, so only its end tells.
                    if !wrapped {
                        assert!(advice.rect.right() > title.rect.right() + SPACE_3, "{case}");
                    }
                    beside += 1;
                } else {
                    // Under the title, from its left edge.
                    assert!(
                        (advice.rect.left() - title.rect.left()).abs() <= 1.0,
                        "{case}"
                    );
                    below += 1;
                }
            }
            if width < 800.0 || size > 12 {
                assert!(wrapped, "{case}: the text is on one line");
            }
        }
    }
    // Both ways to start the text are drawn.
    assert!(
        beside > 0 && below > 0,
        "{beside} beside the title, {below} below it"
    );

    // The one-line text of the mock is as high as a row, and the pane scrolls
    // when its rows are lower than the pane: the last header is reached.
    let mut world = world_with_task(|task| task.last_status_code = Some(401));
    world.state.panes.log = false;
    world.state.panes.lower_height = Some(160.0);
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let details = regions(
        window(1120.0, 700.0),
        &harness.state().state.panes,
        &harness.state().look.look().sizes,
    )
    .details
    .expect("the details are shown");
    let last = "Cookie: <redacted>";
    let find = |harness: &Harness<'_, World>| {
        painted_text(harness)
            .into_iter()
            .find(|painted| painted.text == last)
            .expect("the header is painted")
            .rect
    };
    assert!(
        find(&harness).bottom() > details.bottom(),
        "the pane is high enough without scrolling"
    );
    harness.hover_at(pos2(600.0, details.center().y));
    for _ in 0..3 {
        harness.event(egui::Event::MouseWheel {
            unit: egui::MouseWheelUnit::Point,
            delta: vec2(0.0, -400.0),
            phase: egui::TouchPhase::Move,
            source: egui::MouseWheelSource::Wheel,
            modifiers: Modifiers::NONE,
        });
        harness.run();
    }
    assert!(find(&harness).bottom() <= details.bottom() + 0.5);
}

#[test]
fn a_cookie_value_is_in_no_drawn_text_tooltip_or_name() {
    // A sensitive header with a name that is too long for the pane, so that
    // its line is cut and has a tooltip.
    let long_name = format!("X-Auth-Token-{}", "n".repeat(120));
    let mut world = world_with_task(|task| {
        task.set_header("Authorization", "Bearer 5c1e0d9a77b3");
        task.set_header(&long_name, "kkkkkkkkkkkk");
    });
    world.state.panes.log = false;
    // Tall enough for every line to be visible, so that the pointer reaches it.
    world.state.panes.lower_height = Some(340.0);
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // The header lines are in the pane, masked: name and `<redacted>`.
    let headers: Vec<_> = painted_text(&harness)
        .into_iter()
        .filter(|text| text.text.ends_with(": <redacted>"))
        .collect();
    let names: Vec<_> = headers.iter().map(|text| text.text.as_str()).collect();
    assert_eq!(
        names,
        [
            "Authorization: <redacted>",
            "Cookie: <redacted>",
            &format!("{long_name}: <redacted>")
        ]
    );
    assert!(headers[2].elided);

    // The pointer on each line gives its tooltip a chance; the cut one has one.
    let secrets = [gui_fixture::COOKIE_SECRET, "5c1e0d9a77b3", "kkkkkkkkkkkk"];
    for line in &headers {
        harness.hover_at(line.rect.center());
        for _ in 0..40 {
            harness.step();
        }
        let all = every_text(&harness);
        for secret in secrets {
            assert!(
                all.iter().all(|text| !text.contains(secret)),
                "{secret} is drawn"
            );
        }
    }
    harness.hover_at(headers[2].rect.center());
    for _ in 0..40 {
        harness.step();
    }
    assert!(
        painted_text(&harness)
            .iter()
            .any(|text| text.text == headers[2].text && !text.elided),
        "the tooltip of the cut line is open"
    );
    // The referrer is a header of its own and is shown as such, not in this list.
    assert!(is_painted(&harness, "https://example.com/watch"));
}

fn is_painted<S>(harness: &Harness<'_, S>, text: &str) -> bool {
    painted_text(harness)
        .iter()
        .any(|painted| painted.text == text)
}

#[test]
fn the_close_buttons_hide_a_pane_and_the_other_takes_the_width() {
    const URL: &str = "https://cdn.example.com/videos/sample-video-4k.mkv";
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select(gui_fixture::ERROR_ROW);
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let close = |harness: &Harness<'_, World>, label: &str| {
        harness
            .get_by_role_and_label(Role::Button, label)
            .rect()
            .right()
    };
    // Each button is 6 points from the end of its pane.
    assert_eq!(close(&harness, "Hide details"), 668.0 - 6.0);
    assert_eq!(close(&harness, "Hide log"), 1120.0 - 6.0);

    harness
        .get_by_role_and_label(Role::Button, "Hide log")
        .click();
    harness.run();
    assert!(!harness.state().state.panes.log);
    assert!(
        harness
            .query_by_role_and_label(Role::Button, "Hide log")
            .is_none()
    );
    assert_eq!(close(&harness, "Hide details"), 1120.0 - 6.0);
    // The details still show the task.
    assert!(is_painted(&harness, URL));

    harness
        .get_by_role_and_label(Role::Button, "Hide details")
        .click();
    harness.run();
    assert!(!harness.state().state.panes.details);
    assert!(!is_painted(&harness, URL));
    // Nothing is sent for any of this, except that the focus is told to the core.
    assert!(
        harness
            .state()
            .out
            .iter()
            .all(|output| matches!(output, Output::Intent(Intent::Focus(_))))
    );
}

#[test]
fn a_long_url_and_a_long_log_line_end_with_an_ellipsis_and_the_tooltip_has_all_of_it() {
    let url = format!("https://cdn.example.com/{}", "long-path/".repeat(60));
    let message = format!("Starting download: {}", "x".repeat(300));
    let mut harness = harness(
        world_with_task(|task| {
            task.url = url.clone();
            task.logs = vec![gui_fixture::log_line(LogLevel::Info, (14, 2, 16), &message)];
        }),
        PAGE,
        None,
    );
    harness.run();
    for whole in [&url, &message] {
        let cut = painted_text(&harness)
            .into_iter()
            .find(|text| &text.text == whole)
            .expect("the text is painted");
        assert!(cut.elided && cut.shown.ends_with('…'), "{}", cut.shown);
        harness.hover_at(cut.rect.center());
        for _ in 0..40 {
            harness.step();
        }
        assert!(
            painted_text(&harness)
                .iter()
                .any(|text| &text.text == whole && !text.elided),
            "the tooltip shows the whole text"
        );
        harness.hover_at(pos2(600.0, 300.0));
        harness.run();
    }
}

/// The messages of the log of a task with `count` lines, shown as `line N`.
fn long_log(count: usize) -> impl FnOnce(&mut DownloadTask) {
    move |task| {
        task.logs = (0..count)
            .map(|n| gui_fixture::log_line(LogLevel::Info, (14, 2, 16), &format!("line {n}")))
            .collect();
    }
}

#[test]
fn a_log_of_thousands_of_lines_draws_the_visible_ones_and_follows_its_end() {
    let mut harness = harness(world_with_task(long_log(2000)), PAGE, None);
    harness.run();
    let painted = |harness: &Harness<'_, World>| -> Vec<String> {
        painted_text(harness)
            .into_iter()
            .map(|text| text.text)
            .filter(|text| text.starts_with("line "))
            .collect()
    };
    let lines = painted(&harness);
    assert!(lines.len() < 100, "{} lines are drawn", lines.len());
    // It starts at the end: the last line is there, the first is not.
    assert!(lines.contains(&"line 1999".to_string()), "{lines:?}");
    assert!(!lines.contains(&"line 0".to_string()));

    // A line that is added while the end is in view is followed.
    let more = |harness: &mut Harness<'_, World>, count: usize| {
        let world = harness.state_mut();
        let mut task = (**world.snapshot.focused.as_ref().unwrap()).clone();
        long_log(count)(&mut task);
        world.snapshot.focused = Some(Arc::new(task));
        harness.run();
    };
    more(&mut harness, 2001);
    assert!(painted(&harness).contains(&"line 2000".to_string()));

    // After the user scrolled up, it stays where it is.
    harness.hover_at(pos2(900.0, 600.0));
    harness.event(egui::Event::MouseWheel {
        unit: egui::MouseWheelUnit::Point,
        delta: vec2(0.0, 300.0),
        phase: egui::TouchPhase::Move,
        source: egui::MouseWheelSource::Wheel,
        modifiers: Modifiers::NONE,
    });
    harness.run();
    let scrolled = painted(&harness);
    assert!(!scrolled.contains(&"line 2000".to_string()), "{scrolled:?}");
    more(&mut harness, 2005);
    assert_eq!(painted(&harness), scrolled, "the log jumped");

    // Another task that comes into focus starts at its end, whatever the
    // position of the first, and one frame after the change shows it.
    let world = harness.state_mut();
    world.select("lecture-recording-2026-11.mp4");
    let mut task = (**world.snapshot.focused.as_ref().unwrap()).clone();
    long_log(300)(&mut task);
    world.snapshot.focused = Some(Arc::new(task));
    harness.run();
    let lines = painted(&harness);
    assert!(lines.contains(&"line 299".to_string()), "{lines:?}");
}

/// The lines `line N` that the log painted, by number, with their text.
fn log_lines<S>(harness: &Harness<'_, S>) -> Vec<(usize, Rect)> {
    let mut lines: Vec<_> = painted_text(harness)
        .into_iter()
        .filter_map(|text| Some((text.text.strip_prefix("line ")?.parse().ok()?, text.rect)))
        .collect();
    lines.sort_by_key(|(number, _)| *number);
    lines
}

fn set_lower_height(harness: &mut Harness<'_, World>, height: f32) {
    harness.state_mut().state.panes.lower_height = Some(height);
    harness.run();
}

#[test]
fn the_log_fills_whole_rows_and_its_lines_stay_where_they_are_while_the_pane_is_resized() {
    let mut row_of = Vec::new();
    for (density, size) in [("comfortable", 12), ("compact", 12), ("comfortable", 18)] {
        let gui = Gui {
            density: density.to_string(),
            log_font_size: size,
            ..Gui::default()
        };
        let mut harness = harness(world_with_task(long_log(2000)).with_gui(gui), PAGE, None);
        harness.run();
        let (row, header) = {
            let sizes = &harness.state().look.look().sizes;
            (sizes.log_row_height, sizes.header_height)
        };
        row_of.push(row);
        let base = sizes(density).lower_height;
        let steps = row as i32 + 20;
        let log_of = |harness: &Harness<'_, World>| {
            regions(
                window(1120.0, 700.0),
                &harness.state().state.panes,
                &harness.state().look.look().sizes,
            )
            .log
            .expect("the log is shown")
        };

        // Following its end, the log shows a whole number of rows, the last
        // line stays at the bottom whatever the height, and no line is cut.
        let mut bottom = None;
        for step in 0..steps {
            set_lower_height(&mut harness, base - 14.0 + step as f32);
            let log = log_of(&harness);
            let rows = ((log.height() - header - 2.0 * LOG_PADDING) / row).floor() as usize;
            let lines = log_lines(&harness);
            assert_eq!(
                lines.len(),
                rows,
                "{density} {size}: pane of {}",
                log.height()
            );
            assert_eq!(lines.last().map(|(number, _)| *number), Some(1999));
            for pair in lines.windows(2) {
                let spacing = pair[1].1.min.y - pair[0].1.min.y;
                assert!((spacing - row).abs() < 0.01, "{density} {size}: {spacing}");
            }
            let end = lines.last().unwrap().1.max.y;
            assert!(
                (end - *bottom.get_or_insert(end)).abs() < 0.01,
                "{density} {size}: the last line moved at {}",
                log.height()
            );
            // The last row ends a padding above the pane, and the rest of the
            // height, less than a row, is above the first row.
            let inside = lines.last().unwrap().1.min.y - (log.bottom() - LOG_PADDING - row);
            let free = lines[0].1.min.y - inside - (log.top() + header + LOG_PADDING);
            assert!((-0.01..row).contains(&free), "{density} {size}: {free}");
        }

        // The user scrolled up: no line moves while the height changes, in
        // either direction, and the log does not return to its end.
        set_lower_height(&mut harness, base);
        harness.hover_at(pos2(900.0, 600.0));
        harness.event(egui::Event::MouseWheel {
            unit: egui::MouseWheelUnit::Point,
            delta: vec2(0.0, 300.0),
            phase: egui::TouchPhase::Move,
            source: egui::MouseWheelSource::Wheel,
            modifiers: Modifiers::NONE,
        });
        harness.run();
        let before = log_lines(&harness);
        assert!(before.iter().all(|(number, _)| *number != 1999));
        let heights = (0..steps)
            .chain((0..steps).rev())
            .map(|step| base + step as f32);
        for height in heights {
            set_lower_height(&mut harness, height);
            let mut common = 0;
            for (number, rect) in log_lines(&harness) {
                if let Some((_, was)) = before.iter().find(|(old, _)| *old == number) {
                    common += 1;
                    assert!(
                        (rect.min.y - was.min.y).abs() < 0.01,
                        "{density} {size}: line {number} moved at {height}"
                    );
                }
            }
            assert!(
                common >= 3,
                "{density} {size}: {common} lines are left at {height}"
            );
        }
    }
    // The rows follow the size of the log font, and the density does not change them.
    assert_eq!(row_of[0], row_of[1]);
    assert!(row_of[2] > row_of[0], "{row_of:?}");

    // A log that is shorter than its pane starts under the title, whatever the height.
    let mut harness = harness(world_with_task(long_log(5)), PAGE, None);
    harness.run();
    let mut first = None;
    for step in 0..20 {
        set_lower_height(&mut harness, 250.0 + step as f32);
        let lines = log_lines(&harness);
        assert_eq!(lines.len(), 5);
        let top = lines[0].1.min.y
            - regions(
                window(1120.0, 700.0),
                &harness.state().state.panes,
                &harness.state().look.look().sizes,
            )
            .log
            .expect("the log is shown")
            .top();
        assert!(
            (top - *first.get_or_insert(top)).abs() < 0.01,
            "the first line moved"
        );
    }
}

/// The commands of `UiCommand::ALL` that cannot run, in that order.
fn disabled(world: &World) -> Vec<UiCommand> {
    UiCommand::ALL
        .into_iter()
        .filter(|cmd| !command::enabled(*cmd, &world.snapshot, &world.state.selection))
        .collect()
}

#[test]
fn a_command_is_enabled_when_the_engine_would_act_on_the_selection() {
    use UiCommand::*;
    let in_folder = |name: Option<&str>| {
        let mut world = World::new(mock());
        world.state.show(QueueView::Folder("k1".to_string()));
        if let Some(name) = name {
            world.select(name);
        }
        world
    };

    // Nothing is selected: only what needs no selection runs. The folder has
    // pending rows and rows in flight, and History is not empty.
    assert_eq!(
        disabled(&in_folder(None)),
        [
            Edit,
            CopyUrl,
            OpenFolder,
            Delete,
            MoveUp,
            MoveDown,
            MoveTop,
            MoveBottom,
            ClearSelection,
            Toggle,
            Retry
        ]
    );

    // A pending row: it can start, be deleted and edited, and moved both ways.
    assert_eq!(
        disabled(&in_folder(Some("concert-2025-live-1080p.mp4"))),
        [Retry]
    );

    // The first row runs: it pauses, and cannot move up.
    assert_eq!(
        disabled(&in_folder(Some(&mock().folders[0].rows[0].name))),
        [MoveUp, MoveTop, Retry]
    );

    // The last row has failed: it retries, and cannot move down.
    assert_eq!(
        disabled(&in_folder(Some(gui_fixture::ERROR_ROW))),
        [MoveDown, MoveBottom]
    );

    // A row of History is a copy: it can be copied and opened, nothing else.
    let mut world = World::new(mock());
    world.state.show(QueueView::History);
    world.select(gui_fixture::FIRST_HISTORY_ROW);
    assert_eq!(
        disabled(&world),
        [
            Edit,
            Delete,
            MoveUp,
            MoveDown,
            MoveTop,
            MoveBottom,
            Toggle,
            Retry,
            StartFolder,
            StopFolder,
            DeleteFolderTasks
        ]
    );

    // An empty undo stack, and an empty History.
    let mut world = World::new(mock_empty());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.snapshot.undo_batches = 0;
    assert_eq!(
        disabled(&world),
        [
            Undo,
            Edit,
            CopyUrl,
            OpenFolder,
            Delete,
            MoveUp,
            MoveDown,
            MoveTop,
            MoveBottom,
            SelectAll,
            ClearSelection,
            Toggle,
            Retry,
            StartFolder,
            StopFolder,
            DeleteFolderTasks,
            ClearHistory
        ]
    );
}

/// What the frames have asked of the window since `out` was last emptied.
fn intents(world: &World) -> Vec<&Intent> {
    world
        .out
        .iter()
        .filter_map(|output| match output {
            Output::Intent(Intent::Focus(_)) => None,
            Output::Intent(intent) => Some(intent),
            _ => None,
        })
        .collect()
}

fn click_button(harness: &mut Harness<'_, World>, name: &str) {
    harness.get_by_role_and_label(Role::Button, name).click();
    harness.run();
}

#[test]
fn a_command_acts_on_the_selection_at_the_click_in_the_order_of_the_queue() {
    // Ids that sort the other way round than the queue, so that the order of
    // the selected set and the order of the queue differ.
    let rows: Vec<_> = (0..5u128)
        .map(|n| Row {
            id: Uuid::from_u128(50 - n),
            ..row(&format!("file{n}.bin"), DownloadStatus::Paused, 5, 100)
        })
        .collect();
    let ids: Vec<Uuid> = rows.iter().map(|row| row.id).collect();
    let mut world = World::new(snapshot(vec![folder("k1", "default", rows)], Vec::new()));
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select("file3.bin");
    world.toggle("file1.bin");
    // The focus is the row that was clicked last, which is not the first.
    world.toggle("file4.bin");
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    click_button(&mut harness, "Start or pause");
    let world = harness.state();
    let [Intent::Toggle { reference, targets }] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(*reference, Some(ids[4]));
    assert_eq!(*targets, [ids[1], ids[3], ids[4]]);

    // A row that left between the last snapshot and the click is not acted on,
    // and a focus that left is no reference.
    let world = harness.state_mut();
    world.out.clear();
    world.snapshot.folders[0].rows.remove(4);
    world.snapshot.folders[0].rows.remove(1);
    harness.run();
    click_button(&mut harness, "Start or pause");
    let world = harness.state();
    let [Intent::Toggle { reference, targets }] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(*reference, None);
    assert_eq!(*targets, [ids[3]]);
}

#[test]
fn a_command_that_opens_a_dialog_only_says_so_and_a_disabled_one_does_nothing() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    // The last row cannot move down.
    world.select(gui_fixture::ERROR_ROW);
    world.state.notice = Some(Notice::Skipped(2));
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    click_button(&mut harness, "Move down");
    assert!(intents(harness.state()).is_empty());
    assert!(harness.state().state.notice.is_some());

    // The notice stays until the next command. Add asks in a dialog: the frame
    // reports the command and opens it, and sends no intent.
    click_button(&mut harness, "Add download");
    let world = harness.state();
    assert!(matches!(
        world.out.last(),
        Some(Output::Dialog(UiCommand::AddDialog))
    ));
    assert!(world.state.dialog.is_some());
    assert!(intents(world).is_empty());
    assert!(world.state.notice.is_none());
    // The dialog takes the window's clicks until it is closed.
    harness.key_press(Key::Escape);
    harness.run();
    assert!(harness.state().state.dialog.is_none());

    // Paste is the window's, and a command that is not a dialog sends its intent.
    harness.state_mut().out.clear();
    click_button(&mut harness, "Paste links");
    assert!(matches!(harness.state().out.last(), Some(Output::Paste)));
    harness.state_mut().state.notice = Some(Notice::Skipped(1));
    harness.state_mut().out.clear();
    click_button(&mut harness, "Resume all");
    let world = harness.state();
    assert!(matches!(intents(world)[..], [Intent::ResumeAll]));
    assert!(world.state.notice.is_none());
}

#[test]
fn a_row_that_waits_for_its_next_attempt_gives_the_pause_icon() {
    let mut retrying = row("retries.bin", DownloadStatus::Paused, 10, 100);
    // Between two attempts the status is Paused and the row is still in flight.
    retrying.in_flight = true;
    let idle = row("idle.bin", DownloadStatus::Paused, 10, 100);
    let mut world = World::new(snapshot(
        vec![folder("k1", "default", vec![retrying, idle])],
        Vec::new(),
    ));
    world.state.show(QueueView::Folder("k1".to_string()));
    let mut harness = harness(world, PAGE, None);
    let toggle_icon = |harness: &Harness<'_, World>| {
        let button = harness
            .get_by_role_and_label(Role::Button, "Start or pause")
            .rect();
        let texture = gui_fixture::painted_icon_textures(harness)
            .into_iter()
            .find(|(rect, _)| button.contains_rect(*rect))
            .expect("the button shows an icon")
            .1;
        let of = |icon| dwso::gui::icons::texture(&harness.ctx, icon, 16).id();
        match texture {
            id if id == of(Icon::Pause) => Icon::Pause,
            id if id == of(Icon::Start) => Icon::Start,
            _ => panic!("another icon"),
        }
    };
    harness.run();
    assert_eq!(toggle_icon(&harness), Icon::Start);

    harness.state_mut().select("retries.bin");
    harness.run();
    assert_eq!(toggle_icon(&harness), Icon::Pause);
    harness.state_mut().select("idle.bin");
    harness.run();
    assert_eq!(toggle_icon(&harness), Icon::Start);
}

#[test]
fn the_limit_box_applies_on_enter_and_goes_back_for_a_refused_or_a_wrong_value() {
    let mut harness = harness(World::new(mock()), PAGE, None);
    harness.run();
    let value = |harness: &Harness<'_, World>| {
        harness
            .get_by_label("Simultaneous downloads")
            .accesskit_node()
            .value()
            .unwrap_or_default()
            .to_string()
    };
    let snapshot_with = |harness: &mut Harness<'_, World>, limit: usize| {
        let world = harness.state_mut();
        world.snapshot.limit = limit;
        let event = UiEvent::Snapshot(Arc::new(world.snapshot.clone()));
        world.state.on_event(event, &mut Vec::new());
        harness.run();
    };
    let sent = |harness: &Harness<'_, World>| -> Vec<u32> {
        harness
            .state()
            .out
            .iter()
            .filter_map(|output| match output {
                Output::Intent(Intent::SetMaxConcurrent(value)) => Some(*value),
                _ => None,
            })
            .collect()
    };
    assert_eq!(value(&harness), "3");

    // A limit that changed elsewhere shows while the box is not edited.
    snapshot_with(&mut harness, 4);
    assert_eq!(value(&harness), "4");

    // Typing is not disturbed by a snapshot that arrives meanwhile.
    harness.get_by_label("Simultaneous downloads").click();
    harness.run();
    harness
        .get_by_label("Simultaneous downloads")
        .type_text("5");
    harness.run();
    assert_eq!(value(&harness), "5", "a new number replaces the old one");
    snapshot_with(&mut harness, 6);
    assert_eq!(value(&harness), "5");

    // Enter applies it, and the box keeps showing it until a snapshot has it.
    harness.key_press(Key::Enter);
    harness.run();
    assert_eq!(sent(&harness), [5]);
    assert_eq!(value(&harness), "5");
    harness.state_mut().out.clear();
    snapshot_with(&mut harness, 5);
    assert_eq!(value(&harness), "5");
    assert!(sent(&harness).is_empty());

    // Text that is no number from 1 up sends nothing and goes back.
    for wrong in ["x", "0", "", "2x"] {
        harness.get_by_label("Simultaneous downloads").click();
        harness.run();
        harness
            .get_by_label("Simultaneous downloads")
            .type_text(wrong);
        harness.run();
        harness.key_press(Key::Enter);
        harness.run();
        assert!(sent(&harness).is_empty(), "{wrong:?} was sent");
        assert_eq!(value(&harness), "5", "{wrong:?}");
    }

    // The box also applies when it loses the focus: a click in the tree.
    harness.get_by_label("Simultaneous downloads").click();
    harness.run();
    harness
        .get_by_label("Simultaneous downloads")
        .type_text("7");
    harness.run();
    assert!(sent(&harness).is_empty());
    harness
        .get_by_role_and_label(Role::TreeItem, "Music")
        .click();
    harness.run();
    assert_eq!(sent(&harness), [7]);
    assert_eq!(value(&harness), "7");
    harness.state_mut().out.clear();
    snapshot_with(&mut harness, 7);
    assert_eq!(value(&harness), "7");

    // The same number sends nothing, and Escape drops what was typed.
    harness.get_by_label("Simultaneous downloads").click();
    harness.run();
    harness
        .get_by_label("Simultaneous downloads")
        .type_text("7");
    harness.run();
    harness.key_press(Key::Enter);
    harness.run();
    harness.get_by_label("Simultaneous downloads").click();
    harness.run();
    harness
        .get_by_label("Simultaneous downloads")
        .type_text("8");
    harness.run();
    harness.key_press(Key::Escape);
    harness.run();
    assert!(sent(&harness).is_empty());
    assert_eq!(value(&harness), "7");

    // The core refuses a value: no new snapshot comes, only the notice, and
    // the box goes back to the limit.
    harness.get_by_label("Simultaneous downloads").click();
    harness.run();
    harness
        .get_by_label("Simultaneous downloads")
        .type_text("99");
    harness.run();
    harness.key_press(Key::Enter);
    harness.run();
    assert_eq!(sent(&harness), [99]);
    assert_eq!(value(&harness), "99");
    let world = harness.state_mut();
    let event = UiEvent::Notice(Notice::Failed(CommandError::EmptyFolderName));
    world.state.on_event(event, &mut Vec::new());
    harness.run();
    assert_eq!(value(&harness), "7");
}

/// The texts of the summary line, left to right.
fn summary_texts<S>(harness: &Harness<'_, S>) -> Vec<String> {
    let mut texts: Vec<_> = painted_text(harness)
        .into_iter()
        // Inside the summary line of the default window, which is 36 high
        // under the toolbar, right of the tree.
        .filter(|text| text.rect.center().y > 84.0 && text.rect.center().y < 120.0)
        .filter(|text| text.rect.left() >= 217.0)
        .collect();
    texts.sort_by(|a, b| a.rect.left().total_cmp(&b.rect.left()));
    texts.into_iter().map(|text| text.text).collect()
}

#[test]
fn the_summary_adds_up_and_the_search_of_history_narrows_the_list() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    let mut waiting = row("waits.bin", DownloadStatus::Downloading, 0, 100);
    waiting.waiting = true;
    waiting.in_flight = true;
    world.snapshot.folders[0].rows.push(waiting);
    let mut harness = harness(world, PAGE, None);
    harness.run();
    // A row that waits for a slot counts as pending, so the parts add up.
    let texts = summary_texts(&harness);
    assert_eq!(
        texts,
        [
            "Total",
            "8",
            "Downloading",
            "3",
            "Pending",
            "3",
            "Paused",
            "1",
            "Failed",
            "1"
        ]
    );
    let number = |index: usize| texts[index].parse::<usize>().unwrap();
    assert_eq!(number(1), number(3) + number(5) + number(7) + number(9));

    harness
        .get_by_role_and_label(Role::TreeItem, "History")
        .click();
    harness.run();
    assert_eq!(
        summary_texts(&harness)[..6],
        ["Total", "5", "Completed", "3", "Deleted", "2"]
    );

    // A part of the name, in any case, narrows the list and the counts. What
    // the search hides is not selected and not acted on.
    harness.state_mut().select("notes.pdf");
    harness.state_mut().toggle("FirefoxSetup.exe");
    harness.run();
    harness.get_by_label("Search history").click();
    harness.run();
    harness.get_by_label("Search history").type_text("FIREFOX");
    harness.run();
    assert_eq!(
        summary_texts(&harness)[..6],
        ["Total", "1", "Completed", "1", "Deleted", "0"]
    );
    assert!(harness.query_by_label("notes.pdf").is_none());
    harness.get_by_label("FirefoxSetup.exe");
    let world = harness.state();
    let rows = world.state.shown_rows(&world.snapshot);
    assert_eq!(world.state.selection.targets(&rows).len(), 1);
}

#[test]
fn the_hint_and_the_text_of_the_history_search_are_in_the_middle_of_the_field() {
    for density in ["comfortable", "compact"] {
        let mut world = World::new(mock()).with_gui(Gui {
            density: density.to_string(),
            ..Gui::default()
        });
        world.state.show(QueueView::History);
        let mut harness = harness(world, PAGE, None);
        harness.run();
        let middle = |harness: &Harness<'_, World>, text: &str| {
            let field = harness.get_by_label("Search history").rect().center().y;
            let text = painted_text(harness)
                .into_iter()
                .find(|painted| painted.text == text)
                .unwrap_or_else(|| panic!("{text} is not painted"))
                .rect
                .center()
                .y;
            text - field
        };
        let hint = middle(&harness, "Search history");
        assert!(
            hint.abs() <= 0.5,
            "{density}: the hint is {hint} points off"
        );
        harness.get_by_label("Search history").click();
        harness.run();
        harness.get_by_label("Search history").type_text("Firefox");
        harness.run();
        let typed = middle(&harness, "Firefox");
        assert!(
            typed.abs() <= 0.5,
            "{density}: the text is {typed} points off"
        );
    }
}

#[test]
fn the_status_bar_counts_what_runs_and_the_notice_gives_way_to_the_counts() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    // The first folder only; what runs in the other folders counts as well.
    let mut other = row("music.mp3", DownloadStatus::Downloading, 5, 10);
    other.speed = Some(1024.0 * 1024.0);
    world.snapshot.folders[1].rows.push(other);
    let mut waiting = row("waits.bin", DownloadStatus::Downloading, 0, 100);
    waiting.waiting = true;
    waiting.speed = Some(9.0e9);
    world.snapshot.folders[0].rows.push(waiting);
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let bar = |harness: &Harness<'_, World>| -> Vec<(String, Rect)> {
        painted_text(harness)
            .into_iter()
            .filter(|text| text.rect.center().y > 676.0)
            .map(|text| (text.text, text.rect))
            .collect()
    };
    let words: Vec<_> = bar(&harness).into_iter().map(|(text, _)| text).collect();
    // Four rows run: the three of the mock and one in another folder. The
    // one that waits does not, and its speed is not in the sum.
    assert_eq!(
        words,
        [
            "Undo",
            "2",
            "Downloading",
            "4",
            "Limit",
            "3",
            "Speed",
            "6.3 MB/s"
        ]
    );

    // A long notice is cut, and the counts keep their place, in both languages.
    for lang in ["en", "ja"] {
        let world = harness.state_mut();
        world.snapshot.translator = Arc::new(Translator::new(lang, None));
        world.state.notice = Some(Notice::Failed(CommandError::FolderNotFound {
            folder: "a folder with a name that is much too long to fit in the bar ".repeat(8),
        }));
        harness.run();
        let items = bar(&harness);
        let counts_left = items
            .iter()
            .filter(|(text, _)| text == "Limit" || text == "上限")
            .map(|(_, rect)| rect.left())
            .fold(f32::MAX, f32::min);
        let notice = items
            .iter()
            .find(|(text, _)| text.contains("a folder with a name"))
            .expect("the notice is painted");
        assert!(notice.0.len() > 100);
        assert!(
            notice.1.right() < counts_left,
            "{lang}: the notice reaches the counts"
        );
        assert!(
            painted_text(&harness)
                .iter()
                .any(|text| text.elided && text.rect.center().y > 676.0)
        );
        // The counts are whole.
        assert!(
            items
                .iter()
                .any(|(text, _)| text == "Speed" || text == "速度")
        );
    }
}

#[test]
fn the_bars_fit_the_smallest_window_and_the_search_field_shrinks_to_the_room() {
    let screen = Screen {
        width: 720.0,
        height: 512.0,
        scale: 1.0,
    };
    for lang in ["en", "ja"] {
        let mut world = World::new(mock());
        world.snapshot.translator = Arc::new(Translator::new(lang, None));
        world.state.show(QueueView::History);
        // The tree as wide as it can be: the main column is 321 points wide.
        world.state.panes.tree_width = Some(5000.0);
        world.state.notice = Some(Notice::Failed(CommandError::FolderNotFound {
            folder: "a folder with a name that is much too long to fit in the bar ".repeat(8),
        }));
        let mut harness = harness(world, screen, None);
        harness.run();
        let search = harness.get_by_label(if lang == "en" {
            "Search history"
        } else {
            "履歴を検索"
        });
        let field = search.rect();
        let texts = painted_text(&harness);
        let counts_end = texts
            .iter()
            .filter(|text| text.rect.center().y > 64.0 && text.rect.center().y < 88.0)
            .filter(|text| text.rect.right() < field.left())
            .map(|text| text.rect.right())
            .fold(0.0, f32::max);
        assert!(field.width() >= 96.0, "{lang}: {}", field.width());
        assert!(
            counts_end <= field.left(),
            "{lang}: the counts reach the field"
        );
        assert!(field.right() <= 720.0);
        // The long notice is cut before the counts of the status bar.
        let bar: Vec<_> = texts
            .iter()
            .filter(|text| text.rect.center().y > 456.0)
            .collect();
        let notice = bar
            .iter()
            .find(|text| text.elided)
            .expect("the notice is cut");
        let counts_left = bar
            .iter()
            .filter(|text| !text.elided)
            .map(|text| text.rect.left())
            .fold(f32::MAX, f32::min);
        assert!(
            notice.rect.right() < counts_left,
            "{lang}: the notice reaches the counts"
        );
        // Nothing in the toolbar, the summary line or the status bar leaves the
        // window; the list does, because it scrolls sideways.
        for text in texts
            .iter()
            .filter(|text| text.rect.center().y < 88.0 || text.rect.center().y > 456.0)
        {
            assert!(text.rect.right() <= 720.0, "{lang}: {}", text.text);
        }
        for button in harness.query_all_by_role(Role::Button) {
            assert!(button.rect().right() <= 720.0);
        }
    }
}

fn menu_item<'a>(harness: &'a Harness<'_, World>, name: &'a str) -> egui_kittest::Node<'a> {
    harness.get_by_role_and_label(Role::MenuItem, name)
}

fn open_menu(harness: &mut Harness<'_, World>, name: &str) {
    menu_item(harness, name).click();
    harness.run();
}

fn is_disabled(node: &egui_kittest::Node<'_>) -> bool {
    node.accesskit_node().is_disabled()
}

/// The URLs that a frame put on the clipboard.
fn copied<S>(harness: &Harness<'_, S>) -> Vec<String> {
    harness
        .output()
        .platform_output
        .commands
        .iter()
        .filter_map(|command| match command {
            egui::OutputCommand::CopyText(text) => Some(text.clone()),
            _ => None,
        })
        .collect()
}

fn selected_count(harness: &Harness<'_, World>) -> usize {
    let world = harness.state();
    let rows = world.state.shown_rows(&world.snapshot);
    world.state.selection.targets(&rows).len()
}

#[test]
fn a_key_runs_its_command_and_a_text_field_gets_the_key_first() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select("lecture-recording-2026-11.mp4");
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    harness.key_press_modifiers(Modifiers::COMMAND, Key::A);
    harness.run();
    assert_eq!(selected_count(&harness), 7);

    // One frame for each event: the last one is the one that copies.
    harness.event(egui::Event::ModifiersChanged(Modifiers::COMMAND));
    harness.event(egui::Event::Key {
        key: Key::C,
        physical_key: None,
        pressed: true,
        repeat: false,
        modifiers: Modifiers::COMMAND,
    });
    harness.step();
    let world = harness.state();
    let rows = world.state.shown_rows(&world.snapshot);
    let urls: Vec<_> = rows.iter().map(|row| row.url.as_str()).collect();
    assert_eq!(copied(&harness), [urls.join("\n")]);

    // Alt+Down moves the selected rows down by one.
    harness.key_press(Key::Escape);
    harness.run();
    assert_eq!(selected_count(&harness), 0);
    harness.state_mut().select("lecture-recording-2026-11.mp4");
    harness.state_mut().out.clear();
    harness.key_press_modifiers(Modifiers::ALT, Key::ArrowDown);
    harness.run();
    let world = harness.state();
    let [Intent::Reorder { targets, to }] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(*to, dwso::ui::intent::Reorder::Down);
    assert_eq!(*targets, [id_of(102)]);

    // A key moves the selection in the list, and Tab moves the keys to the tree.
    harness.state_mut().out.clear();
    harness.key_press(Key::ArrowDown);
    harness.run();
    assert_eq!(harness.state().state.selection.focus(), Some(id_of(103)));
    harness.key_press(Key::End);
    harness.run();
    assert_eq!(harness.state().state.selection.focus(), Some(id_of(106)));
    harness.key_press(Key::Tab);
    harness.run();
    assert_eq!(harness.state().state.zone, dwso::gui::view::Zone::Details);
}

#[test]
fn delete_in_a_text_field_edits_the_text_and_asks_nothing() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select("lecture-recording-2026-11.mp4");
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // The box of the limit is in the folder view, where Delete is enabled.
    harness.get_by_label("Simultaneous downloads").click();
    harness.run();
    harness.key_press(Key::Delete);
    harness.run();
    let world = harness.state();
    assert_eq!(world.state.limit.text, "");
    assert!(
        world
            .out
            .iter()
            .all(|output| !matches!(output, Output::Dialog(_))),
        "{:?}",
        world.out
    );
    harness.key_press(Key::Escape);
    harness.run();

    // The search of History is a text field too.
    harness
        .get_by_role_and_label(Role::TreeItem, "History")
        .click();
    harness.run();
    harness.get_by_label("Search history").click();
    harness.run();
    harness.get_by_label("Search history").type_text("abc");
    harness.run();
    harness.key_press(Key::Home);
    harness.key_press(Key::Delete);
    harness.run();
    assert_eq!(harness.state().state.search, "bc");
    assert!(
        harness
            .state()
            .out
            .iter()
            .all(|output| !matches!(output, Output::Dialog(_)))
    );
}

#[test]
fn a_menu_closes_without_acting_on_what_is_below_and_a_disabled_item_sends_nothing() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select(gui_fixture::ERROR_ROW);
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // The last row cannot move down: the item is drawn disabled and does nothing.
    open_menu(&mut harness, "Edit");
    assert!(harness.state().state.menu.is_some());
    assert!(is_disabled(&menu_item(&harness, "Move down")));
    assert!(!is_disabled(&menu_item(&harness, "Move up")));
    menu_item(&harness, "Move down").click();
    harness.run();
    assert!(intents(harness.state()).is_empty());
    assert!(harness.state().state.menu.is_some());
    // Keys go to the menu: Ctrl+A selects nothing while it is open.
    harness.key_press_modifiers(Modifiers::COMMAND, Key::A);
    harness.run();
    assert_eq!(selected_count(&harness), 1);

    // A click beside the menu closes it and does not select the row under it.
    harness
        .get_by_role_and_label(Role::ListBoxOption, "documentary-s01e03-2160p.mkv")
        .click();
    harness.run();
    assert!(harness.state().state.menu.is_none());
    assert_eq!(
        harness.state().state.selection.focus(),
        Some(id_of(106)),
        "the click went to the menu layer"
    );

    // Escape, the loss of the window's focus and the item itself close it.
    open_menu(&mut harness, "Run");
    harness.key_press(Key::Escape);
    harness.run();
    assert!(harness.state().state.menu.is_none());
    assert_eq!(selected_count(&harness), 1, "Escape closed the menu only");
    open_menu(&mut harness, "Run");
    harness.event(egui::Event::WindowFocused(false));
    harness.run();
    assert!(harness.state().state.menu.is_none());
    open_menu(&mut harness, "Run");
    menu_item(&harness, "Resume all").click();
    harness.run();
    assert!(harness.state().state.menu.is_none());
    assert!(matches!(intents(harness.state())[..], [Intent::ResumeAll]));

    // The keys of a menu: F10 opens File, the arrows move, Enter runs.
    harness.state_mut().out.clear();
    harness.key_press(Key::F10);
    harness.run();
    assert!(matches!(
        harness.state().state.menu.as_ref().map(|menu| &menu.kind),
        Some(dwso::gui::view::menu::Kind::Bar(
            dwso::gui::view::menu::Bar::File
        ))
    ));
    harness.key_press(Key::ArrowRight);
    harness.key_press(Key::ArrowRight);
    harness.run();
    // The View menu has two items, both on; the first is under the keys.
    harness.key_press(Key::Enter);
    harness.run();
    assert!(harness.state().state.menu.is_none());
    assert!(!harness.state().state.panes.details);
}

#[test]
fn a_context_menu_acts_on_what_was_right_clicked_even_after_the_rows_change() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select(gui_fixture::ERROR_ROW);
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    let right_click = |harness: &mut Harness<'_, World>, name: &str| {
        harness
            .get_by_role_and_label(Role::ListBoxOption, name)
            .click_secondary();
        harness.run();
    };
    right_click(&mut harness, "family-trip-2025.mov");
    // The row under the pointer is selected alone, and the menu is for it.
    assert_eq!(
        harness
            .state()
            .state
            .selection
            .targets(&harness.state().snapshot.folders[0].rows),
        [id_of(105)]
    );
    // Two rows above it leave, and a new one comes in: the row is in another place.
    let world = harness.state_mut();
    world.out.clear();
    world.snapshot.folders[0].rows.drain(..2);
    let mut event = Vec::new();
    world.state.on_event(
        UiEvent::Snapshot(Arc::new(world.snapshot.clone())),
        &mut event,
    );
    harness.run();
    menu_item(&harness, "Start or pause").click();
    harness.run();
    let world = harness.state();
    let [Intent::Toggle { reference, targets }] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(
        (*reference, targets.as_slice()),
        (Some(id_of(105)), &[id_of(105)][..])
    );
    assert!(world.state.menu.is_none());

    // The row that the menu was opened for is gone: nothing runs, the menu
    // stays, and a click beside it closes it.
    right_click(&mut harness, "family-trip-2025.mov");
    let world = harness.state_mut();
    world.out.clear();
    world.snapshot.folders[0]
        .rows
        .retain(|row| row.id != id_of(105));
    world.state.on_event(
        UiEvent::Snapshot(Arc::new(world.snapshot.clone())),
        &mut event,
    );
    harness.run();
    assert!(is_disabled(&menu_item(&harness, "Start or pause")));
    assert!(is_disabled(&menu_item(&harness, "Copy URL")));
    menu_item(&harness, "Copy URL").click();
    harness.run();
    assert!(intents(harness.state()).is_empty());
    assert!(harness.state().state.menu.is_some());
    harness.hover_at(pos2(600.0, 600.0));
    harness.drag_at(pos2(600.0, 600.0));
    harness.drop_at(pos2(600.0, 600.0));
    harness.run();
    assert!(harness.state().state.menu.is_none());
}

#[test]
fn the_menu_of_a_folder_acts_on_that_folder_and_does_not_select_it() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    harness
        .get_by_role_and_label(Role::TreeItem, "Music")
        .click_secondary();
    harness.run();
    // Music has a pending download and none that runs.
    assert!(!is_disabled(&menu_item(&harness, "Start pending")));
    assert!(is_disabled(&menu_item(&harness, "Stop all")));
    menu_item(&harness, "Start pending").click();
    harness.run();
    let world = harness.state();
    assert!(matches!(intents(world)[..], [Intent::StartFolder(id)] if id == "k2"));
    assert_eq!(world.state.view, QueueView::Folder("k1".to_string()));
    assert!(selected_folder(&world.out).is_empty());

    // New folder is in this menu too, and History has its own.
    harness
        .get_by_role_and_label(Role::TreeItem, "Movies")
        .click_secondary();
    harness.run();
    assert!(!is_disabled(&menu_item(&harness, "Stop all")));
    harness.state_mut().out.clear();
    menu_item(&harness, "Stop all").click();
    harness.run();
    assert!(matches!(intents(harness.state())[..], [Intent::StopFolder(id)] if id == "k1"));
    harness
        .get_by_role_and_label(Role::TreeItem, "History")
        .click_secondary();
    harness.run();
    harness.state_mut().out.clear();
    menu_item(&harness, "Clear history").click();
    harness.run();
    assert!(matches!(
        intents(harness.state())[..],
        [Intent::ClearHistory]
    ));
}

#[test]
fn change_folder_offers_the_folders_with_the_current_one_checked_and_moves_the_rows() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select("family-trip-2025.mov");
    world.toggle("concert-2025-live-1080p.mp4");
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    harness
        .get_by_role_and_label(Role::ListBoxOption, "family-trip-2025.mov")
        .click_secondary();
    harness.run();
    menu_item(&harness, "Change folder").click();
    harness.run();
    let checked = |harness: &Harness<'_, World>, name: &str| {
        harness
            .get_by_role_and_label(Role::MenuItemRadio, name)
            .accesskit_node()
            .toggled()
    };
    use egui::accesskit::Toggled;
    assert_eq!(checked(&harness, "Movies"), Some(Toggled::True));
    assert_eq!(checked(&harness, "Music"), Some(Toggled::False));
    harness.state_mut().out.clear();
    harness
        .get_by_role_and_label(Role::MenuItemRadio, "Music")
        .click();
    harness.run();
    let world = harness.state();
    let [Intent::ChangeFolder { targets, folder }] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(folder, "k2");
    // Both selected rows, in the order of the queue.
    assert_eq!(*targets, [id_of(103), id_of(105)]);
    assert!(world.state.menu.is_none());
}

/// The menus have a fixed width, so a larger default font could cut a label.
#[test]
fn no_text_of_a_menu_is_cut_at_the_default_font_size() {
    use dwso::gui::view::menu::{Bar, Menu};
    let at = pos2(300.0, 200.0);
    let menus = || {
        let mut menus: Vec<Menu> = Bar::ALL.into_iter().map(Menu::bar).collect();
        menus.push(Menu::row(at, id_of(106)).with_submenu());
        menus.push(Menu::folder(at, "k1"));
        menus.push(Menu::history(at));
        menus
    };
    for density in ["comfortable", "compact"] {
        for language in ["en", "ja"] {
            let painted = |menu: Option<Menu>| {
                let mut world = World::new(mock()).with_gui(Gui {
                    density: density.to_string(),
                    ..Gui::default()
                });
                world.snapshot.translator = Arc::new(Translator::new(language, None));
                world.state.show(QueueView::Folder("k1".to_string()));
                world.state.menu = menu;
                let mut harness = harness(world, PAGE, None);
                harness.run();
                painted_text(&harness)
            };
            let behind = painted(None);
            for (index, menu) in menus().into_iter().enumerate() {
                let shown = painted(Some(menu));
                assert!(shown.len() > behind.len(), "menu {index} is open");
                for text in shown.iter().filter(|text| text.elided) {
                    assert!(
                        behind.iter().any(|other| other.text == text.text),
                        "{density} {language}, menu {index}: {}",
                        text.shown
                    );
                }
            }
        }
    }
}

#[test]
fn a_dialog_leaves_the_title_bar_free_and_the_view_tells_where_its_parts_are() {
    use dwso::gui::title_bar::{CaptionButton, Part};
    let smallest = Screen {
        width: 720.0,
        height: 512.0,
        scale: 1.0,
    };
    let mut harness = harness(World::new(mock()), smallest, None);
    harness.run();
    let zones = harness.state().state.title_zones;
    assert_eq!(zones.bar, rect(0.0, 0.0, 720.0, 40.0));
    let close = Part::Button(CaptionButton::Close);
    assert_eq!(zones.part(pos2(719.0, 20.0), 8.0), close);
    let file = harness.get_by_role_and_label(Role::MenuItem, "File").rect();
    assert_eq!(zones.part(file.center(), 8.0), Part::Client);
    assert!(!zones.menu_open && !zones.dialog_open);

    harness.state_mut().state.menu = Some(dwso::gui::view::menu::Menu::bar(
        dwso::gui::view::menu::Bar::File,
    ));
    harness.run();
    assert!(harness.state().state.title_zones.menu_open);
    harness.key_press(egui::Key::Escape);
    harness.run();

    harness.state_mut().state.dialog = Some(dwso::gui::dialogs::Dialog::Shortcuts(
        dwso::gui::dialogs::Shortcuts,
    ));
    harness.run();
    let zones = harness.state().state.title_zones;
    assert!(zones.dialog_open && !zones.menu_open);
    for button in harness.query_all_by_role(Role::Button) {
        let inside = button.accesskit_node().label().as_deref() == Some("Close");
        assert!(!inside || button.rect().top() > zones.bar.bottom());
    }
}

#[test]
fn a_menu_near_the_edge_of_the_smallest_window_stays_inside_it() {
    let screen = Screen {
        width: 720.0,
        height: 512.0,
        scale: 1.0,
    };
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select(gui_fixture::ERROR_ROW);
    world.out.clear();
    let window = Rect::from_min_size(Pos2::ZERO, vec2(720.0, 512.0));
    for at in [pos2(715.0, 507.0), pos2(5.0, 507.0), pos2(715.0, 5.0)] {
        let mut world = World::new(mock());
        world.state.show(QueueView::Folder("k1".to_string()));
        world.select(gui_fixture::ERROR_ROW);
        let id = id_of(106);
        world.state.menu = Some(dwso::gui::view::menu::Menu::row(at, id).with_submenu());
        let mut harness = harness(world, screen, None);
        harness.run();
        for role in [Role::MenuItem, Role::MenuItemRadio] {
            let nodes: Vec<_> = harness.query_all_by_role(role).collect();
            assert!(!nodes.is_empty(), "{role:?} at {at:?}");
            for node in nodes {
                assert!(
                    window.contains_rect(node.rect()),
                    "{at:?}: {:?}",
                    node.rect()
                );
            }
        }
    }
    // The bar menu at the right end of a narrow window moves in too.
    let mut world = World::new(mock());
    world.state.menu = Some(dwso::gui::view::menu::Menu::bar(
        dwso::gui::view::menu::Bar::Help,
    ));
    let narrow = Screen {
        width: 320.0,
        ..screen
    };
    let mut harness = harness(world, narrow, None);
    harness.run();
    for node in harness.query_all_by_role(Role::MenuItem) {
        assert!(
            node.rect().right() <= 320.0,
            "{} {:?}",
            node.accesskit_node().label().unwrap_or_default(),
            node.rect()
        );
    }
}

fn download_info(status: u16) -> dwso::download::http_client::DownloadInfo {
    dwso::download::http_client::DownloadInfo {
        status,
        ..gui_fixture::mock_download_info()
    }
}

fn is_text_painted<S>(harness: &Harness<'_, S>, text: &str) -> bool {
    painted_text(harness)
        .iter()
        .any(|painted| painted.text == text)
}

/// Opens the Add dialog with Ctrl+N and types into the URL field.
fn open_add(harness: &mut Harness<'_, World>, url: &str) {
    harness.key_press_modifiers(Modifiers::COMMAND, Key::N);
    harness.run();
    assert!(
        harness.state().state.dialog.is_some(),
        "Ctrl+N opens the dialog"
    );
    let field = harness.get_by_role_and_label(Role::TextInput, "URL");
    field.focus();
    harness.run();
    harness
        .get_by_role_and_label(Role::TextInput, "URL")
        .type_text(url);
    harness.run();
}

#[test]
fn the_add_dialog_sends_a_url_as_typed_or_as_a_range_and_checks_what_it_takes() {
    let mut world = World::new(mock());
    world.snapshot.skip_preview = true;
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // The folder is the selected one, and a typed URL goes as it is.
    open_add(
        &mut harness,
        "https://cdn.example.com/files/archive-2026.zip",
    );
    assert!(is_text_painted(&harness, "Add download to default"));
    harness.key_press(Key::Enter);
    harness.run();
    let world = harness.state();
    let [
        Intent::Add {
            url,
            referrer,
            expand,
            folder,
        },
    ] = intents(world)[..]
    else {
        panic!("{:?}", world.out);
    };
    assert_eq!(url, "https://cdn.example.com/files/archive-2026.zip");
    assert_eq!(
        (referrer.as_str(), *expand, folder.as_str()),
        ("", false, "k3")
    );
    assert!(world.state.dialog.is_none());

    // A range shows what it adds, and Enter takes it as a range.
    harness.state_mut().out.clear();
    open_add(&mut harness, "https://cdn.example.com/files/part[1-10].zip");
    assert!(is_text_painted(
        &harness,
        "Add as range adds 10 downloads: part1.zip ... part10.zip"
    ));
    harness.key_press(Key::Enter);
    harness.run();
    let world = harness.state();
    let [Intent::Add { url, expand, .. }] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(url, "https://cdn.example.com/files/part[1-10].zip");
    assert!(*expand);

    // "Add" takes the same text literally.
    harness.state_mut().out.clear();
    open_add(&mut harness, "https://cdn.example.com/files/part[1-10].zip");
    click_button(&mut harness, "Add");
    let world = harness.state();
    let [Intent::Add { expand, .. }] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert!(!*expand);

    // What cannot be added keeps the dialog open and says why under the field.
    harness.state_mut().out.clear();
    open_add(&mut harness, "https://cdn.example.com/a[5-1].zip");
    harness.key_press(Key::Enter);
    harness.run();
    assert!(harness.state().state.dialog.is_some());
    assert!(is_text_painted(&harness, "Invalid URL range pattern"));
    assert!(intents(harness.state()).is_empty());
    // The message goes with the next edit, and a URL without a scheme is refused.
    harness.key_press(Key::Home);
    harness
        .get_by_role_and_label(Role::TextInput, "URL")
        .type_text("x");
    harness.run();
    assert!(!is_text_painted(&harness, "Invalid URL range pattern"));
    click_button(&mut harness, "Add");
    assert!(is_text_painted(
        &harness,
        "Enter a valid http, https, ftp or ftps URL"
    ));
    assert!(intents(harness.state()).is_empty());
    harness.key_press(Key::Escape);
    harness.run();
    assert!(harness.state().state.dialog.is_none());

    // A referrer with a control character is refused.
    open_add(
        &mut harness,
        "https://cdn.example.com/files/archive-2026.zip",
    );
    harness
        .get_by_role_and_label(Role::TextInput, "Referrer")
        .focus();
    harness.run();
    harness
        .get_by_role_and_label(Role::TextInput, "Referrer")
        .type_text("https://a.example/\u{7}x");
    harness.run();
    click_button(&mut harness, "Add");
    assert!(harness.state().state.dialog.is_some());
    assert!(is_text_painted(
        &harness,
        "Referrer must not contain control characters"
    ));
    assert!(intents(harness.state()).is_empty());
}

#[test]
fn the_preview_answers_only_to_the_request_that_is_current_and_add_takes_the_url_asked_for() {
    let mut world = World::new(mock());
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();
    let answer = |harness: &mut Harness<'_, World>, request: u64, status: u16| {
        let world = harness.state_mut();
        let result = Ok(download_info(status));
        world
            .state
            .on_event(UiEvent::Preview { request, result }, &mut Vec::new());
        harness.run();
    };
    let preview_requests = |harness: &Harness<'_, World>| -> Vec<u64> {
        harness
            .state()
            .out
            .iter()
            .filter_map(|output| match output {
                Output::Intent(Intent::Preview { request, .. }) => Some(*request),
                _ => None,
            })
            .collect()
    };

    // With the preview on, Enter asks for one and shows that it waits.
    open_add(&mut harness, "https://download.example.com/a.msi");
    harness.key_press(Key::Enter);
    harness.run();
    assert_eq!(preview_requests(&harness), [1]);
    assert!(is_text_painted(&harness, "Download preview"));
    assert!(is_text_painted(&harness, "Fetching information..."));
    harness.key_press(Key::Escape);
    harness.run();
    assert!(harness.state().state.dialog.is_none());

    // The next dialog's request has the next number; the answer to the old
    // one changes nothing, the answer to the current one shows its size.
    harness.state_mut().out.clear();
    open_add(&mut harness, "https://download.example.com/b.msi");
    harness.key_press(Key::Enter);
    harness.run();
    assert_eq!(preview_requests(&harness), [2]);
    answer(&mut harness, 1, 200);
    assert!(is_text_painted(&harness, "Fetching information..."));
    assert!(!is_text_painted(&harness, "312.40 MB"));
    answer(&mut harness, 2, 200);
    assert!(is_text_painted(&harness, "312.40 MB"));
    assert!(is_text_painted(&harness, "Blender-4.5.2-windows-x64.msi"));
    assert!(!is_text_painted(&harness, "Fetching information..."));
    harness.key_press(Key::Escape);
    harness.run();

    // A status of 404 shows the note, and the download can still be added.
    harness.state_mut().out.clear();
    open_add(&mut harness, "https://download.example.com/c.msi");
    harness.key_press(Key::Enter);
    harness.run();
    answer(&mut harness, 3, 404);
    assert!(is_text_painted(
        &harness,
        "The server answered with HTTP 404. The download can still be added."
    ));
    // The URL that was asked for, as typed, also while an answer is awaited.
    harness.state_mut().out.clear();
    harness.key_press(Key::Enter);
    harness.run();
    let world = harness.state();
    let [Intent::Add { url, expand, .. }] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(url, "https://download.example.com/c.msi");
    assert!(!*expand);
    assert!(world.state.dialog.is_none());

    // An error of the request shows the note too.
    open_add(&mut harness, "https://download.example.com/d.msi");
    harness.key_press(Key::Enter);
    harness.run();
    let world = harness.state_mut();
    world.state.on_event(
        UiEvent::Preview {
            request: 4,
            result: Err("no route".to_string()),
        },
        &mut Vec::new(),
    );
    harness.run();
    assert!(is_text_painted(
        &harness,
        "Could not fetch download information. The download can still be added."
    ));
}

#[test]
fn while_a_dialog_is_open_it_keeps_what_was_typed_takes_the_keys_and_refuses_drops() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select("lecture-recording-2026-11.mp4");
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();
    assert!(harness.state().state.accepts_drops());

    open_add(&mut harness, "https://example.com/kept");
    assert!(!harness.state().state.accepts_drops());
    // Snapshots come in meanwhile.
    for _ in 0..2 {
        let world = harness.state_mut();
        world.snapshot.limit += 1;
        let event = UiEvent::Snapshot(Arc::new(world.snapshot.clone()));
        world.state.on_event(event, &mut Vec::new());
        harness.run();
    }
    let value = harness
        .get_by_role_and_label(Role::TextInput, "URL")
        .accesskit_node()
        .value()
        .unwrap_or_default()
        .to_string();
    assert_eq!(value, "https://example.com/kept");

    // Tab leaves the fields for the buttons, and keys of the window do
    // nothing: not Ctrl+A, not Delete.
    harness.key_press(Key::Tab);
    harness.key_press(Key::Tab);
    harness.run();
    harness.state_mut().out.clear();
    harness.key_press_modifiers(Modifiers::COMMAND, Key::A);
    harness.key_press(Key::Delete);
    harness.run();
    let world = harness.state();
    assert_eq!(selected_count(&harness), 1);
    assert!(
        world
            .out
            .iter()
            .all(|output| !matches!(output, Output::Dialog(_)))
    );
    assert!(world.state.dialog.is_some());
    // A click beside the card does not close it, and Escape does.
    harness.drag_at(pos2(30.0, 300.0));
    harness.drop_at(pos2(30.0, 300.0));
    harness.run();
    assert!(harness.state().state.dialog.is_some());
    harness.key_press(Key::Escape);
    harness.run();
    assert!(harness.state().state.dialog.is_none());
    assert!(harness.state().state.accepts_drops());
}

#[test]
fn enter_that_ends_a_composition_does_not_run_the_default_button() {
    let mut world = World::new(mock());
    world.snapshot.skip_preview = true;
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();
    open_add(&mut harness, "https://example.com/a");

    // The input method composes: Enter belongs to it, before and after the commit.
    harness.event(egui::Event::Ime(egui::ImeEvent::Preedit {
        text: "にほん".to_string(),
        active_range_chars: None,
    }));
    harness.key_press(Key::Enter);
    harness.run();
    assert!(intents(harness.state()).is_empty());
    harness.event(egui::Event::Ime(egui::ImeEvent::Commit("日本".to_string())));
    harness.key_press(Key::Enter);
    harness.run();
    assert!(intents(harness.state()).is_empty());
    assert!(harness.state().state.dialog.is_some());
    // Escape of a composition does not close the dialog either.
    harness.event(egui::Event::Ime(egui::ImeEvent::Preedit {
        text: "か".to_string(),
        active_range_chars: None,
    }));
    harness.key_press(Key::Escape);
    harness.run();
    assert!(harness.state().state.dialog.is_some());
    harness.event(egui::Event::Ime(egui::ImeEvent::Commit("か".to_string())));
    harness.run();
    harness.run();

    // Once it is over, Enter is the default button again.
    harness.key_press(Key::Enter);
    harness.run();
    assert!(matches!(intents(harness.state())[..], [Intent::Add { .. }]));
}

/// Replaces the text of a field of the open dialog by `text`.
fn retype(harness: &mut Harness<'_, World>, label: &str, text: &str) {
    harness
        .get_by_role_and_label(Role::TextInput, label)
        .focus();
    harness.run();
    harness.key_press_modifiers(Modifiers::COMMAND, Key::A);
    harness
        .get_by_role_and_label(Role::TextInput, label)
        .type_text(text);
    harness.run();
}

fn field_value(harness: &Harness<'_, World>, label: &str) -> String {
    harness
        .get_by_role_and_label(Role::TextInput, label)
        .accesskit_node()
        .value()
        .unwrap_or_default()
        .to_string()
}

/// A snapshot arrives, as the core sends it after `edit` changed the data.
fn new_snapshot(
    harness: &mut Harness<'_, World>,
    edit: impl FnOnce(&mut dwso::ui::snapshot::Snapshot),
) {
    let world = harness.state_mut();
    edit(&mut world.snapshot);
    let event = UiEvent::Snapshot(Arc::new(world.snapshot.clone()));
    world.state.on_event(event, &mut Vec::new());
    harness.run();
}

fn open_dialog_with(harness: &mut Harness<'_, World>, key: Key) {
    harness.state_mut().out.clear();
    harness.key_press(key);
    harness.run();
    assert!(
        harness.state().state.dialog.is_some(),
        "{key:?} opens a dialog"
    );
}

#[test]
fn the_edit_dialog_locks_the_name_of_a_started_download_and_keeps_what_was_typed() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select(gui_fixture::ERROR_ROW);
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // The Error row has started: its name is locked and says so, and the
    // headers are listed with their values masked.
    open_dialog_with(&mut harness, Key::F2);
    assert!(is_text_painted(&harness, "Edit item"));
    assert!(is_disabled(
        &harness.get_by_role_and_label(Role::TextInput, "File name")
    ));
    assert!(is_text_painted(&harness, "Locked after the first start"));
    assert!(is_text_painted(&harness, "Other headers (read-only)"));
    assert!(is_text_painted(&harness, "Cookie"));
    assert!(is_text_painted(&harness, "<redacted>"));
    assert!(
        every_text(&harness)
            .iter()
            .all(|text| !text.contains(gui_fixture::COOKIE_SECRET))
    );
    // The values are those of the focused download.
    assert_eq!(
        field_value(&harness, "Referrer"),
        "https://example.com/watch"
    );
    harness.key_press(Key::Escape);
    harness.run();
    assert!(harness.state().state.dialog.is_none());
    assert!(intents(harness.state()).is_empty());

    // Three rows: the save path and the referrer only, with the values of the
    // focused row. A changed save path is sent for the three, and what was not
    // touched is not an edit.
    let world = harness.state_mut();
    world.select("short-film-directors-cut.mp4");
    world.toggle("family-trip-2025.mov");
    world.toggle(gui_fixture::ERROR_ROW);
    open_dialog_with(&mut harness, Key::F2);
    assert!(is_text_painted(&harness, "Edit 3 items"));
    assert!(
        harness
            .query_by_role_and_label(Role::TextInput, "File name")
            .is_none()
    );
    assert!(
        every_text(&harness)
            .iter()
            .all(|text| !text.contains("Other headers"))
    );
    retype(&mut harness, "Save path", r"archive\moved");
    click_button(&mut harness, "Save");
    let world = harness.state();
    let [Intent::EditItems(editor)] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(
        editor.targets,
        [id_of(104), id_of(105), id_of(106)],
        "in the order of the queue"
    );
    assert_eq!(
        editor.new_save_path(),
        Some(Path::new(r"archive\moved").into())
    );
    assert_eq!((editor.header_edit(), editor.new_filename()), (None, None));
    assert!(world.state.dialog.is_none());

    // The targets are those of the moment the dialog opened: a click on
    // another row does not change them, a snapshot does not change what was
    // typed, and a row that is gone when Save is pressed is left out.
    let world = harness.state_mut();
    world.select("concert-2025-live-1080p.mp4");
    world.toggle("short-film-directors-cut.mp4");
    open_dialog_with(&mut harness, Key::F2);
    retype(&mut harness, "Save path", r"archive\typed");
    harness.state_mut().select(gui_fixture::ERROR_ROW);
    new_snapshot(&mut harness, |snapshot| {
        snapshot.folders[0]
            .rows
            .retain(|row| row.name != "short-film-directors-cut.mp4");
    });
    assert_eq!(field_value(&harness, "Save path"), r"archive\typed");
    harness.state_mut().out.clear();
    click_button(&mut harness, "Save");
    let world = harness.state();
    let [Intent::EditItems(editor)] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(editor.targets, [id_of(103)]);

    // When every target is gone the dialog closes and sends nothing.
    harness.state_mut().select("lecture-recording-2026-11.mp4");
    open_dialog_with(&mut harness, Key::F2);
    new_snapshot(&mut harness, |snapshot| {
        snapshot.folders[0].rows.retain(|row| row.id != id_of(102));
    });
    assert!(harness.state().state.dialog.is_none());
    assert!(intents(harness.state()).is_empty());
}

#[test]
fn a_file_name_that_cannot_be_one_keeps_the_edit_dialog_open_and_a_valid_one_is_sent() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select("concert-2025-live-1080p.mp4");
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // A download that never started can be renamed.
    open_dialog_with(&mut harness, Key::F2);
    assert!(!is_disabled(
        &harness.get_by_role_and_label(Role::TextInput, "File name")
    ));
    retype(&mut harness, "File name", "a:b.mp4");
    click_button(&mut harness, "Save");
    assert!(harness.state().state.dialog.is_some());
    assert!(intents(harness.state()).is_empty());
    assert!(is_text_painted(
        &harness,
        "Enter a valid file name (no \\ / : * ? \" < > |, no trailing dot or space)"
    ));

    // The message goes with the next edit, and the dialog sends the name.
    retype(&mut harness, "File name", "movie.mp4");
    assert!(!is_text_painted(
        &harness,
        "Enter a valid file name (no \\ / : * ? \" < > |, no trailing dot or space)"
    ));
    harness.key_press(Key::Enter);
    harness.run();
    let world = harness.state();
    let [Intent::EditItems(editor)] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(editor.new_filename().as_deref(), Some("movie.mp4"));
    assert!(world.state.dialog.is_none());

    // A referrer with a control character is refused under its own field.
    open_dialog_with(&mut harness, Key::F2);
    retype(&mut harness, "Referrer", "https://a.example/\u{7}x");
    click_button(&mut harness, "Save");
    assert!(harness.state().state.dialog.is_some());
    assert!(is_text_painted(
        &harness,
        "Referrer must not contain control characters"
    ));
}

#[test]
fn the_delete_dialog_lists_eight_names_and_sends_the_rows_that_are_left() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select("short-film-directors-cut.mp4");
    world.toggle("family-trip-2025.mov");
    world.toggle(gui_fixture::ERROR_ROW);
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // Escape sends nothing; Delete and Enter send the selected ids in queue order.
    open_dialog_with(&mut harness, Key::Delete);
    assert!(is_text_painted(&harness, "Delete 3 downloads?"));
    assert!(is_text_painted(
        &harness,
        "They move to History. Undo (Ctrl+Z) restores them."
    ));
    assert!(is_text_painted(&harness, "family-trip-2025.mov"));
    harness.key_press(Key::Escape);
    harness.run();
    assert!(harness.state().state.dialog.is_none());
    assert!(intents(harness.state()).is_empty());
    open_dialog_with(&mut harness, Key::Delete);
    harness.key_press(Key::Enter);
    harness.run();
    let world = harness.state();
    let [Intent::Delete(targets)] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(*targets, [id_of(104), id_of(105), id_of(106)]);
    assert!(world.state.dialog.is_none());

    // A single download has its own wording.
    harness.state_mut().select("lecture-recording-2026-11.mp4");
    open_dialog_with(&mut harness, Key::Delete);
    assert!(is_text_painted(&harness, "Delete this download?"));
    assert!(is_text_painted(
        &harness,
        "It moves to History. Undo (Ctrl+Z) restores it."
    ));
    harness.key_press(Key::Escape);
    harness.run();

    // Twelve rows: eight names and the count of the others. Two of them are
    // gone when Delete is pressed, and only the ten that are left are sent.
    let rows: Vec<_> = (0..12u128)
        .map(|n| Row {
            id: Uuid::from_u128(900 + n),
            ..row(&format!("file{n:02}.bin"), DownloadStatus::Paused, 5, 100)
        })
        .collect();
    let mut world = World::new(snapshot(vec![folder("k1", "default", rows)], Vec::new()));
    world.state.show(QueueView::Folder("k1".to_string()));
    world.out.clear();
    // A window high enough for the twelve rows of 30 points under the header.
    let tall = Screen {
        height: 820.0,
        ..PAGE
    };
    let mut harness = gui_fixture::harness(world, tall, None);
    harness.run();
    harness.key_press_modifiers(Modifiers::COMMAND, Key::A);
    harness.run();
    open_dialog_with(&mut harness, Key::Delete);
    assert!(is_text_painted(&harness, "Delete 12 downloads?"));
    // The list behind the dialog has every name once; the dialog's has the first eight.
    let painted = |harness: &Harness<'_, World>, name: &str| {
        painted_text(harness)
            .iter()
            .filter(|painted| painted.text == name)
            .count()
    };
    for n in 0..12 {
        let wanted = if n < 8 { 2 } else { 1 };
        assert_eq!(painted(&harness, &format!("file{n:02}.bin")), wanted, "{n}");
    }
    assert!(is_text_painted(&harness, "and 4 more"));
    new_snapshot(&mut harness, |snapshot| {
        snapshot.folders[0]
            .rows
            .retain(|row| row.id != Uuid::from_u128(900) && row.id != Uuid::from_u128(911));
    });
    assert!(is_text_painted(&harness, "Delete 10 downloads?"));
    assert!(is_text_painted(&harness, "and 2 more"));
    harness.state_mut().out.clear();
    harness.key_press(Key::Enter);
    harness.run();
    let world = harness.state();
    let [Intent::Delete(targets)] = intents(world)[..] else {
        panic!("{:?}", world.out);
    };
    assert_eq!(targets.len(), 10);
    assert!(!targets.contains(&Uuid::from_u128(900)));

    // Every row gone: the dialog closes.
    harness.key_press_modifiers(Modifiers::COMMAND, Key::A);
    harness.run();
    open_dialog_with(&mut harness, Key::Delete);
    new_snapshot(&mut harness, |snapshot| snapshot.folders[0].rows.clear());
    assert!(harness.state().state.dialog.is_none());
}

#[test]
fn delete_all_of_a_folder_names_the_folder_and_the_count_and_deletes_the_folder() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // Music is not the folder that is shown, and holds two downloads.
    harness
        .get_by_role_and_label(Role::TreeItem, "Music")
        .click_secondary();
    harness.run();
    menu_item(&harness, "Delete all items\u{2026}").click();
    harness.run();
    assert!(is_text_painted(&harness, "Delete all items in Music?"));
    assert!(is_text_painted(
        &harness,
        "2 items move to History, including downloads that are running, which are stopped. Undo (Ctrl+Z) restores them."
    ));
    harness.key_press(Key::Escape);
    harness.run();
    assert!(intents(harness.state()).is_empty());

    harness
        .get_by_role_and_label(Role::TreeItem, "Music")
        .click_secondary();
    harness.run();
    menu_item(&harness, "Delete all items\u{2026}").click();
    harness.run();
    // The count follows the folder; the button is the default.
    new_snapshot(&mut harness, |snapshot| {
        snapshot.folders[1].rows.pop();
    });
    assert!(is_text_painted(&harness, "Delete 1 items"));
    harness.key_press(Key::Enter);
    harness.run();
    assert!(matches!(
        intents(harness.state())[..],
        [Intent::DeleteFolderTasks(id)] if id == "k2"
    ));

    // A folder that was emptied meanwhile has nothing to ask about.
    harness
        .get_by_role_and_label(Role::TreeItem, "Music")
        .click_secondary();
    harness.run();
    menu_item(&harness, "Delete all items\u{2026}").click();
    harness.run();
    new_snapshot(&mut harness, |snapshot| snapshot.folders[1].rows.clear());
    assert!(harness.state().state.dialog.is_none());
}

#[test]
fn the_shortcut_list_has_a_line_for_every_key_and_about_shows_the_version_and_the_pipe() {
    let mut world = World::new(mock());
    world.state.about = dwso::gui::view::AboutInfo {
        version: "0.1.3 (3f9c2ab)".to_string(),
        pipe: r"\\.\pipe\dwso-test".to_string(),
    };
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    open_dialog_with(&mut harness, Key::F1);
    assert!(is_text_painted(&harness, "Keyboard shortcuts"));
    let t = Translator::new("en", None);
    for shortcut in &dwso::gui::keys::SHORTCUTS {
        let text = match shortcut.command {
            // Escape also closes a dialog, which the line says.
            UiCommand::ClearSelection => "Clear selection, close a dialog".to_string(),
            command => t.t(command.label_id()),
        };
        assert!(
            is_text_painted(&harness, &shortcut.label()),
            "{:?}: the key",
            shortcut.command
        );
        assert!(
            is_text_painted(&harness, &text),
            "{:?}: its text",
            shortcut.command
        );
    }
    // The keys that move are no commands and have their lines too.
    for text in ["Tab", "Next pane", "Arrows", "Home, End", "Page Up, Down"] {
        assert!(is_text_painted(&harness, text), "{text}");
    }
    // Enter is the Close button, which is the default one.
    harness.key_press(Key::Enter);
    harness.run();
    assert!(harness.state().state.dialog.is_none());

    open_menu(&mut harness, "Help");
    menu_item(&harness, "About dwso").click();
    harness.run();
    assert!(is_text_painted(&harness, "About dwso"));
    assert!(is_text_painted(&harness, "0.1.3 (3f9c2ab)"));
    assert!(is_text_painted(&harness, r"\\.\pipe\dwso-test"));
    harness.key_press(Key::Enter);
    harness.run();
    assert!(harness.state().state.dialog.is_none());
}

/// The centre of the row of the tree that has this name.
fn tree_row(harness: &Harness<'_, World>, name: &str) -> Pos2 {
    harness
        .get_by_role_and_label(Role::TreeItem, name)
        .rect()
        .center()
}

/// The place of a drop that no folder row covers: in the toolbar.
const OUTSIDE: Pos2 = pos2(500.0, 45.0);

#[test]
fn a_drop_goes_to_the_folder_row_under_the_pointer_and_else_to_the_selected_folder() {
    use dwso::gui::view::tree::drop_folder;
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // The rectangles of the last frame place the drop.
    let (music, default, history) = (
        tree_row(&harness, "Music"),
        tree_row(&harness, "default"),
        tree_row(&harness, "History"),
    );
    let list = pos2(800.0, 300.0);
    let rows = harness.state().state.folder_rows.clone();
    assert_eq!(rows.len(), 3, "History is no target");
    assert_eq!(drop_folder(music, &rows, "k1"), "k2");
    assert_eq!(drop_folder(default, &rows, "k1"), "k3");
    for pos in [history, list, OUTSIDE] {
        assert_eq!(drop_folder(pos, &rows, "k1"), "k1", "{pos:?}");
    }

    // The feedback follows the pointer: a row outlines itself, anything else
    // outlines the list, and the status bar names the folder. A move that
    // keeps the target asks for no frame.
    fn state<'a>(harness: &'a mut Harness<'_, World>) -> &'a mut ViewState {
        &mut harness.state_mut().state
    }
    assert!(state(&mut harness).drag_over(music));
    assert!(!state(&mut harness).drag_over(music + vec2(3.0, 2.0)));
    harness.run();
    assert!(is_text_painted(&harness, "Drop to add to Music"));
    assert!(state(&mut harness).drag.as_ref().is_some_and(|t| t.on_row));
    assert!(state(&mut harness).drag_over(list));
    assert!(!state(&mut harness).drag_over(OUTSIDE));
    harness.run();
    assert!(is_text_painted(&harness, "Drop to add to Movies"));
    assert!(!is_text_painted(&harness, "Drop to add to Music"));
    assert!(state(&mut harness).drag.as_ref().is_some_and(|t| !t.on_row));

    // Leaving takes the text away.
    assert!(state(&mut harness).drag_leave());
    assert!(!state(&mut harness).drag_leave());
    harness.run();
    assert!(!is_text_painted(&harness, "Drop to add to Movies"));

    // A drop on a row registers for that folder, and the selected folder stays
    // where it is. The text goes with the drop.
    assert!(state(&mut harness).drag_over(music));
    harness.run();
    assert!(is_text_painted(&harness, "Drop to add to Music"));
    let data = Captured {
        text_w: Some(vec![b'a', 0]),
        ..Captured::default()
    };
    let mut out = Vec::new();
    state(&mut harness).drop_data(music, data.clone(), &mut out);
    let [Output::Intent(Intent::Register { input, folder })] = &out[..] else {
        panic!("{out:?}");
    };
    assert_eq!((folder.as_str(), input), ("k2", &UrlInput::Dropped(data)));
    assert_eq!(
        state(&mut harness).view,
        QueueView::Folder("k1".to_string())
    );
    assert!(state(&mut harness).drag.is_none());
    assert!(selected_folder(&out).is_empty());
    harness.run();
    assert!(!is_text_painted(&harness, "Drop to add to Music"));

    // In History a drop goes to the folder selected last, over the list, over
    // the History row and over a folder row alike except the row's own.
    harness
        .get_by_role_and_label(Role::TreeItem, "Music")
        .click();
    harness.run();
    harness
        .get_by_role_and_label(Role::TreeItem, "History")
        .click();
    harness.run();
    assert_eq!(state(&mut harness).view, QueueView::History);
    for pos in [list, history, OUTSIDE] {
        let target = state(&mut harness).drop_target(pos);
        assert_eq!(
            (target.folder.as_str(), target.on_row),
            ("k2", false),
            "{pos:?}"
        );
    }
    assert!(state(&mut harness).drag_over(list));
    harness.run();
    assert!(is_text_painted(&harness, "Drop to add to Music"));
    let target = state(&mut harness).drop_target(default);
    assert_eq!((target.folder.as_str(), target.on_row), ("k3", true));
}

#[test]
fn a_row_that_is_scrolled_out_of_the_tree_is_no_target() {
    use dwso::gui::view::tree::drop_folder;
    let folders: Vec<_> = (0..40)
        .map(|n| folder(&format!("f{n:02}"), &format!("folder{n:02}"), Vec::new()))
        .collect();
    let mut world = World::new(snapshot(folders, Vec::new()));
    world.state.show(QueueView::Folder("f00".to_string()));
    world.out.clear();
    let screen = Screen {
        width: 720.0,
        height: 512.0,
        scale: 1.0,
    };
    let mut harness = harness(world, screen, None);
    harness.run();
    let first = tree_row(&harness, "folder00");
    assert_eq!(
        drop_folder(first, &harness.state().state.folder_rows, "f05"),
        "f00"
    );

    // Scrolled down by five rows: the place of the first row now shows the
    // sixth, and the first row, which is above the tree, is no target.
    harness.hover_at(pos2(60.0, 200.0));
    harness.event(egui::Event::MouseWheel {
        unit: egui::MouseWheelUnit::Point,
        delta: vec2(0.0, -150.0),
        phase: egui::TouchPhase::Move,
        source: egui::MouseWheelSource::Wheel,
        modifiers: Modifiers::NONE,
    });
    // The tooltip of the row under the pointer keeps asking for frames.
    harness.run_steps(10);
    let rows = harness.state().state.folder_rows.clone();
    assert_eq!(drop_folder(first, &rows, "f39"), "f05");
    let above = tree_row(&harness, "folder00");
    assert!(
        above.y < first.y - 50.0,
        "the first row moved up: {above:?}"
    );
    assert_eq!(drop_folder(above, &rows, "f39"), "f39");
    assert!(
        rows.iter()
            .all(|(rect, id)| id != "f00" && rect.height() > 0.0)
    );
}

#[test]
fn ctrl_v_outside_a_text_field_asks_for_a_paste_and_in_the_search_field_it_does_not() {
    let mut world = World::new(mock());
    world.state.show(QueueView::Folder("k1".to_string()));
    world.out.clear();
    let mut harness = harness(world, PAGE, None);
    harness.run();
    harness.key_press_modifiers(Modifiers::COMMAND, Key::V);
    harness.run();
    let pastes = |harness: &Harness<'_, World>| {
        harness
            .state()
            .out
            .iter()
            .filter(|output| matches!(output, Output::Paste))
            .count()
    };
    assert_eq!(pastes(&harness), 1);

    // The search field of History takes the key as text, not as a command.
    harness.state_mut().out.clear();
    harness
        .get_by_role_and_label(Role::TreeItem, "History")
        .click();
    harness.run();
    harness.get_by_label("Search history").click();
    harness.run();
    harness.key_press_modifiers(Modifiers::COMMAND, Key::V);
    harness.run();
    assert_eq!(pastes(&harness), 0);
}

/// A window of the `ask` setting with `running` downloads in flight and one
/// that is paused.
fn ask_world(running: usize) -> World {
    let mut rows: Vec<Row> = (0..running)
        .map(|n| row(&format!("busy{n}.bin"), DownloadStatus::Downloading, 5, 100))
        .collect();
    rows.push(row("idle.bin", DownloadStatus::Paused, 5, 100));
    let mut world =
        World::new(snapshot(vec![folder("k1", "default", rows)], Vec::new())).with_gui(Gui {
            on_close: "ask".to_string(),
            ..Gui::default()
        });
    world.state.show(QueueView::Folder("k1".to_string()));
    world.out.clear();
    world
}

fn close_request(harness: &mut Harness<'_, World>, source: CloseSource) -> CloseAction {
    let world = harness.state_mut();
    let action = world.state.request_close(source, &world.snapshot, false);
    harness.run();
    action
}

#[test]
fn closing_with_ask_asks_while_downloads_run_and_cancel_is_the_default() {
    // One download has a text of its own.
    let mut one = harness(ask_world(1), PAGE, None);
    one.run();
    close_request(&mut one, CloseSource::WindowButton);
    assert!(is_text_painted(
        &one,
        "1 download is running. It stops, and is paused at the next start."
    ));

    let mut harness = harness(ask_world(2), PAGE, None);
    harness.run();

    assert_eq!(
        close_request(&mut harness, CloseSource::WindowButton),
        CloseAction::Ask
    );
    assert!(is_text_painted(&harness, "Quit dwso?"));
    assert!(is_text_painted(
        &harness,
        "2 downloads are running. They stop, and are paused at the next start."
    ));
    assert!(!harness.state().state.accepts_drops());
    // A second click on the close button, or File > Quit, answers nothing.
    for source in [CloseSource::WindowButton, CloseSource::QuitCommand] {
        assert_eq!(close_request(&mut harness, source), CloseAction::Ask);
        assert!(harness.state().state.closing.is_some());
    }
    // Enter is Cancel: the window stays, and nothing is sent.
    harness.key_press(Key::Enter);
    harness.run();
    let world = harness.state();
    assert!(world.state.closing.is_none() && world.state.dialog.is_none());
    assert!(world.out.is_empty(), "{:?}", world.out);
    assert!(world.state.accepts_drops());

    // Quit sends the request to the controller, which answers it like the
    // pipe's.
    close_request(&mut harness, CloseSource::WindowButton);
    click_button(&mut harness, "Quit");
    let world = harness.state();
    assert!(
        matches!(intents(world)[..], [Intent::Quit]),
        "{:?}",
        world.out
    );
    assert!(world.state.closing.is_none());

    // Escape and the close button are Cancel too.
    harness.state_mut().out.clear();
    close_request(&mut harness, CloseSource::QuitCommand);
    harness.key_press(Key::Escape);
    harness.run();
    assert!(harness.state().state.closing.is_none());
    close_request(&mut harness, CloseSource::QuitCommand);
    click_button(&mut harness, "Close");
    assert!(harness.state().state.closing.is_none());
    assert!(harness.state().out.is_empty());
}

#[test]
fn closing_with_ask_quits_at_once_when_nothing_runs_and_exit_always_quits() {
    let mut harness = harness(ask_world(0), PAGE, None);
    harness.run();
    assert_eq!(
        close_request(&mut harness, CloseSource::WindowButton),
        CloseAction::Quit
    );
    assert!(harness.state().state.closing.is_none());

    let mut harness = self::harness(
        World::new(snapshot(
            vec![folder(
                "k1",
                "default",
                vec![row("busy.bin", DownloadStatus::Downloading, 5, 100)],
            )],
            Vec::new(),
        )),
        PAGE,
        None,
    );
    harness.run();
    assert_eq!(
        close_request(&mut harness, CloseSource::WindowButton),
        CloseAction::Quit
    );
}

#[test]
fn the_question_is_the_only_dialog_that_reads_keys_and_a_quit_from_the_pipe_ends_everything() {
    use dwso::gui::dialogs::{Dialog, Shortcuts};
    let mut harness = harness(ask_world(1), PAGE, None);
    harness.run();
    harness.state_mut().state.dialog = Some(Dialog::Shortcuts(Shortcuts));
    harness.run();
    assert!(is_text_painted(&harness, "Keyboard shortcuts"));

    // The question opens over the dialog. Enter answers the question, and the
    // dialog that is still there does not take it.
    assert_eq!(
        close_request(&mut harness, CloseSource::WindowButton),
        CloseAction::Ask
    );
    assert!(!is_text_painted(&harness, "Keyboard shortcuts"));
    harness.key_press(Key::Enter);
    harness.run();
    let state = &harness.state().state;
    assert!(state.closing.is_none() && state.dialog.is_some());
    assert!(is_text_painted(&harness, "Keyboard shortcuts"));

    // A quit from the pipe or the tray does not wait for an answer.
    close_request(&mut harness, CloseSource::QuitCommand);
    for source in [CloseSource::Pipe, CloseSource::Tray] {
        assert_eq!(close_request(&mut harness, source), CloseAction::Quit);
    }
}

#[test]
fn file_quit_and_ctrl_q_ask_the_window_and_send_nothing_themselves() {
    let mut harness = harness(ask_world(1), PAGE, None);
    harness.run();
    harness.key_press_modifiers(Modifiers::COMMAND, Key::Q);
    harness.run();
    let world = harness.state();
    assert!(
        matches!(world.out[..], [Output::CloseRequested]),
        "{:?}",
        world.out
    );

    harness.state_mut().out.clear();
    open_menu(&mut harness, "File");
    menu_item(&harness, "Quit").click();
    harness.run();
    let world = harness.state();
    assert!(
        matches!(world.out[..], [Output::CloseRequested]),
        "{:?}",
        world.out
    );
}

/// Draws `docs/images/main-window.png`, the image in the README.
/// Run it with `cargo test --test gui_view -- --ignored readme_image`.
#[test]
#[ignore = "overwrites the image in the README"]
fn readme_image() {
    const SELECTED: &str = "documentary-s01e03-2160p.mkv";
    let mut data = mock();
    // The mock's first name is Japanese and too long for its column, which a
    // reader of the English README would take for a defect.
    data.folders[0].rows[0].name = "open-lecture-2026-spring.mp4".to_string();
    let mut world = World::new(data).with_gui(Gui {
        theme: "light".to_string(),
        ..Gui::default()
    });
    world.state.show(QueueView::Folder("k1".to_string()));
    world.select(SELECTED);

    let mut task = (**world.snapshot.focused.as_ref().expect("a focused task")).clone();
    let url = format!("https://cdn.example.com/videos/{SELECTED}");
    task.url.clone_from(&url);
    task.save_path = r"\\example-nas\media\Movies".into();
    task.set_header("Referer", "https://example.com/watch");
    let size = task.size.expect("the mock gives a size");
    task.logs = [
        (4, "Download task created in folder 'Movies'".to_string()),
        (6, format!("Starting download: {url}")),
        (6, format!("Server info: size={size} bytes, resume=true")),
        (6, format!("Filename from server: {SELECTED}")),
        (6, "Starting fresh download".to_string()),
    ]
    .into_iter()
    .map(|(second, text)| gui_fixture::log_line(LogLevel::Info, (14, 2, second), &text))
    .collect();
    // Without a start time the details show it as waiting for a slot.
    task.started_at = Some(task.logs[1].timestamp);
    world.snapshot.focused = Some(Arc::new(task));

    let renderer = OffscreenRenderer::new().expect("the off-screen test needs a DX12 adapter");
    let screen = Screen { scale: 2.0, ..PAGE };
    let mut harness = harness(world, screen, Some(renderer.clone()));
    harness.run();
    let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../docs/images/main-window.png");
    std::fs::create_dir_all(path.parent().expect("a directory")).expect("create the directory");
    renderer
        .draw(&harness)
        .expect("draw")
        .save_png(&path)
        .expect("write the image");
}

/// Renders the states of `main.html` that the view draws to
/// `target/gui-shots/<name of the mock's image>.png`, at the mock's size and
/// at two pixels per point, for a person to put next to `target/mock-shots`.
/// Run it with `cargo test --test gui_view -- --ignored screens`.
#[test]
#[ignore = "writes images for a person to look at"]
fn screens() {
    let renderer = OffscreenRenderer::new().expect("the off-screen test needs a DX12 adapter");
    let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../target/gui-shots");
    let screen = Screen { scale: 2.0, ..PAGE };

    let shoot = |name: &str, theme: &str, density: &str, view: &str, lower: &str, extra: &str| {
        // `DWSO_SHOTS=menu` draws only the states whose name has that text.
        if std::env::var("DWSO_SHOTS").is_ok_and(|only| !name.contains(&only)) {
            return;
        }
        let snapshot = if view == "empty" {
            mock_empty()
        } else {
            mock()
        };
        let mut world = World::new(snapshot).with_gui(Gui {
            theme: theme.to_string(),
            density: density.to_string(),
            ..Gui::default()
        });
        world.state.show(match view {
            "history" => QueueView::History,
            "empty" => QueueView::Folder("k3".to_string()),
            _ => QueueView::Folder("k1".to_string()),
        });
        match (view, extra) {
            ("history", _) => world.select(gui_fixture::FIRST_HISTORY_ROW),
            ("folder", "many" | "dialog-edit-many" | "dialog-delete") => {
                // The three rows that the mock selects in its dialogs for several
                // items; the last one clicked has the focus ring.
                world.select("short-film-directors-cut.mp4");
                world.toggle("family-trip-2025.mov");
                world.toggle("sample-video-4k.mkv");
            }
            ("folder", _) => world.select(gui_fixture::ERROR_ROW),
            _ => {}
        }
        match extra {
            "notice-info" => {
                world.state.notice = Some(Notice::Added {
                    folder: "Movies".to_string(),
                    summary: AddSummary {
                        added: 2,
                        ..AddSummary::default()
                    },
                    skipped_files: 0,
                    too_large: 0,
                });
            }
            "notice-error" => world.state.notice = Some(Notice::Skipped(2)),
            // A drag over the Music row, and one over the list.
            "drag-row" | "drag-list" => {
                let on_row = extra == "drag-row";
                world.state.drag = Some(dwso::gui::view::DropTarget {
                    folder: if on_row { "k2" } else { "k1" }.to_string(),
                    on_row,
                });
            }
            // The menus, opened where the mock opens them: the context menus at
            // the pointer of its page.
            menu if menu.starts_with("menu-") => {
                use dwso::gui::view::menu::{Bar, Menu};
                // The positions that `main.html` writes, in the sizes of the density.
                let look = sizes(density);
                let above_list = look.menu_bar_height + look.toolbar_height + look.header_height;
                let row_menu = pos2(
                    look.tree_width + 6.0 * 16.0,
                    above_list + look.summary_height + look.row_height * 6.5,
                );
                world.state.menu = Some(match menu {
                    "menu-file" => Menu::bar(Bar::File),
                    "menu-edit" => Menu::bar(Bar::Edit),
                    "menu-view" => Menu::bar(Bar::View),
                    "menu-run" => Menu::bar(Bar::Run),
                    "menu-help" => Menu::bar(Bar::Help),
                    "menu-row" => Menu::row(row_menu, id_of(106)).with_submenu(),
                    "menu-folder" => {
                        Menu::folder(pos2(4.0 * 16.0, above_list + look.row_height * 0.5), "k1")
                    }
                    _ => Menu::history(pos2(4.0 * 16.0, above_list + look.row_height * 4.5)),
                });
            }
            // The dialogs of an edit, a delete, the shortcuts and the version.
            // The mock's edit dialogs have no field focused.
            "dialog-edit"
            | "dialog-edit-many"
            | "dialog-delete"
            | "dialog-delete-folder-tasks"
            | "dialog-shortcuts"
            | "dialog-about" => {
                use dwso::gui::dialogs::{About, Delete, DeleteAll, Dialog, Edit, Shortcuts};
                let rows = rows_of(&world.snapshot, &world.state.view);
                let targets = world.state.selection.targets(rows);
                let selected: Vec<&Row> = rows
                    .iter()
                    .filter(|row| world.state.selection.contains(row.id))
                    .collect();
                let dialog = match extra {
                    "dialog-edit" | "dialog-edit-many" => {
                        let task = world.snapshot.focused.as_deref().expect("a focused task");
                        Dialog::Edit(Edit::unfocused(ItemEditorState::from_task(task, targets)))
                    }
                    "dialog-delete" => Dialog::Delete(Delete::open(&selected)),
                    "dialog-delete-folder-tasks" => {
                        Dialog::DeleteAll(DeleteAll::open("k1".to_string()))
                    }
                    "dialog-shortcuts" => Dialog::Shortcuts(Shortcuts),
                    _ => Dialog::About(About::open(
                        "0.1.3 (3f9c2ab)".to_string(),
                        r"\\.\pipe\dwso-8c41a07de3b295f6".to_string(),
                    )),
                };
                world.state.dialog = Some(dialog);
            }
            // The question before the window ends; the mock has three downloads
            // running.
            "dialog-close-ask" => world.state.closing = Some(dwso::gui::dialogs::Close),
            // The Add dialog, with the text that the mock types into it.
            dialog if dialog.starts_with("dialog-") => {
                use dwso::gui::dialogs::{Add, Dialog};
                let url = match dialog {
                    "dialog-add" | "dialog-add-focus" => {
                        "https://cdn.example.com/files/archive-2026.zip"
                    }
                    "dialog-add-error" => "https://cdn.example.com/files/a[5-1].zip",
                    "dialog-add-range" => "https://cdn.example.com/files/part[1-10].zip",
                    _ => {
                        "https://download.example.com/releases/2025/11/stable/windows/x64/installer/Blender-4.5.2-windows-x64.msi?session=9f3b2c71d0a4"
                    }
                };
                let (folder, name) = ("k1".to_string(), "Movies".to_string());
                // The mock's dialog has no field focused; the focused one is
                // what a dialog that was just opened looks like.
                let add = if dialog == "dialog-add-focus" {
                    Add::open(folder, name)
                } else {
                    Add::prefilled(folder, name, url, "")
                };
                world.state.dialog = Some(Dialog::Add(add));
            }
            // An error whose advice wraps in the details, and a Japanese error
            // text without a status.
            "error-401" | "error-ja" | "small-error-401" | "small-error-ja" => {
                let mut task = (**world.snapshot.focused.as_ref().unwrap()).clone();
                if extra.ends_with("401") {
                    task.last_status_code = Some(401);
                } else {
                    world.snapshot.translator = Arc::new(Translator::new("ja", None));
                    task.last_status_code = None;
                    task.error_message = Some(
                        "指定されたパスが見つかりません。保存先のフォルダが存在するか、書き込みの権限があるかを確認してください。 (os error 3)"
                            .to_string(),
                    );
                }
                world.snapshot.focused = Some(Arc::new(task));
            }
            "small-ja" | "page-ja" => {
                world.snapshot.translator = Arc::new(Translator::new("ja", None));
                world.state.notice = Some(Notice::Failed(CommandError::FolderNotFound {
                    folder: "とても長い名前のフォルダ ".repeat(8),
                }));
            }
            _ => {}
        }
        world.state.panes.details = matches!(lower, "shown" | "details");
        world.state.panes.log = matches!(lower, "shown" | "log");
        let screen = if extra.starts_with("small") {
            Screen {
                width: 720.0,
                height: 512.0,
                ..screen
            }
        } else {
            screen
        };
        let mut harness = harness(world, screen, Some(renderer.clone()));
        harness.run();
        if extra.starts_with("dialog-preview") {
            // Enter asks for the preview; the answer is the mock's.
            harness.key_press(Key::Enter);
            harness.run();
            let result = match extra {
                "dialog-preview" => Some(Ok(gui_fixture::mock_download_info())),
                "dialog-preview-failed" => Some(Err("no route".to_string())),
                _ => None,
            };
            if let Some(result) = result {
                let event = UiEvent::Preview { request: 1, result };
                harness.state_mut().state.on_event(event, &mut Vec::new());
                harness.run();
            }
        }
        if extra == "dialog-add-error" {
            harness.key_press(Key::Enter);
            harness.run();
        }
        if matches!(extra, "hover" | "press") {
            // The pointer on the second row, pressed or not.
            let over = harness
                .get_by_role_and_label(Role::ListBoxOption, "documentary-s01e03-2160p.mkv")
                .rect()
                .center();
            harness.hover_at(over);
            harness.run();
            if extra == "press" {
                harness.drag_at(over);
                harness.run();
            }
        }
        let image = renderer.draw(&harness).expect("draw");
        assert_eq!(
            (image.width as f32, image.height as f32),
            (screen.width * 2.0, screen.height * 2.0)
        );
        image
            .save_png(&dir.join(format!("main__{name}.png")))
            .expect("write the image");
    };
    for theme in ["dark", "light"] {
        let states = [
            (
                format!("theme-{theme}"),
                "comfortable",
                "folder",
                "shown",
                "",
            ),
            (
                format!("theme-{theme}_density-compact"),
                "compact",
                "folder",
                "shown",
                "",
            ),
            (
                format!("theme-{theme}_view-history"),
                "comfortable",
                "history",
                "shown",
                "",
            ),
            (
                format!("theme-{theme}_view-empty"),
                "comfortable",
                "empty",
                "shown",
                "",
            ),
            (
                format!("theme-{theme}_lower-details"),
                "comfortable",
                "folder",
                "details",
                "",
            ),
            (
                format!("theme-{theme}_lower-log"),
                "comfortable",
                "folder",
                "log",
                "",
            ),
            (
                format!("theme-{theme}_lower-hidden"),
                "comfortable",
                "folder",
                "hidden",
                "",
            ),
            (
                format!("theme-{theme}_notice-info"),
                "comfortable",
                "folder",
                "shown",
                "notice-info",
            ),
            (
                format!("theme-{theme}_notice-error"),
                "comfortable",
                "folder",
                "shown",
                "notice-error",
            ),
            (
                format!("theme-{theme}_menu-file"),
                "comfortable",
                "folder",
                "shown",
                "menu-file",
            ),
            (
                format!("theme-{theme}_menu-edit"),
                "comfortable",
                "folder",
                "shown",
                "menu-edit",
            ),
            (
                format!("theme-{theme}_menu-view"),
                "comfortable",
                "folder",
                "shown",
                "menu-view",
            ),
            (
                format!("theme-{theme}_menu-run"),
                "comfortable",
                "folder",
                "shown",
                "menu-run",
            ),
            (
                format!("theme-{theme}_menu-help"),
                "comfortable",
                "folder",
                "shown",
                "menu-help",
            ),
            (
                format!("theme-{theme}_menu-row"),
                "comfortable",
                "folder",
                "shown",
                "menu-row",
            ),
            (
                format!("theme-{theme}_menu-folder"),
                "comfortable",
                "folder",
                "shown",
                "menu-folder",
            ),
            (
                format!("theme-{theme}_menu-history"),
                "comfortable",
                "folder",
                "shown",
                "menu-history",
            ),
            (
                format!("theme-{theme}_dialog-add"),
                "comfortable",
                "folder",
                "shown",
                "dialog-add",
            ),
            (
                format!("theme-{theme}_dialog-add-range"),
                "comfortable",
                "folder",
                "shown",
                "dialog-add-range",
            ),
            (
                format!("theme-{theme}_dialog-preview"),
                "comfortable",
                "folder",
                "shown",
                "dialog-preview",
            ),
            (
                format!("theme-{theme}_dialog-preview-loading"),
                "comfortable",
                "folder",
                "shown",
                "dialog-preview-loading",
            ),
            (
                format!("theme-{theme}_dialog-preview-failed"),
                "comfortable",
                "folder",
                "shown",
                "dialog-preview-failed",
            ),
            (
                format!("theme-{theme}_dialog-add-focus"),
                "comfortable",
                "folder",
                "shown",
                "dialog-add-focus",
            ),
            (
                format!("theme-{theme}_dialog-add-error"),
                "comfortable",
                "folder",
                "shown",
                "dialog-add-error",
            ),
            (
                format!("theme-{theme}_dialog-edit"),
                "comfortable",
                "folder",
                "shown",
                "dialog-edit",
            ),
            (
                format!("theme-{theme}_dialog-edit-many"),
                "comfortable",
                "folder",
                "shown",
                "dialog-edit-many",
            ),
            (
                format!("theme-{theme}_dialog-delete"),
                "comfortable",
                "folder",
                "shown",
                "dialog-delete",
            ),
            (
                format!("theme-{theme}_dialog-delete-folder-tasks"),
                "comfortable",
                "folder",
                "shown",
                "dialog-delete-folder-tasks",
            ),
            (
                format!("theme-{theme}_dialog-close-ask"),
                "comfortable",
                "folder",
                "shown",
                "dialog-close-ask",
            ),
            (
                format!("theme-{theme}_dialog-shortcuts"),
                "comfortable",
                "folder",
                "shown",
                "dialog-shortcuts",
            ),
            (
                format!("theme-{theme}_dialog-about"),
                "comfortable",
                "folder",
                "shown",
                "dialog-about",
            ),
            (
                format!("theme-{theme}_drag-row"),
                "comfortable",
                "folder",
                "shown",
                "drag-row",
            ),
            (
                format!("theme-{theme}_drag-list"),
                "comfortable",
                "folder",
                "shown",
                "drag-list",
            ),
            // Not images of the mock: three rows selected, a row under the pointer
            // and pressed, and the smallest window.
            (
                format!("theme-{theme}_selection-many"),
                "comfortable",
                "folder",
                "shown",
                "many",
            ),
            (
                format!("theme-{theme}_row-hover"),
                "comfortable",
                "folder",
                "shown",
                "hover",
            ),
            (
                format!("theme-{theme}_row-press"),
                "comfortable",
                "folder",
                "shown",
                "press",
            ),
            (
                format!("theme-{theme}_size-720x512"),
                "comfortable",
                "folder",
                "shown",
                "small",
            ),
            (
                format!("theme-{theme}_size-720x512-ja"),
                "comfortable",
                "folder",
                "shown",
                "small-ja",
            ),
            (
                format!("theme-{theme}_ja"),
                "comfortable",
                "folder",
                "shown",
                "page-ja",
            ),
            (
                format!("theme-{theme}_ja_density-compact"),
                "compact",
                "folder",
                "shown",
                "page-ja",
            ),
            (
                format!("theme-{theme}_view-history_density-compact"),
                "compact",
                "history",
                "shown",
                "",
            ),
            (
                format!("theme-{theme}_error-401"),
                "comfortable",
                "folder",
                "shown",
                "error-401",
            ),
            (
                format!("theme-{theme}_error-401_density-compact"),
                "compact",
                "folder",
                "shown",
                "error-401",
            ),
            (
                format!("theme-{theme}_error-ja"),
                "comfortable",
                "folder",
                "shown",
                "error-ja",
            ),
            (
                format!("theme-{theme}_size-720x512_error-401"),
                "comfortable",
                "folder",
                "shown",
                "small-error-401",
            ),
            (
                format!("theme-{theme}_size-720x512_error-ja_density-compact"),
                "compact",
                "folder",
                "shown",
                "small-error-ja",
            ),
            // The denser density, in the states that its paddings change most.
            (
                format!("theme-{theme}_menu-row_density-compact"),
                "compact",
                "folder",
                "shown",
                "menu-row",
            ),
            (
                format!("theme-{theme}_menu-edit_density-compact"),
                "compact",
                "folder",
                "shown",
                "menu-edit",
            ),
            (
                format!("theme-{theme}_dialog-add_density-compact"),
                "compact",
                "folder",
                "shown",
                "dialog-add",
            ),
            (
                format!("theme-{theme}_size-720x512_density-compact"),
                "compact",
                "folder",
                "shown",
                "small",
            ),
            (
                format!("theme-{theme}_size-720x512-ja_density-compact"),
                "compact",
                "folder",
                "shown",
                "small-ja",
            ),
        ];
        for (name, density, view, lower, extra) in &states {
            shoot(name, theme, density, view, lower, extra);
        }
    }
}

/// How a menu is opened for the cases of the test below.
#[derive(Clone, Copy)]
enum Opened {
    /// A menu of the bar, by its name.
    Bar(&'static str),
    /// The menu of the row that is selected.
    Row,
    /// The menu of the folder Music in the tree.
    Folder,
}

#[test]
fn one_enter_on_a_menu_item_opens_its_dialog_and_the_next_enter_answers_it() {
    use Opened::{Bar, Folder, Row};
    // The menu, the item, and what the second Enter does: an intent, or the
    // dialog closing.
    #[allow(clippy::type_complexity)]
    let cases: [(Opened, &str, fn(&World) -> bool); 8] = [
        (Bar("File"), "Add download", |world| {
            // An empty URL is a problem and keeps the dialog open.
            world.state.dialog.is_some() && intents(world).is_empty()
        }),
        (Bar("Edit"), "Edit", |world| {
            matches!(intents(world)[..], [Intent::EditItems(_)])
        }),
        (Bar("Edit"), "Delete", |world| {
            matches!(intents(world)[..], [Intent::Delete(_)])
        }),
        (Bar("Help"), "Keyboard shortcuts", |world| {
            world.state.dialog.is_none()
        }),
        (Bar("Help"), "About dwso", |world| {
            world.state.dialog.is_none()
        }),
        (Row, "Edit", |world| {
            matches!(intents(world)[..], [Intent::EditItems(_)])
        }),
        (Row, "Delete", |world| {
            matches!(intents(world)[..], [Intent::Delete(_)])
        }),
        (Folder, "Delete all items\u{2026}", |world| {
            matches!(intents(world)[..], [Intent::DeleteFolderTasks(_)])
        }),
    ];
    for (opened, item, second) in cases {
        let mut world = World::new(mock());
        world.state.show(QueueView::Folder("k1".to_string()));
        world.select(gui_fixture::ERROR_ROW);
        world.out.clear();
        let mut harness = harness(world, PAGE, None);
        harness.run();
        match opened {
            Bar(name) => open_menu(&mut harness, name),
            Row => {
                harness
                    .get_by_role_and_label(Role::ListBoxOption, gui_fixture::ERROR_ROW)
                    .click_secondary();
                harness.run();
            }
            Folder => {
                harness
                    .get_by_role_and_label(Role::TreeItem, "Music")
                    .click_secondary();
                harness.run();
            }
        }
        // The item is under the pointer, so it is the one that Enter runs.
        // A command that opens a dialog has an ellipsis in its label.
        {
            let mut nodes = harness.query_all_by_role(Role::MenuItem);
            let node = nodes
                .rfind(|node| {
                    node.accesskit_node().label().is_some_and(|label| {
                        label.trim_end_matches('\u{2026}') == item.trim_end_matches('\u{2026}')
                    })
                })
                .unwrap_or_else(|| panic!("no menu item {item}"));
            node.hover();
        }
        harness.run();
        harness.state_mut().out.clear();
        harness.key_press(Key::Enter);
        harness.run();
        let world = harness.state();
        assert!(world.state.menu.is_none(), "{item}: the menu stays");
        assert!(
            world.state.dialog.is_some(),
            "{item}: the dialog was answered by the Enter that opened it"
        );
        assert!(
            intents(world).is_empty(),
            "{item}: the Enter that opened the dialog answered it: {:?}",
            world.out
        );
        harness.key_press(Key::Enter);
        harness.run();
        assert!(second(harness.state()), "{item}: the next Enter");
    }
}
