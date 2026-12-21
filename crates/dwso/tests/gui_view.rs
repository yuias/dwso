//! The view drawn without a window: egui_kittest runs the frame function, and
//! the off-screen renderer draws it to pixels.
#![cfg(windows)]

mod gui_fixture;
mod offscreen;

use dwso::app::config::Gui;
use dwso::download::task::{DownloadStatus, DownloadTask, LogLevel};
use dwso::gui::icons::Icon;
use dwso::gui::parts;
use dwso::gui::style::LookState;
use dwso::gui::style::tokens::{DARK, Sizes};
use dwso::gui::view::layout::{Panes, Regions, regions};
use dwso::gui::view::list::{self, Columns};
use dwso::gui::view::{Output, ViewState};
use dwso::ui::intent::{Intent, UiEvent};
use dwso::ui::queue_view::QueueView;
use egui::{Id, Modifiers, Pos2, Rect, Role, pos2, vec2};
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
    // out by hand: 28, 36 and 24 high bars, a tree of 200, a lower area of 200.
    let compact = regions(window(1120.0, 700.0), &Panes::default(), &sizes("compact"));
    assert_eq!(compact.menu_bar, rect(0.0, 0.0, 1120.0, 28.0));
    assert_eq!(compact.toolbar, rect(0.0, 28.0, 1120.0, 64.0));
    assert_eq!(compact.tree, rect(0.0, 64.0, 200.0, 676.0));
    assert_eq!(compact.tree_splitter, rect(200.0, 64.0, 201.0, 676.0));
    assert_eq!(compact.summary, rect(201.0, 64.0, 1120.0, 88.0));
    assert_eq!(compact.list, rect(201.0, 88.0, 1120.0, 475.0));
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

    // Comfortable: 32, 40 and 28 high bars, a summary of 28, a lower area of 236.
    let comfortable = regions(
        window(1120.0, 700.0),
        &Panes::default(),
        &sizes("comfortable"),
    );
    assert_eq!(comfortable.menu_bar, rect(0.0, 0.0, 1120.0, 32.0));
    assert_eq!(comfortable.toolbar, rect(0.0, 32.0, 1120.0, 72.0));
    assert_eq!(comfortable.tree, rect(0.0, 72.0, 200.0, 672.0));
    assert_eq!(comfortable.summary, rect(201.0, 72.0, 1120.0, 100.0));
    assert_eq!(comfortable.list, rect(201.0, 100.0, 1120.0, 435.0));
    assert_eq!(comfortable.lower, Some(rect(201.0, 436.0, 1120.0, 672.0)));
    assert_eq!(comfortable.status_bar, rect(0.0, 672.0, 1120.0, 700.0));
}

#[test]
fn the_four_values_of_lower_give_the_described_regions() {
    let sizes = sizes("compact");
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
    assert_eq!(hidden.list, rect(201.0, 88.0, 1120.0, 676.0));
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
            let regions = regions(window(720.0, 480.0), &panes, &sizes);
            for region in all(&regions) {
                assert!(
                    region.width() >= 0.0 && region.height() >= 0.0,
                    "{density} {details} {log}: {region:?}"
                );
            }
            let rows = (regions.list.height() - sizes.header_height) / sizes.row_height;
            assert!(rows >= 5.0, "{density} {details} {log}: {rows} rows");
            // Nothing sticks out of the window.
            assert!(window(720.0, 480.0).contains_rect(regions.list));
        }
    }
    // A pane that was dragged far is held back the same way.
    let panes = Panes {
        tree_width: 5000.0,
        lower_height: Some(5000.0),
        details_share: 0.99,
        ..Panes::default()
    };
    let compact = sizes("compact");
    let regions = regions(window(720.0, 480.0), &panes, &compact);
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

    // The rows of the folder, with the height and the width of the mock.
    let movies = harness.get_by_role_and_label(Role::TreeItem, "Movies");
    assert_eq!(movies.rect().size(), vec2(200.0, 22.0));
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
    // The number of queued items at the right edge of each row, 6 points
    // inside it (the text is placed on a whole pixel, so within half a point);
    // History counts its own list.
    let counts = |harness: &Harness<'_, World>| -> Vec<String> {
        painted_text(harness)
            .into_iter()
            .filter(|text| (text.rect.right() - 194.0).abs() <= 0.5 && text.rect.left() < 194.0)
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
    assert_eq!(harness.state().state.panes.tree_width, 240.0);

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
    let shown = regions(window(1120.0, 700.0), &panes, &sizes("compact"));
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
    // The rows are 22 points high, under the header of 24.
    assert_eq!(row(&harness, "documentary-s01e03-2160p.mkv").height(), 22.0);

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
    // The list is 387 points high: 24 for the header, and 22 for each row.
    assert!((15..100).contains(&drawn), "{drawn} rows are drawn");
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
            .find(|(rect, _)| (rect.center().y - y).abs() < 1.0 && rect.center().x < 230.0)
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
    // Sizes of different length end at the same place: 6 points inside the
    // column, which ends 560 - 80 points left of the right edge.
    let size_right = 1120.0 - (80.0 + 80.0 + 120.0 + 72.0 + 72.0 + 80.0 + 56.0) + 80.0 - 6.0;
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
        assert!(rect.right() <= 1120.0 - 6.0 + 0.5, "{text}");
    }
}

