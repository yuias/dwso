//! The symbols of `gallery.html`, drawn once for each size on the screen. The
//! symbol text is copied from the mock and a test compares both, so an icon
//! changes in the mock first.
//!
//! An icon is a white mask that resvg draws at the physical pixel size and
//! that is tinted when it is painted, so one texture serves every colour.

use egui::{Color32, ColorImage, Context, Id, Painter, Rect, TextureHandle, TextureOptions, pos2};
use resvg::{tiny_skia, usvg};

/// The grid of every symbol, as in the `viewBox`.
const GRID: f32 = 16.0;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Icon {
    Add,
    Paste,
    NewFolder,
    ResumeAll,
    PauseAll,
    Start,
    Pause,
    Delete,
    Up,
    Down,
    Settings,
    Pending,
    Downloading,
    Paused,
    Completed,
    Error,
    Deleted,
    Folder,
    History,
    Close,
    Search,
    Check,
    ChevronDown,
    ChevronRight,
    Minimise,
    Maximise,
    Restore,
    CloseWindow,
}

impl Icon {
    pub const ALL: [Icon; 28] = [
        Self::Add,
        Self::Paste,
        Self::NewFolder,
        Self::ResumeAll,
        Self::PauseAll,
        Self::Start,
        Self::Pause,
        Self::Delete,
        Self::Up,
        Self::Down,
        Self::Settings,
        Self::Pending,
        Self::Downloading,
        Self::Paused,
        Self::Completed,
        Self::Error,
        Self::Deleted,
        Self::Folder,
        Self::History,
        Self::Close,
        Self::Search,
        Self::Check,
        Self::ChevronDown,
        Self::ChevronRight,
        Self::Minimise,
        Self::Maximise,
        Self::Restore,
        Self::CloseWindow,
    ];

