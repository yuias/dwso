//! The data of the mock's main window as snapshots, and the harness that draws
//! the view with the fonts and the style of the window, so that a test and an
//! image of the program show the same thing as `design/mock/main.html`.
#![cfg(windows)]
#![allow(dead_code)]

use crate::offscreen::OffscreenRenderer;
use chrono::{Local, TimeZone, Utc};
use dwso::app::config::{Config, Folder, Gui};
use dwso::download::task::{DownloadStatus, DownloadTask, LogEntry, LogLevel};
use dwso::gui::style::LookState;
use dwso::gui::view::{Frame, Output, ViewState, rows_of, window};
use dwso::ui::intent::UiEvent;
use dwso::ui::snapshot::{FolderEntry, Row, Snapshot};
use dwso::util::i18n::Translator;
use egui::Rect;
use egui::epaint::Shape;
use egui_kittest::Harness;
use std::path::PathBuf;
use std::sync::Arc;
use uuid::Uuid;

pub const KIB: f64 = 1024.0;
pub const MIB: f64 = KIB * 1024.0;
pub const GIB: f64 = MIB * 1024.0;

/// Whole bytes of a size that the mock writes with a unit.
pub fn bytes(amount: f64, unit: f64) -> u64 {
    (amount * unit).round() as u64
}

