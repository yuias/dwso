//! Gives egui the fonts of the window: the interface font, its bold face and
//! the log font, with the fonts that cover what they lack.
//!
//! A font file is opened when a text needs it, not at the start, and mapped
//! instead of copied: the large collections for Japanese, Korean and Chinese
//! are 10 to 20 MB each, and a text uses a small part of one. At the start
//! only the chosen fonts are opened (Segoe UI and Consolas by default).
//! The others are named to egui through a provider, which egui asks when no
//! installed font has a character. The bytes of a file are shared by every
//! family that uses it, and by a later installation while they are in use.

use crate::app::config::Gui;
use crate::gui::font_files::{self, FontFace};
use egui::{FallbackRequest, FontData, FontDefinitions, FontFamily, FontInsert, FontProvider};
use skrifa::instance::{LocationRef, Size};
use skrifa::raw::TableProvider;
use skrifa::{FontRef, MetadataProvider};
use std::collections::{HashMap, HashSet};
use std::fs::File;
use std::os::windows::fs::OpenOptionsExt;
use std::os::windows::io::AsRawHandle;
use std::path::{Path, PathBuf};
use std::sync::{Arc, LazyLock, Mutex, PoisonError, Weak};
use std::time::Instant;
use windows::Win32::Foundation::{CloseHandle, HANDLE};
use windows::Win32::Storage::FileSystem::FILE_SHARE_READ;
use windows::Win32::System::Memory::{
    CreateFileMappingW, FILE_MAP_READ, MEMORY_MAPPED_VIEW_ADDRESS, MapViewOfFile, PAGE_READONLY,
    UnmapViewOfFile,
};
use windows::core::PCWSTR;

/// The family of `Name("strong")`, the bold face for titles.
pub const STRONG: &str = "strong";

/// The font of the log when no other is set.
pub const DEFAULT_LOG_FONT: &str = "Consolas";

/// Fonts that cover Japanese and symbols, tried in this order for a character
/// that the chosen font lacks. A font that is not installed is skipped.
const INTERFACE_FALLBACKS: [&str; 3] = ["Yu Gothic UI", "Meiryo UI", "Segoe UI Symbol"];

/// The font that comes before them in the log: a fixed-width Japanese one.
const LOG_FALLBACK: &str = "MS Gothic";

/// The bytes of a font file, mapped for reading.
struct MappedFile {
    view: MEMORY_MAPPED_VIEW_ADDRESS,
    len: usize,
    /// Opened without sharing for writes, so nobody can change the bytes
    /// while they are borrowed.
    _file: File,
}

// SAFETY: the view is read-only and valid in the whole process until the drop.
unsafe impl Send for MappedFile {}
// SAFETY: as above.
unsafe impl Sync for MappedFile {}

impl MappedFile {
    fn open(path: &Path) -> std::io::Result<Self> {
        let file = File::options()
            .read(true)
            .share_mode(FILE_SHARE_READ.0)
            .open(path)?;
        let len = usize::try_from(file.metadata()?.len()).map_err(std::io::Error::other)?;
        // SAFETY: the file is open. An empty file is refused here.
        let mapping = unsafe {
            CreateFileMappingW(
                HANDLE(file.as_raw_handle()),
                None,
                PAGE_READONLY,
                0,
                0,
                PCWSTR::null(),
            )
        }?;
        // SAFETY: the mapping is valid; a length of 0 maps the whole file.
        let view = unsafe { MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) };
        let error = std::io::Error::last_os_error();
        // SAFETY: closed once; a view keeps its mapping alive.
        let _ = unsafe { CloseHandle(mapping) };
        if view.Value.is_null() {
            return Err(error);
        }
        Ok(Self {
            view,
            len,
            _file: file,
        })
    }
}

impl AsRef<[u8]> for MappedFile {
    fn as_ref(&self) -> &[u8] {
        // SAFETY: the view covers the `len` bytes of the file, which cannot
        // change while it is open.
        unsafe { std::slice::from_raw_parts(self.view.Value.cast(), self.len) }
    }
}

impl Drop for MappedFile {
    fn drop(&mut self) {
        // SAFETY: the view of `open`, and no borrow of it is left.
        let _ = unsafe { UnmapViewOfFile(self.view) };
    }
}

