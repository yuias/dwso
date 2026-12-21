//! The view drawn without a window: egui_kittest runs the frame function, and
//! the off-screen renderer draws it to pixels.
#![cfg(windows)]

mod gui_fixture;
mod offscreen;

use dwso::app::config::Gui;
use dwso::download::task::DownloadStatus;
use dwso::gui::icons::Icon;
use dwso::gui::parts;
use dwso::gui::style::LookState;
use dwso::gui::style::tokens::Sizes;
use dwso::gui::view::layout::{Panes, Regions, regions};
use dwso::gui::view::{Output, ViewState};
use dwso::ui::intent::{Intent, UiEvent};
use dwso::ui::queue_view::QueueView;
use egui::{Id, Pos2, Rect, Role, pos2, vec2};
use egui_kittest::Harness;
use egui_kittest::kittest::{NodeT, Queryable};
use gui_fixture::{
    PAGE, Screen, World, folder, harness, mock, mock_empty, painted_text, row, snapshot,
};
use offscreen::OffscreenRenderer;
use std::path::Path;
use std::sync::Arc;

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

    let shoot = |name: &str, theme: &str, density: &str, view: &str, lower: &str| {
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
        world.state.panes.details = matches!(lower, "shown" | "details");
        world.state.panes.log = matches!(lower, "shown" | "log");
        let mut harness = harness(world, screen, Some(renderer.clone()));
        harness.run();
        let image = renderer.draw(&harness).expect("draw");
        assert_eq!((image.width, image.height), (2240, 1400));
        image
            .save_png(&dir.join(format!("main__{name}.png")))
            .expect("write the image");
    };
    for theme in ["dark", "light"] {
        shoot(
            &format!("theme-{theme}"),
            theme,
            "compact",
            "folder",
            "shown",
        );
        shoot(
            &format!("theme-{theme}_density-comfortable"),
            theme,
            "comfortable",
            "folder",
            "shown",
        );
        for view in ["history", "empty"] {
            shoot(
                &format!("theme-{theme}_view-{view}"),
                theme,
                "compact",
                view,
                "shown",
            );
        }
        for lower in ["details", "log", "hidden"] {
            shoot(
                &format!("theme-{theme}_lower-{lower}"),
                theme,
                "compact",
                "folder",
                lower,
            );
        }
    }
}
