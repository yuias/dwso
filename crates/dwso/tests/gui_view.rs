//! The view drawn without a window: egui_kittest runs the frame function, and
//! the off-screen renderer draws it to pixels.
#![cfg(windows)]

mod offscreen;

use dwso::app::config::Gui;
use dwso::download::task::DownloadStatus;
use dwso::gui::style::LookState;
use dwso::gui::view::{Frame, Output, ViewState, window};
use dwso::ui::intent::{Intent, UiEvent};
use dwso::ui::queue_view::QueueView;
use dwso::ui::snapshot::{FolderEntry, Row, Snapshot};
use dwso::util::i18n::Translator;
use egui_kittest::Harness;
use egui_kittest::kittest::Queryable;
use offscreen::OffscreenRenderer;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use uuid::Uuid;

fn row(name: &str, status: DownloadStatus, downloaded: u64, size: u64) -> Row {
    Row {
        id: Uuid::new_v4(),
        url: format!("https://example.com/{name}"),
        name: name.to_string(),
        status,
        waiting: false,
        in_flight: status == DownloadStatus::Downloading,
        size: Some(size),
        downloaded,
        speed: (status == DownloadStatus::Downloading).then_some(1_500_000.0),
        remaining: (status == DownloadStatus::Downloading).then_some(95),
        elapsed: None,
        retries: 0,
    }
}

fn folder(id: &str, name: &str, rows: Vec<Row>) -> FolderEntry {
    FolderEntry {
        id: id.to_string(),
        name: name.to_string(),
        save_path: PathBuf::from("downloads"),
        is_default: name == "default",
        rows,
    }
}

fn snapshot(folders: Vec<FolderEntry>) -> Snapshot {
    Snapshot {
        folders,
        history: Vec::new(),
        limit: 3,
        active: false,
        undo_batches: 0,
        skip_preview: false,
        focused: None,
        gui: Gui::default(),
        translator: Arc::new(Translator::new("en", None)),
    }
}

fn two_folders() -> Snapshot {
    snapshot(vec![
        folder(
            "k1",
            "default",
            vec![
                row("alpha.iso", DownloadStatus::Downloading, 300, 1000),
                row("beta.zip", DownloadStatus::Paused, 100, 400),
                row("gamma.bin", DownloadStatus::Completed, 50, 50),
            ],
        ),
        folder(
            "k2",
            "Movies",
            vec![row("film.mkv", DownloadStatus::Pending, 0, 900)],
        ),
    ])
}

/// Names in three scripts, so that the image shows that the fonts reach them.
fn named_rows() -> Snapshot {
    snapshot(vec![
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
    ])
}

struct World {
    snapshot: Snapshot,
    look: LookState,
    state: ViewState,
    out: Vec<Output>,
}

impl World {
    /// A window that has received `snapshot` as its first event.
    fn new(snapshot: Snapshot) -> Self {
        let mut world = Self {
            snapshot,
            look: LookState::new(),
            state: ViewState::default(),
            out: Vec::new(),
        };
        let event = UiEvent::Snapshot(Arc::new(world.snapshot.clone()));
        world.state.on_event(event, &mut world.out);
        world
    }
}

fn harness(world: World, renderer: Option<OffscreenRenderer>) -> Harness<'static, World> {
    // The fonts of the window, as the host installs them before its first frame.
    // Without them the names in other scripts have no glyphs, which this
    // harness reports as a failure.
    let mut builder = Harness::builder()
        .with_size((640.0, 360.0))
        .with_context_setup(|ctx| {
            dwso::gui::fonts::install(ctx, &Gui::default());
        });
    if let Some(renderer) = renderer {
        builder = builder.renderer(renderer);
    }
    let mut harness = builder.build_ui_state(
        |ui, world: &mut World| {
            window(
                ui,
                &mut Frame {
                    snapshot: &world.snapshot,
                    look: world.look.look(),
                    state: &mut world.state,
                    out: &mut world.out,
                },
            );
        },
        world,
    );
    let ctx = harness.ctx.clone();
    let world = harness.state_mut();
    world.look.update(&ctx, &world.snapshot.gui, None);
    harness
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
fn a_click_on_a_folder_selects_it() {
    let mut world = World::new(two_folders());
    // The first snapshot selects the folder named "default".
    assert_eq!(selected_folder(&world.out), ["k1"]);
    world.out.clear();
    let mut harness = harness(world, None);

    harness.get_by_label("default (3)");
    harness.get_by_label("Movies (1)").click();
    harness.run();

    let world = harness.state();
    assert_eq!(selected_folder(&world.out), ["k2"]);
    assert_eq!(world.state.view, QueueView::Folder("k2".to_string()));
    harness.get_by_label("film.mkv");
    assert!(harness.query_by_label("alpha.iso").is_none());
}

#[test]
fn a_snapshot_without_the_selected_folder_selects_another() {
    let mut state = ViewState {
        view: QueueView::Folder("gone".to_string()),
        notice: None,
    };
    let mut out = Vec::new();

    // Neither folder is named "default": the first one is taken.
    let named = snapshot(vec![
        folder("k2", "Movies", vec![]),
        folder("k3", "Music", vec![]),
    ]);
    state.on_event(UiEvent::Snapshot(Arc::new(named)), &mut out);
    assert_eq!(selected_folder(&out), ["k2"]);

    out.clear();
    state.view = QueueView::Folder("gone".to_string());
    state.on_event(UiEvent::Snapshot(Arc::new(two_folders())), &mut out);
    assert_eq!(selected_folder(&out), ["k1"]);

    // A folder that exists is kept, and nothing is sent.
    out.clear();
    state.view = QueueView::Folder("k2".to_string());
    state.on_event(UiEvent::Snapshot(Arc::new(two_folders())), &mut out);
    assert!(out.is_empty());
}

#[test]
fn the_offscreen_renderer_draws_the_view() {
    let renderer = OffscreenRenderer::new().expect("the off-screen test needs a DX12 adapter");
    let mut world = World::new(named_rows());
    world.out.clear();
    let mut harness = harness(world, Some(renderer.clone()));
    harness.run();
    harness.get_by_label("ダウンロード.zip");
    harness.get_by_label("한국어 파일.mkv");

    let image = renderer.draw(&harness).expect("draw");
    assert_eq!((image.width, image.height), (640, 360));
    assert!(
        image.distinct_colours() > 4,
        "the frame has {} colours",
        image.distinct_colours()
    );
    let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../target/gui-view/first-view.png");
    image.save_png(&path).expect("write the image");
}