/// What has been opened of the font files.
#[derive(Default)]
struct Files {
    /// The bytes of a file while some family uses them. Weak, so that a font
    /// that is no longer chosen is closed, and a later installation that
    /// chooses it again shares what is still there.
    bytes: HashMap<PathBuf, Weak<MappedFile>>,
    /// Faces that were refused, so that a broken file is told once and not
    /// opened again for every character that asks for it.
    unusable: HashSet<FontFace>,
}

static FILES: LazyLock<Mutex<Files>> = LazyLock::new(|| Mutex::new(Files::default()));

fn files() -> std::sync::MutexGuard<'static, Files> {
    FILES.lock().unwrap_or_else(PoisonError::into_inner)
}

/// How many bytes of font files are mapped now.
pub fn held_bytes() -> usize {
    files()
        .bytes
        .values()
        .filter_map(Weak::upgrade)
        .map(|bytes| bytes.len)
        .sum()
}

/// The name that egui knows a face by. The same file and index give the same
/// name, so that two families share one parsed face.
fn name_of(face: &FontFace) -> String {
    format!("{}#{}", face.path.display(), face.index)
}

/// Whether the face has a glyph for `c`.
fn has_glyph(data: &FontData, c: char) -> bool {
    FontRef::from_index(data.bytes(), data.index).is_ok_and(|font| font.charmap().map(c).is_some())
}

/// Whether egui can lay out text with the face. `FontRef::from_index` reads
/// only the table directory, and a file that is cut short passes it: egui then
/// divides by a size of 0 and draws nothing sensible, or stops on a face that
/// does not parse. So the tables that egui needs are read here.
fn check(bytes: &[u8], index: u32) -> Result<(), String> {
    let font = FontRef::from_index(bytes, index).map_err(|error| error.to_string())?;
    font.head().map_err(|error| format!("head: {error}"))?;
    font.hhea().map_err(|error| format!("hhea: {error}"))?;
    font.hmtx().map_err(|error| format!("hmtx: {error}"))?;
    font.cmap().map_err(|error| format!("cmap: {error}"))?;
    let metrics = font.metrics(Size::unscaled(), LocationRef::default());
    if metrics.units_per_em == 0 || !metrics.ascent.is_finite() || !metrics.descent.is_finite() {
        return Err("no usable metrics".to_string());
    }
    Ok(())
}

/// Reads a face, or takes its bytes from the file that is already in use.
/// A face that egui cannot use gives a log line and `None`.
fn load(face: &FontFace) -> Option<(String, FontData)> {
    let mut files = files();
    if files.unusable.contains(face) {
        return None;
    }
    let shared = files.bytes.get(&face.path).and_then(Weak::upgrade);
    let bytes = match shared {
        Some(bytes) => bytes,
        None => match MappedFile::open(&face.path) {
            Ok(bytes) => Arc::new(bytes),
            Err(error) => {
                tracing::warn!("font file {} is not read: {error}", face.path.display());
                files.unusable.insert(face.clone());
                return None;
            }
        },
    };
    if let Err(error) = check((*bytes).as_ref(), face.index) {
        tracing::warn!(
            "font file {} (face {}) is not a usable font: {error}",
            face.path.display(),
            face.index
        );
        files.unusable.insert(face.clone());
        return None;
    }
    files.bytes.retain(|_, weak| weak.strong_count() > 0);
    files
        .bytes
        .insert(face.path.clone(), Arc::downgrade(&bytes));
    Some((name_of(face), FontData::from_blob(bytes, face.index)))
}

/// A family and the faces of it that are installed at the start.
struct Chosen {
    family: String,
    regular: Option<(String, FontData)>,
    bold: Option<(String, FontData)>,
}

/// The configured family, or the default if it is empty or not usable. A
/// configured name that is not usable is added to `missing`.
fn choose(configured: &str, default: &str, missing: &mut Vec<String>) -> Chosen {
    let configured = configured.trim();
    let usable = |family: &str| {
        font_files::find(family, false)
            .and_then(|face| load(&face))
            .map(|regular| Chosen {
                family: family.to_string(),
                bold: font_files::find(family, true).and_then(|face| load(&face)),
                regular: Some(regular),
            })
    };
    if !configured.is_empty() {
        if let Some(chosen) = usable(configured) {
            return chosen;
        }
        tracing::warn!("font {configured:?} is not available, the default is used");
        missing.push(configured.to_string());
    }
    usable(default).unwrap_or(Chosen {
        family: default.to_string(),
        regular: None,
        bold: None,
    })
}