#[test]
fn the_edge_of_a_column_is_dragged_and_the_name_keeps_its_minimum() {
    // The name takes what the others leave, and not less than 160.
    let columns = Columns::default();
    let wide = columns.layout(919.0);
    assert_eq!(wide, [359.0, 80.0, 80.0, 120.0, 72.0, 72.0, 80.0, 56.0]);
    assert_eq!(columns.layout(300.0)[0], 160.0);
    let fixed = Columns {
        name: Some(10.0),
        ..Columns::default()
    };
    assert_eq!(fixed.layout(919.0)[0], 160.0);
    let narrow = Columns {
        widths: [10.0; 7],
        ..Columns::default()
    };
    assert_eq!(narrow.layout(919.0)[1..], [56.0; 7]);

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
    assert_eq!(harness.state().state.columns.widths[0], 100.0);
    drag(&mut harness, "Name", -30.0);
    assert_eq!(
        harness.state().state.columns.name,
        Some(359.0 - 20.0 - 30.0)
    );
    // The other columns did not move.
    let sizes = harness.state().state.columns.layout(919.0);
    assert_eq!(sizes[2..], columns.layout(919.0)[2..]);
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
        height: 480.0,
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
    assert_eq!(left(&harness, "Folders"), 6.0);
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
fn a_cookie_value_is_in_no_drawn_text_tooltip_or_name() {
    let mut world = world_with_task(|task| {
        task.set_header("Authorization", "Bearer 5c1e0d9a77b3");
        // A header that is long enough to be cut, so that it has a tooltip.
        task.set_header("X-Api-Key", &"k".repeat(400));
    });
    world.state.panes.log = false;
    let mut harness = harness(world, PAGE, None);
    harness.run();

    // The header lines are in the pane, masked: name and `<redacted>`.
    let headers: Vec<_> = painted_text(&harness)
        .into_iter()
        .filter(|text| text.text.contains(": <redacted>"))
        .collect();
    assert_eq!(headers.len(), 3, "{headers:?}");
    let names: Vec<_> = headers.iter().map(|text| text.text.as_str()).collect();
    assert_eq!(
        names,
        [
            "Authorization: <redacted>",
            "Cookie: <redacted>",
            "X-Api-Key: <redacted>"
        ]
    );

    // The pointer on each line gives its tooltip a chance.
    for line in &headers {
        harness.hover_at(line.rect.center());
        for _ in 0..40 {
            harness.step();
        }
        let all = every_text(&harness);
        for secret in [gui_fixture::COOKIE_SECRET, "5c1e0d9a77b3", "kkkkkkkk"] {
            assert!(
                all.iter().all(|text| !text.contains(secret)),
                "{secret} is drawn"
            );
        }
    }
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
    assert_eq!(close(&harness, "Hide details"), 660.0 - 6.0);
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
            ("folder", "many") => {
                // The three rows that the mock selects in its dialogs for several
                // items; the last one clicked has the focus ring.
                world.select("short-film-directors-cut.mp4");
                world.toggle("family-trip-2025.mov");
                world.toggle("sample-video-4k.mkv");
            }
            ("folder", _) => world.select(gui_fixture::ERROR_ROW),
            _ => {}
        }
        world.state.panes.details = matches!(lower, "shown" | "details");
        world.state.panes.log = matches!(lower, "shown" | "log");
        let screen = if extra == "small" {
            Screen {
                width: 720.0,
                height: 480.0,
                ..screen
            }
        } else {
            screen
        };
        let mut harness = harness(world, screen, Some(renderer.clone()));
        harness.run();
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
            (format!("theme-{theme}"), "compact", "folder", "shown", ""),
            (
                format!("theme-{theme}_density-comfortable"),
                "comfortable",
                "folder",
                "shown",
                "",
            ),
            (
                format!("theme-{theme}_view-history"),
                "compact",
                "history",
                "shown",
                "",
            ),
            (
                format!("theme-{theme}_view-empty"),
                "compact",
                "empty",
                "shown",
                "",
            ),
            (
                format!("theme-{theme}_lower-details"),
                "compact",
                "folder",
                "details",
                "",
            ),
            (
                format!("theme-{theme}_lower-log"),
                "compact",
                "folder",
                "log",
                "",
            ),
            (
                format!("theme-{theme}_lower-hidden"),
                "compact",
                "folder",
                "hidden",
                "",
            ),
            // Not images of the mock: three rows selected, a row under the pointer
            // and pressed, and the smallest window.
            (
                format!("theme-{theme}_selection-many"),
                "compact",
                "folder",
                "shown",
                "many",
            ),
            (
                format!("theme-{theme}_row-hover"),
                "compact",
                "folder",
                "shown",
                "hover",
            ),
            (
                format!("theme-{theme}_row-press"),
                "compact",
                "folder",
                "shown",
                "press",
            ),
            (
                format!("theme-{theme}_size-720x480"),
                "compact",
                "folder",
                "shown",
                "small",
            ),
        ];
        for (name, density, view, lower, extra) in &states {
            shoot(name, theme, density, view, lower, extra);
        }
    }
}