    /// The id of the `<symbol>` in `gallery.html`.
    pub const fn id(self) -> &'static str {
        match self {
            Self::Add => "i-add",
            Self::Paste => "i-paste",
            Self::NewFolder => "i-new-folder",
            Self::ResumeAll => "i-resume-all",
            Self::PauseAll => "i-pause-all",
            Self::Start => "i-start",
            Self::Pause => "i-pause",
            Self::Delete => "i-delete",
            Self::Up => "i-up",
            Self::Down => "i-down",
            Self::Settings => "i-settings",
            Self::Pending => "i-pending",
            Self::Downloading => "i-downloading",
            Self::Paused => "i-paused",
            Self::Completed => "i-completed",
            Self::Error => "i-error",
            Self::Deleted => "i-deleted",
            Self::Folder => "i-folder",
            Self::History => "i-history",
            Self::Close => "i-close",
            Self::Search => "i-search",
            Self::Check => "i-check",
            Self::ChevronDown => "i-chevron-down",
            Self::ChevronRight => "i-chevron-right",
            Self::Minimise => "i-minimise",
            Self::Maximise => "i-maximise",
            Self::Restore => "i-restore",
            Self::CloseWindow => "i-close-window",
        }
    }

    /// The content of the `<symbol>`, which has no colour of its own.
    pub const fn body(self) -> &'static str {
        match self {
            Self::Add => r#"<path d="M8 3v10M3 8h10"/>"#,
            Self::Paste => {
                r#"<path d="M5.75 3.5h-1.5A1.25 1.25 0 0 0 3 4.75v8A1.25 1.25 0 0 0 4.25 14h7.5A1.25 1.25 0 0 0 13 12.75v-8a1.25 1.25 0 0 0-1.25-1.25h-1.5"/><rect x="5.75" y="2" width="4.5" height="3" rx="1"/><path d="M5.5 8.5h5M5.5 11h3"/>"#
            }
            Self::NewFolder => {
                r#"<path d="M2 4.5V12.5A1.5 1.5 0 0 0 3.5 14h9a1.5 1.5 0 0 0 1.5-1.5v-6A1.5 1.5 0 0 0 12.5 5H8L6.6 3.4A1 1 0 0 0 5.85 3H3.5A1.5 1.5 0 0 0 2 4.5z"/><path d="M8 7.5v4M6 9.5h4"/>"#
            }
            Self::ResumeAll => r#"<path d="M2 5h2.5M2 8h2.5M2 11h2.5M7.5 3.5v9L14 8z"/>"#,
            Self::PauseAll => r#"<path d="M2 5h2.5M2 8h2.5M2 11h2.5M9 3.5v9M13 3.5v9"/>"#,
            Self::Start => r#"<path d="M5 3.25v9.5L12.5 8z"/>"#,
            Self::Pause => r#"<path d="M5.5 3.5v9M10.5 3.5v9"/>"#,
            Self::Delete => {
                r#"<path d="M3 4.5h10M6.5 4.5V3.25a.75.75 0 0 1 .75-.75h1.5a.75.75 0 0 1 .75.75V4.5M4.5 4.5l.6 8a1.25 1.25 0 0 0 1.25 1.15h3.3a1.25 1.25 0 0 0 1.25-1.15l.6-8M7 7v4M9 7v4"/>"#
            }
            Self::Up => r#"<path d="M8 13V3.5M4 7.25l4-3.75 4 3.75"/>"#,
            Self::Down => r#"<path d="M8 3v9.5M4 8.75l4 3.75 4-3.75"/>"#,
            Self::Settings => {
                r#"<path d="M6.86 3.24 L7.12 1.46 L8.88 1.46 L9.14 3.24 L10.56 3.82 L12.00 2.75 L13.25 4.00 L12.18 5.44 L12.76 6.86 L14.54 7.12 L14.54 8.88 L12.76 9.14 L12.18 10.56 L13.25 12.00 L12.00 13.25 L10.56 12.18 L9.14 12.76 L8.88 14.54 L7.12 14.54 L6.86 12.76 L5.44 12.18 L4.00 13.25 L2.75 12.00 L3.82 10.56 L3.24 9.14 L1.46 8.88 L1.46 7.12 L3.24 6.86 L3.82 5.44 L2.75 4.00 L4.00 2.75 L5.44 3.82z"/><circle cx="8" cy="8" r="2"/>"#
            }
            Self::Pending => {
                r#"<path d="M4.5 2h7M4.5 14h7M5 2c0 3 3 4.5 3 6s-3 3-3 6M11 2c0 3-3 4.5-3 6s3 3 3 6"/>"#
            }
            Self::Downloading => r#"<path d="M8 2.5v7.5M4.75 6.75L8 10l3.25-3.25M3 13.5h10"/>"#,
            Self::Paused => r#"<path d="M5.5 3.5v9M10.5 3.5v9"/>"#,
            Self::Completed => r#"<circle cx="8" cy="8" r="6"/><path d="M5.25 8.25l2 2 3.5-4"/>"#,
            Self::Error => r#"<path d="M8 2.25L14.25 13H1.75z"/><path d="M8 6.5v3M8 11.25h.01"/>"#,
            Self::Deleted => r#"<circle cx="8" cy="8" r="6"/><path d="M6 6l4 4M10 6l-4 4"/>"#,
            Self::Folder => {
                r#"<path d="M2 4.5V12.5A1.5 1.5 0 0 0 3.5 14h9a1.5 1.5 0 0 0 1.5-1.5v-6A1.5 1.5 0 0 0 12.5 5H8L6.6 3.4A1 1 0 0 0 5.85 3H3.5A1.5 1.5 0 0 0 2 4.5z"/>"#
            }
            Self::History => {
                r#"<path d="M2.75 8a5.25 5.25 0 1 0 1.5-3.7M2.5 2.25v2.5h2.5M8 5.25V8l2 1.25"/>"#
            }
            Self::Close => r#"<path d="M4 4l8 8M12 4l-8 8"/>"#,
            Self::Search => r#"<circle cx="7" cy="7" r="4.25"/><path d="M10.25 10.25l3.25 3.25"/>"#,
            Self::Check => r#"<path d="M3.5 8.5l3 3 6-7"/>"#,
            Self::ChevronDown => r#"<path d="M4 6l4 4 4-4"/>"#,
            Self::ChevronRight => r#"<path d="M6 4l4 4-4 4"/>"#,
            // The buttons of the window have thinner lines, as those of Windows.
            Self::Minimise => r#"<path stroke-width="1" d="M3 8.5h10"/>"#,
            Self::Maximise => {
                r#"<rect stroke-width="1" x="3.5" y="3.5" width="9" height="9" rx="1.5"/>"#
            }
            Self::Restore => {
                r#"<path stroke-width="1" d="M5.5 5.5V5A1.5 1.5 0 0 1 7 3.5h4A1.5 1.5 0 0 1 12.5 5v4a1.5 1.5 0 0 1-1.5 1.5h-.5"/><rect stroke-width="1" x="3.5" y="5.5" width="7" height="7" rx="1.5"/>"#
            }
            Self::CloseWindow => r#"<path stroke-width="1" d="M3.5 3.5l9 9M12.5 3.5l-9 9"/>"#,
        }
    }
}