/// Answers for a character that no installed font has: the fonts of the
/// design in their order, then egui's own, then the font that Windows would
/// use. The bold family is answered with bold faces first. Each answer is
/// asked for once per family and character.
struct Fallbacks {
    interface: Vec<String>,
    log: Vec<String>,
    builtin: FontDefinitions,
}

impl FontProvider for Fallbacks {
    fn font_for(&self, request: &FallbackRequest<'_>) -> Option<FontInsert> {
        let c = request.cluster.chars().next()?;
        let (families, builtin, bold) = match request.family {
            FontFamily::Monospace => (&self.log, &FontFamily::Monospace, false),
            FontFamily::Proportional => (&self.interface, &FontFamily::Proportional, false),
            FontFamily::Name(name) if &**name == STRONG => {
                (&self.interface, &FontFamily::Proportional, true)
            }
            FontFamily::Name(_) => return None,
        };
        let insert = |name: String, data: FontData| FontInsert::new(&name, data, Vec::new());

        // Each family is tried in its bold face for a bold text (Yu Gothic UI
        // Semibold on a default Windows), then in its regular one. A family
        // without a bold face thus gives its regular face, not the bold face
        // of the next family.
        for family in families {
            if bold
                && font_files::has_char(family, true, c)
                && let Some((name, data)) = font_files::find(family, true).and_then(|f| load(&f))
                && has_glyph(&data, c)
            {
                return Some(insert(name, data));
            }
            // DirectWrite answers from its tables, so a font without the
            // character is not read.
            if !font_files::has_char(family, false, c) {
                continue;
            }
            if let Some((name, data)) = font_files::find(family, false).and_then(|f| load(&f))
                && has_glyph(&data, c)
            {
                return Some(insert(name, data));
            }
        }
        for name in self.builtin.families.get(builtin).into_iter().flatten() {
            if let Some(data) = self.builtin.font_data.get(name)
                && has_glyph(data, c)
            {
                return Some(insert(name.clone(), (**data).clone()));
            }
        }
        let (name, data) = font_files::fallback_for(c).and_then(|face| load(&face))?;
        has_glyph(&data, c).then(|| insert(name, data))
    }
}

/// Sets the families of egui: `Proportional` for the interface, `Name("strong")`
/// for its bold face and `Monospace` for the log. Returns the configured
/// names that could not be used; their families are the defaults.
pub fn install(ctx: &egui::Context, gui: &Gui) -> Vec<String> {
    let started = Instant::now();
    let mut missing = Vec::new();
    let interface = choose(
        &gui.font_family,
        &font_files::message_font_family(),
        &mut missing,
    );
    let log = choose(&gui.log_font_family, DEFAULT_LOG_FONT, &mut missing);

    let builtin = FontDefinitions::default();
    let mut definitions = FontDefinitions::empty();
    let mut bind = |family: FontFamily, faces: Vec<&(String, FontData)>| {
        // Without a usable font the family starts with egui's own.
        let names = if faces.is_empty() {
            let own = &builtin.families[if family == FontFamily::Monospace {
                &FontFamily::Monospace
            } else {
                &FontFamily::Proportional
            }];
            for name in own {
                definitions
                    .font_data
                    .insert(name.clone(), builtin.font_data[name].clone());
            }
            own.clone()
        } else {
            let mut names = Vec::new();
            for (name, data) in faces {
                definitions
                    .font_data
                    .insert(name.clone(), Arc::new(data.clone()));
                if !names.contains(name) {
                    names.push(name.clone());
                }
            }
            names
        };
        definitions.families.insert(family, names);
    };
    bind(FontFamily::Proportional, interface.regular.iter().collect());
    // A family without a bold face shows its titles in the regular one. The
    // fonts that cover other scripts come through the provider: in their bold
    // face for this family when they have one, read only when a bold text
    // uses a character of theirs.
    bind(
        FontFamily::Name(STRONG.into()),
        interface
            .bold
            .iter()
            .chain(&interface.regular)
            .take(1)
            .collect(),
    );
    bind(FontFamily::Monospace, log.regular.iter().collect());
    ctx.set_fonts(definitions);

    let interface_list: Vec<String> = std::iter::once(interface.family.clone())
        .chain(INTERFACE_FALLBACKS.map(String::from))
        .collect();
    let log_list = std::iter::once(LOG_FALLBACK.to_string())
        .chain(interface_list.iter().cloned())
        .collect();
    ctx.set_font_providers(vec![Arc::new(Fallbacks {
        interface: interface_list,
        log: log_list,
        builtin,
    })]);

    tracing::info!(
        elapsed_ms = started.elapsed().as_millis() as u64,
        held_bytes = held_bytes(),
        "fonts installed"
    );
    missing
}