/// A row for the tests that do not care about the numbers.
pub fn row(name: &str, status: DownloadStatus, downloaded: u64, size: u64) -> Row {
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

pub fn folder(id: &str, name: &str, rows: Vec<Row>) -> FolderEntry {
    FolderEntry {
        id: id.to_string(),
        name: name.to_string(),
        save_path: PathBuf::from(format!("downloads\\{name}")),
        is_default: name == "default",
        rows,
    }
}

pub fn snapshot(folders: Vec<FolderEntry>, history: Vec<Row>) -> Snapshot {
    Snapshot {
        folders,
        history,
        limit: 3,
        active: false,
        undo_batches: 0,
        skip_preview: false,
        focused: None,
        gui: Gui::default(),
        translator: Arc::new(Translator::new("en", None)),
    }
}

/// What the mock lists, as `Row` values; the id of a row is its place in the
/// mock, so a test can find it.
struct Item {
    name: &'static str,
    status: DownloadStatus,
    size: Option<u64>,
    downloaded: u64,
    elapsed: Option<u64>,
    remaining: Option<u64>,
    speed: Option<f64>,
    retries: u32,
}

impl Item {
    fn row(&self, number: u128) -> Row {
        Row {
            id: Uuid::from_u128(number),
            url: format!("https://example.com/{}", self.name),
            name: self.name.to_string(),
            status: self.status,
            waiting: false,
            in_flight: self.status == DownloadStatus::Downloading,
            size: self.size,
            downloaded: self.downloaded,
            speed: self.speed,
            remaining: self.remaining,
            elapsed: self.elapsed,
            retries: self.retries,
        }
    }
}

/// A running download. Its speed is what the engine reports, the average
/// since the start, so a row is consistent and the sum of the speeds is the
/// one that the status bar shows.
fn running(name: &'static str, size: u64, downloaded: u64, elapsed: u64, remaining: u64) -> Item {
    Item {
        name,
        status: DownloadStatus::Downloading,
        size: Some(size),
        downloaded,
        elapsed: Some(elapsed),
        remaining: Some(remaining),
        speed: Some(downloaded as f64 / elapsed as f64),
        retries: 0,
    }
}

fn waiting(name: &'static str, status: DownloadStatus, size: Option<u64>, downloaded: u64) -> Item {
    Item {
        name,
        status,
        size,
        downloaded,
        elapsed: None,
        remaining: None,
        speed: None,
        retries: if status == DownloadStatus::Error {
            3
        } else {
            0
        },
    }
}

fn finished(
    name: &'static str,
    status: DownloadStatus,
    size: u64,
    downloaded: u64,
    elapsed: Option<u64>,
) -> Item {
    Item {
        name,
        status,
        size: Some(size),
        downloaded,
        elapsed,
        remaining: None,
        speed: None,
        retries: 0,
    }
}

/// The first row of the Movies folder is the mock's long Japanese name; the
/// last is the one that the mock draws selected.
pub const ERROR_ROW: &str = "sample-video-4k.mkv";
pub const FIRST_HISTORY_ROW: &str = "notes.pdf";

/// The sample data of `main.html`: three folders in the order of
/// `sorted_folder_entries`, and a History of five.
pub fn mock() -> Snapshot {
    use DownloadStatus::{Completed, Deleted, Error, Paused, Pending};
    let movies = [
        running(
            "【公式配信】2026年度 全国高等学校総合体育大会 男子バスケットボール決勝 ハイライト映像（字幕付き・完全版）_最終修正版_v3.mp4",
            bytes(1.84, GIB),
            bytes(322.50, MIB),
            195,
            944,
        ),
        running(
            "documentary-s01e03-2160p.mkv",
            bytes(4.20, GIB),
            bytes(1.02, GIB),
            552,
            1720,
        ),
        running(
            "lecture-recording-2026-11.mp4",
            bytes(412.70, MIB),
            bytes(301.40, MIB),
            170,
            62,
        ),
        waiting("concert-2025-live-1080p.mp4", Pending, None, 0),
        waiting("short-film-directors-cut.mp4", Pending, None, 0),
        waiting(
            "family-trip-2025.mov",
            Paused,
            Some(bytes(2.10, GIB)),
            bytes(640.0, MIB),
        ),
        waiting(ERROR_ROW, Error, None, 0),
    ];
    let music = [
        waiting("album-2024-lossless.zip", Pending, None, 0),
        waiting(
            "podcast-episode-212.mp3",
            Paused,
            Some(bytes(58.30, MIB)),
            bytes(12.10, MIB),
        ),
    ];
    let default = [
        waiting("setup-1.2.0-x64.exe", Pending, None, 0),
        waiting(
            "scans-2026-03.zip",
            Paused,
            Some(bytes(210.0, MIB)),
            bytes(96.0, MIB),
        ),
        waiting("broken-link.iso", Error, None, 0),
    ];
    let history = [
        finished(
            FIRST_HISTORY_ROW,
            Completed,
            bytes(18.40, MIB),
            bytes(18.40, MIB),
            Some(11),
        ),
        finished(
            "Blender-4.5.2-windows-x64.msi",
            Completed,
            bytes(312.40, MIB),
            bytes(312.40, MIB),
            Some(125),
        ),
        finished(
            "FirefoxSetup.exe",
            Completed,
            bytes(56.20, MIB),
            bytes(56.20, MIB),
            Some(6),
        ),
        finished(
            "old-installer-1.9.1.exe",
            Deleted,
            bytes(74.20, MIB),
            bytes(14.80, MIB),
            None,
        ),
        finished(
            "holiday-photos-2025.zip",
            Deleted,
            bytes(865.30, MIB),
            bytes(761.40, MIB),
            None,
        ),
    ];
    let rows = |items: &[Item], first: u128| -> Vec<Row> {
        items
            .iter()
            .zip(first..)
            .map(|(item, number)| item.row(number))
            .collect()
    };
    Snapshot {
        // The mock's status bar offers Undo for two deletions.
        undo_batches: 2,
        ..snapshot(
            vec![
                folder("k1", "Movies", rows(&movies, 100)),
                folder("k2", "Music", rows(&music, 200)),
                folder("k3", "default", rows(&default, 300)),
            ],
            rows(&history, 400),
        )
    }
}

/// The secret that the mock's Error row sends as a cookie. No drawn text or
/// tooltip may contain it.
pub const COOKIE_SECRET: &str = "sid=7f3a9c0b51d2e8a4";

/// A log line at a local time of the day, so that the image shows the same
/// times in every time zone.
pub fn log_line(level: LogLevel, time: (u32, u32, u32), message: &str) -> LogEntry {
    let local = Local
        .with_ymd_and_hms(2026, 12, 21, time.0, time.1, time.2)
        .single()
        .expect("a time that exists");
    LogEntry {
        timestamp: local.with_timezone(&Utc),
        level,
        message: message.to_string(),
    }
}

/// The task behind a row of the list, as the engine sends it for the focus.
/// The Error row and the first row of History are the two tasks that
/// `main.html` shows details and a log for.
pub fn task_of(row: &Row) -> DownloadTask {
    use LogLevel::{Error, Info};
    let mut task = DownloadTask::new(row.url.clone(), PathBuf::from("downloads"));
    task.id = row.id;
    task.filename = row.name.clone();
    task.status = row.status;
    task.size = row.size;
    task.downloaded = row.downloaded;
    task.retry_count = row.retries;
    // A new task starts with a line of its own; the mock's logs are complete.
    task.logs.clear();
    if row.name == ERROR_ROW {
        task.url = "https://cdn.example.com/videos/sample-video-4k.mkv".to_string();
        task.save_path = PathBuf::from(r"\\example-nas\media\Movies");
        task.set_header("Referer", "https://example.com/watch");
        task.set_header("Cookie", COOKIE_SECRET);
        task.error_message = Some("HTTP 404 - Not Found".to_string());
        task.last_status_code = Some(404);
        let failed = |attempt: u32, time: (u32, u32, u32)| {
            [
                log_line(Info, time, "Server info: size=unknown, resume=false"),
                log_line(Info, time, "Starting fresh download (same file)"),
                log_line(
                    Error,
                    time,
                    &format!("Download failed (attempt {attempt}): HTTP 404 - Not Found"),
                ),
            ]
        };
        // The log is longer than its pane, as the mock's scrollbar shows.
        let early = (14, 2, 4);
        task.logs.extend([
            log_line(Info, early, "Download task created in folder 'Movies'"),
            log_line(
                Info,
                early,
                "Starting download: https://cdn.example.com/videos/sample-video-4k.mkv",
            ),
        ]);
        task.logs.extend(failed(1, (14, 2, 6)));
        task.logs
            .push(log_line(Info, (14, 2, 6), "Retrying in 10 seconds..."));
        task.logs.extend(failed(2, (14, 2, 16)));
        task.logs
            .push(log_line(Info, (14, 2, 16), "Retrying in 10 seconds..."));
        task.logs.extend(failed(3, (14, 2, 26)));
        task.logs
            .push(log_line(Error, (14, 2, 26), "Max retries (3) exceeded"));
    } else if row.name == FIRST_HISTORY_ROW {
        task.url = "https://example.com/notes.pdf".to_string();
        task.save_path = PathBuf::from(r"\\example-nas\media\Downloads");
        task.set_header("Referer", "https://example.com/docs");
        task.set_header("Accept-Language", "en-US");
        let time = |second| (14, 11, second);
        task.logs = vec![
            log_line(Info, time(3), "Download task created in folder 'default'"),
            log_line(
                Info,
                time(5),
                "Starting download: https://example.com/notes.pdf",
            ),
            log_line(
                Info,
                time(5),
                "Server info: size=19293798 bytes, resume=true",
            ),
            log_line(Info, time(5), "Filename from server: notes.pdf"),
            log_line(Info, time(5), "Starting fresh download"),
            log_line(Info, time(16), "Download completed successfully: notes.pdf"),
        ];
    }
    task
}

/// What the server says about the file in the mock's preview dialog.
pub fn mock_download_info() -> dwso::download::http_client::DownloadInfo {
    dwso::download::http_client::DownloadInfo {
        size: Some(bytes(312.40, MIB)),
        resume_supported: true,
        etag: Some("\"5f3a-61c2b9d0e4f10\"".to_string()),
        last_modified: Some("Tue, 04 Nov 2025 09:12:45 GMT".to_string()),
        filename: Some("Blender-4.5.2-windows-x64.msi".to_string()),
        status: 200,
        headers: Default::default(),
        content_type: None,
        auth_required: false,
        auth_realm: None,
        final_url: None,
        bytes_written: 0,
    }
}

/// The same data without a single download.
pub fn mock_empty() -> Snapshot {
    snapshot(
        vec![
            folder("k1", "Movies", Vec::new()),
            folder("k2", "Music", Vec::new()),
            folder("k3", "default", Vec::new()),
        ],
        Vec::new(),
    )
}

/// The config of `settings.html`: the values the dialog shows on its tabs and
/// the three folders of `mock()`, whose ids it uses. The default folder has the
/// fields that the mock draws as inherited and as its own.
pub fn mock_config() -> Config {
    use dwso::app::referrer::{Referrer, ReferrerPolicy};
    let mut config = Config::default();
    config.download.default_directory = PathBuf::from(r"\\example-nas\media\Downloads");
    config.download.max_concurrent = 3;
    config.download.max_concurrent_per_folder = Some(3);
    config.download.parallel_folder_count = None;
    config.scripts.files = [
        ("add-referer.js", true),
        ("notify-done.js", true),
        ("rename-by-date.js", false),
    ]
    .into_iter()
    .map(|(name, on)| (name.to_string(), on))
    .collect();
    let headers = |extra: &[(&str, &str)]| {
        std::iter::once(("Accept-Language", "en-US"))
            .chain(extra.iter().copied())
            .map(|(name, value)| (name.to_string(), value.to_string()))
            .collect()
    };
    let overrides = |name: &str, on: bool| Some([(name.to_string(), on)].into_iter().collect());
    config.folders.insert(
        "k1".to_string(),
        Folder {
            name: "Movies".to_string(),
            save_path: PathBuf::from(r"\\example-nas\media\Movies"),
            auto_date_directory: false,
            auto_start_downloads: true,
            prevent_duplicate_url: true,
            default_headers: headers(&[]),
            ..Folder::default()
        },
    );
    config.folders.insert(
        "k2".to_string(),
        Folder {
            name: "Music".to_string(),
            save_path: PathBuf::from(r"\\example-nas\media\Music"),
            auto_date_directory: true,
            auto_start_downloads: false,
            prevent_duplicate_url: false,
            scripts_enabled: Some(false),
            script_files: overrides("notify-done.js", false),
            default_headers: headers(&[]),
            ..Folder::default()
        },
    );
    config.folders.insert(
        "k3".to_string(),
        Folder {
            name: "default".to_string(),
            save_path: PathBuf::from(r"\\example-nas\media\Downloads"),
            auto_date_directory: false,
            auto_start_downloads: true,
            prevent_duplicate_url: true,
            script_files: overrides("notify-done.js", false),
            max_concurrent: Some(2),
            referrer: Some(Referrer {
                policy: ReferrerPolicy::Custom,
                custom: "https://example.com/".to_string(),
            }),
            default_headers: headers(&[("Cookie", COOKIE_SECRET)]),
            ..Folder::default()
        },
    );
    config
}

/// The script files that the settings of the mock list.
pub fn mock_script_files() -> Vec<String> {
    ["add-referer.js", "notify-done.js", "rename-by-date.js"]
        .map(str::to_string)
        .to_vec()
}

/// What the window holds between frames, as `Host` holds it.
pub struct World {
    pub snapshot: Snapshot,
    pub look: LookState,
    pub state: ViewState,
    pub out: Vec<Output>,
}

impl World {
    /// A window that has received `snapshot` as its first event.
    pub fn new(snapshot: Snapshot) -> Self {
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

    /// Clicks the row of the shown list that has this name.
    pub fn select(&mut self, name: &str) {
        let rows = rows_of(&self.snapshot, &self.state.view);
        let id = rows
            .iter()
            .find(|row| row.name == name)
            .unwrap_or_else(|| panic!("no row {name}"))
            .id;
        self.state.selection.click(rows, id);
        self.follow_focus();
    }

    /// Control-clicks the row of the shown list that has this name.
    pub fn toggle(&mut self, name: &str) {
        let rows = rows_of(&self.snapshot, &self.state.view);
        let id = rows
            .iter()
            .find(|row| row.name == name)
            .unwrap_or_else(|| panic!("no row {name}"))
            .id;
        self.state.selection.toggle(rows, id);
        self.follow_focus();
    }

    /// The core answers a change of the focus with a snapshot that carries
    /// the focused task; this does the same.
    pub fn follow_focus(&mut self) {
        let focus = self.state.selection.focus();
        let rows = rows_of(&self.snapshot, &self.state.view);
        self.snapshot.focused = focus
            .and_then(|id| rows.iter().find(|row| row.id == id))
            .map(|row| Arc::new(task_of(row)));
    }

    /// The window of the same snapshot with other `[gui]` values.
    pub fn with_gui(mut self, gui: Gui) -> Self {
        self.snapshot.gui = gui;
        self
    }
}

/// The size of the window and the scale of its pixels.
#[derive(Clone, Copy)]
pub struct Screen {
    pub width: f32,
    pub height: f32,
    pub scale: f32,
}

/// The size of the mock's page.
pub const PAGE: Screen = Screen {
    width: 1120.0,
    height: 700.0,
    scale: 1.0,
};

/// One piece of text that the last frame painted.
#[derive(Debug, Clone)]
pub struct Painted {
    /// What was laid out, before an ellipsis cut it.
    pub text: String,
    /// What is on the screen: the text, or its start and the ellipsis.
    pub shown: String,
    pub rect: Rect,
    pub elided: bool,
}

/// Where the last frame painted an icon, and in what colour. An icon is an
/// image of the mask of the symbol, so its tint is its colour.
pub fn painted_icons<S>(harness: &Harness<'_, S>) -> Vec<(Rect, egui::Color32)> {
    fn visit(shape: &Shape, out: &mut Vec<(Rect, egui::Color32)>) {
        match shape {
            Shape::Vec(shapes) => shapes.iter().for_each(|shape| visit(shape, out)),
            Shape::Mesh(mesh) if mesh.texture_id != egui::TextureId::default() => {
                if let Some(vertex) = mesh.vertices.first() {
                    out.push((mesh.calc_bounds(), vertex.color));
                }
            }
            _ => {}
        }
    }
    let mut out = Vec::new();
    for clipped in &harness.output().shapes {
        visit(&clipped.shape, &mut out);
    }
    out
}

/// Where the last frame painted an icon, and which texture: the texture of an
/// icon is the one that `icons::texture` gives for it, so a test can tell which
/// icon a part shows.
pub fn painted_icon_textures<S>(harness: &Harness<'_, S>) -> Vec<(Rect, egui::TextureId)> {
    fn visit(shape: &Shape, out: &mut Vec<(Rect, egui::TextureId)>) {
        match shape {
            Shape::Vec(shapes) => shapes.iter().for_each(|shape| visit(shape, out)),
            Shape::Mesh(mesh) if mesh.texture_id != egui::TextureId::default() => {
                out.push((mesh.calc_bounds(), mesh.texture_id));
            }
            _ => {}
        }
    }
    let mut out = Vec::new();
    for clipped in &harness.output().shapes {
        visit(&clipped.shape, &mut out);
    }
    out
}

/// Every text of the last frame with where it is, in painting order.
pub fn painted_text<S>(harness: &Harness<'_, S>) -> Vec<Painted> {
    fn visit(shape: &Shape, out: &mut Vec<Painted>) {
        match shape {
            Shape::Vec(shapes) => shapes.iter().for_each(|shape| visit(shape, out)),
            Shape::Text(text) => out.push(Painted {
                text: text.galley.text().to_string(),
                shown: text.galley.rows.iter().map(|row| row.text()).collect(),
                rect: text.galley.rect.translate(text.pos.to_vec2()),
                elided: text.galley.elided,
            }),
            _ => {}
        }
    }
    let mut out = Vec::new();
    for clipped in &harness.output().shapes {
        visit(&clipped.shape, &mut out);
    }
    out
}

pub fn harness(
    world: World,
    screen: Screen,
    renderer: Option<OffscreenRenderer>,
) -> Harness<'static, World> {
    // The fonts of the window, as the host installs them before its first frame.
    // Without them the names in other scripts have no glyphs, which this
    // harness reports as a failure.
    let mut builder = Harness::builder()
        .with_size((screen.width, screen.height))
        .with_pixels_per_point(screen.scale)
        .with_context_setup(|ctx| {
            dwso::gui::fonts::install(ctx, &Gui::default());
        });
    if let Some(renderer) = renderer {
        builder = builder.renderer(renderer);
    }
    let mut harness = builder.build_ui_state(
        |ui, world: &mut World| {
            // The harness puts the app in a panel with a margin of 8 points; the
            // window of the program has none, so it is given the whole screen.
            let screen = ui.ctx().content_rect();
            ui.scope_builder(egui::UiBuilder::new().max_rect(screen), |ui| {
                ui.set_clip_rect(screen);
                window(
                    ui,
                    &mut Frame {
                        snapshot: &world.snapshot,
                        look: world.look.look(),
                        state: &mut world.state,
                        out: &mut world.out,
                    },
                );
            });
        },
        world,
    );
    let ctx = harness.ctx.clone();
    let world = harness.state_mut();
    world.look.update(&ctx, &world.snapshot.gui, None);
    harness
}