/// The document of an icon with the style that `.icon` gives it in
/// `parts.css`, in white.
fn document(icon: Icon) -> String {
    format!(
        concat!(
            r##"<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none" "##,
            r##"stroke="#fff" stroke-width="1.5" stroke-linecap="round" "##,
            r##"stroke-linejoin="round">{}</svg>"##
        ),
        icon.body()
    )
}

/// The icon as a white mask of `px` by `px` pixels, with the shape in its alpha.
pub fn mask(icon: Icon, px: u32) -> ColorImage {
    let px = px.max(1);
    // The documents are part of the program and parse, as a test shows.
    let tree = usvg::Tree::from_str(
        &document(icon),
        &usvg::Options::default(),
        &usvg::Resolvers::default(),
    )
    .expect("the symbol is a valid SVG");
    let mut pixmap = tiny_skia::Pixmap::new(px, px).expect("a size above 0");
    let scale = px as f32 / GRID;
    resvg::render(
        &tree,
        tiny_skia::Transform::from_scale(scale, scale),
        &mut pixmap.as_mut(),
    );
    ColorImage::from_rgba_premultiplied([px as usize; 2], pixmap.data())
}

/// The texture of the mask, made on first use and kept in the context.
pub fn texture(ctx: &Context, icon: Icon, px: u32) -> TextureHandle {
    let id = Id::unique(("dwso-icon", icon, px));
    if let Some(handle) = ctx.data(|data| data.get_temp::<TextureHandle>(id)) {
        return handle;
    }
    let handle = ctx.load_texture(
        format!("{} {px}", icon.id()),
        mask(icon, px),
        TextureOptions::LINEAR,
    );
    ctx.data_mut(|data| data.insert_temp(id, handle.clone()));
    handle
}

/// Paints `icon` in `rect`, in the colour `tint`, at the physical size of the rectangle.
pub fn paint(painter: &Painter, icon: Icon, rect: Rect, tint: Color32) {
    let ctx = painter.ctx();
    let px = (rect.width() * ctx.pixels_per_point()).round().max(1.0) as u32;
    let texture = texture(ctx, icon, px);
    let whole = Rect::from_min_max(pos2(0.0, 0.0), pos2(1.0, 1.0));
    painter.image(texture.id(), rect, whole, tint);
}

/// The icon as straight RGBA bytes in one colour, for the icon of the window.
pub fn rgba(icon: Icon, px: u32, colour: Color32) -> Vec<u8> {
    let [red, green, blue, _] = colour.to_srgba_unmultiplied();
    mask(icon, px)
        .pixels()
        .iter()
        // The mask is white in premultiplied form, so its alpha is its red.
        .flat_map(|pixel| [red, green, blue, pixel.r()])
        .collect()
}