/// Installs the fonts again only when a font setting changed, so a change of
/// the size alone, or of anything else in `[gui]`, reads no file.
#[derive(Default)]
pub struct FontState {
    installed_for: Option<(String, String)>,
}

impl FontState {
    /// Installs the fonts of `gui` unless they are installed already. Gives
    /// the names that could not be used after an installation, and `None`
    /// when nothing was done, so that a missing font is told once.
    pub fn sync(&mut self, ctx: &egui::Context, gui: &Gui) -> Option<Vec<String>> {
        let key = (gui.font_family.clone(), gui.log_font_family.clone());
        if self.installed_for.as_ref() == Some(&key) {
            return None;
        }
        self.installed_for = Some(key);
        Some(install(ctx, gui))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A font file that every machine has: one of egui's own, written out.
    fn font_file(dir: &std::path::Path) -> PathBuf {
        let path = dir.join("builtin.ttf");
        let builtin = FontDefinitions::default();
        std::fs::write(&path, builtin.font_data["Ubuntu-Light"].bytes()).unwrap();
        path
    }

    #[test]
    fn a_face_that_egui_cannot_parse_is_refused_with_no_panic() {
        let dir = tempfile::tempdir().unwrap();
        let good = font_file(dir.path());

        let garbage = dir.path().join("garbage.ttf");
        std::fs::write(&garbage, vec![0x5a_u8; 4096]).unwrap();
        let empty = dir.path().join("empty.ttf");
        std::fs::write(&empty, b"").unwrap();
        // Cut short, the file still has a table directory that `from_index`
        // accepts; egui would divide by the size of 0 that it finds.
        let whole = std::fs::read(&good).unwrap();
        let mut cut = Vec::new();
        for (name, length) in [("header.ttf", 20), ("tables.ttf", 2000)] {
            let path = dir.path().join(name);
            std::fs::write(&path, &whole[..length]).unwrap();
            cut.push(path);
        }
        for path in [garbage, empty].into_iter().chain(cut) {
            let face = FontFace { path, index: 0 };
            assert!(load(&face).is_none(), "{face:?}");
            // Refused once; the file is not read again.
            assert!(files().unusable.contains(&face));
        }
        // A face number that the file does not have.
        let face = FontFace {
            path: good.clone(),
            index: 7,
        };
        assert!(load(&face).is_none());
        // A file that is not there.
        let face = FontFace {
            path: dir.path().join("gone.ttf"),
            index: 0,
        };
        assert!(load(&face).is_none());

        let (name, data) = load(&FontFace {
            path: good,
            index: 0,
        })
        .expect("a font file that parses is accepted");
        assert!(has_glyph(&data, 'M'));
        assert!(!has_glyph(&data, '한'));
        assert!(name.ends_with("builtin.ttf#0"), "{name}");
    }

    #[test]
    fn the_bytes_of_a_file_are_shared_while_they_are_in_use() {
        let dir = tempfile::tempdir().unwrap();
        let face = FontFace {
            path: font_file(dir.path()),
            index: 0,
        };
        let (_, first) = load(&face).unwrap();
        let (_, second) = load(&face).unwrap();
        assert!(Arc::ptr_eq(&first.font, &second.font));
        // Once nobody uses the file, its bytes are freed and the next use reads it again.
        let weak = Arc::downgrade(&first.font);
        drop((first, second));
        assert_eq!(weak.strong_count(), 0);
    }
}
