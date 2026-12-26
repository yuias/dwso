//! Finds the files of installed fonts through DirectWrite. Only the lookup is
//! here: reading and checking the files is `fonts.rs`.
//!
//! Every function makes its own factory instead of keeping one. The factory
//! is shared by the process and cheap to get, and its interface may be moved
//! between threads but not used from two at once.

use std::ffi::OsString;
use std::os::windows::ffi::OsStringExt;
use std::path::PathBuf;
use windows::Win32::Globalization::GetUserDefaultLocaleName;
use windows::Win32::Graphics::DirectWrite::{
    DWRITE_FACTORY_TYPE_SHARED, DWRITE_FONT_SIMULATIONS_NONE, DWRITE_FONT_STRETCH_NORMAL,
    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_WEIGHT, DWRITE_FONT_WEIGHT_NORMAL,
    DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_READING_DIRECTION, DWRITE_READING_DIRECTION_LEFT_TO_RIGHT,
    DWriteCreateFactory, IDWriteFactory2, IDWriteFont, IDWriteFontCollection, IDWriteFontFamily,
    IDWriteLocalFontFileLoader, IDWriteLocalizedStrings, IDWriteNumberSubstitution,
    IDWriteTextAnalysisSource, IDWriteTextAnalysisSource_Impl,
};
use windows::Win32::UI::WindowsAndMessaging::{
    NONCLIENTMETRICSW, SPI_GETNONCLIENTMETRICS, SYSTEM_PARAMETERS_INFO_UPDATE_FLAGS,
    SystemParametersInfoW,
};
use windows::core::{BOOL, Interface, OutRef, PCWSTR, implement};

/// A face in a font file. `index` selects the face of a `.ttc` collection and
/// is 0 for a single font.
#[derive(Debug, Clone, PartialEq, Eq, Hash)]
pub struct FontFace {
    pub path: PathBuf,
    pub index: u32,
}

/// The lowest weight that counts as bold, and the highest. A heavier face
/// (Black) would change the look of a title too much.
const BOLD_WEIGHTS: std::ops::RangeInclusive<i32> = 600..=700;

/// What Windows gives when it names no message font.
const FALLBACK_MESSAGE_FONT: &str = "Segoe UI";

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(std::iter::once(0)).collect()
}

fn from_wide(text: &[u16]) -> String {
    let end = text.iter().position(|&c| c == 0).unwrap_or(text.len());
    String::from_utf16_lossy(&text[..end])
}

/// The language of the user, ended by a zero. Empty text if Windows has none.
fn user_locale() -> Vec<u16> {
    let mut name = [0_u16; 85];
    // SAFETY: the buffer is as long as the call is told.
    let length = unsafe { GetUserDefaultLocaleName(&mut name) };
    if length <= 0 {
        return vec![0];
    }
    name[..length as usize].to_vec()
}

/// The family of the font that Windows uses for message boxes and dialogs, as
/// the user set it ("Segoe UI" on most machines, "Yu Gothic UI" on some
/// Japanese ones). "Segoe UI" if Windows gives none.
pub fn message_font_family() -> String {
    let mut metrics = NONCLIENTMETRICSW {
        cbSize: size_of::<NONCLIENTMETRICSW>() as u32,
        ..Default::default()
    };
    // SAFETY: `metrics` has the size that `cbSize` tells.
    let read = unsafe {
        SystemParametersInfoW(
            SPI_GETNONCLIENTMETRICS,
            metrics.cbSize,
            Some((&raw mut metrics).cast()),
            SYSTEM_PARAMETERS_INFO_UPDATE_FLAGS(0),
        )
    };
    let name = if read.is_ok() {
        from_wide(&metrics.lfMessageFont.lfFaceName)
    } else {
        String::new()
    };
    if name.is_empty() {
        FALLBACK_MESSAGE_FONT.to_string()
    } else {
        name
    }
}

/// The name of `strings` in `locale`, else in US English, else the first.
fn localized(strings: &IDWriteLocalizedStrings, locale: &[u16]) -> Option<String> {
    let mut index = 0;
    let mut exists = BOOL(0);
    // SAFETY: the locale ends with a zero; the outputs are valid places.
    unsafe {
        let found = strings
            .FindLocaleName(PCWSTR(locale.as_ptr()), &mut index, &mut exists)
            .is_ok()
            && exists.as_bool();
        if !found {
            let english = wide("en-US");
            let found = strings
                .FindLocaleName(PCWSTR(english.as_ptr()), &mut index, &mut exists)
                .is_ok()
                && exists.as_bool();
            if !found {
                index = 0;
            }
        }
        string_at(strings, index)
    }
}

/// # Safety
/// `index` is below the count of `strings`, or the call fails.
unsafe fn string_at(strings: &IDWriteLocalizedStrings, index: u32) -> Option<String> {
    // SAFETY: the buffer holds the length that DirectWrite named and the zero.
    unsafe {
        let length = strings.GetStringLength(index).ok()?;
        let mut buffer = vec![0_u16; length as usize + 1];
        strings.GetString(index, &mut buffer).ok()?;
        Some(from_wide(&buffer))
    }
}

/// The system's fonts, as DirectWrite sees them.
struct System {
    factory: IDWriteFactory2,
    collection: IDWriteFontCollection,
}

impl System {
    fn new() -> Option<Self> {
        // SAFETY: plain calls with valid outputs.
        unsafe {
            let factory: IDWriteFactory2 = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED).ok()?;
            let mut collection = None;
            factory
                .GetSystemFontCollection(&mut collection, false)
                .ok()?;
            Some(Self {
                factory,
                collection: collection?,
            })
        }
    }

    /// The family that goes by `name` in any language.
    fn family(&self, name: &str) -> Option<IDWriteFontFamily> {
        let name = wide(name);
        let mut index = 0;
        let mut exists = BOOL(0);
        // SAFETY: the name ends with a zero; the outputs are valid places.
        unsafe {
            self.collection
                .FindFamilyName(PCWSTR(name.as_ptr()), &mut index, &mut exists)
                .ok()?;
            if !exists.as_bool() {
                return None;
            }
            self.collection.GetFontFamily(index).ok()
        }
    }
}

/// The file and the face of `font`, if it comes from one local file.
fn face_of(font: &IDWriteFont) -> Option<FontFace> {
    // SAFETY: the reference key stays valid while `file` lives, and the path
    // buffer has the length that the loader named and the zero.
    unsafe {
        let face = font.CreateFontFace().ok()?;
        let mut count = 0;
        face.GetFiles(&mut count, None).ok()?;
        if count != 1 {
            return None;
        }
        let mut file = None;
        face.GetFiles(&mut count, Some(&raw mut file)).ok()?;
        let file = file?;
        // Fonts that are streamed from elsewhere have another loader.
        let loader: IDWriteLocalFontFileLoader = file.GetLoader().ok()?.cast().ok()?;
        let mut key = std::ptr::null_mut();
        let mut key_size = 0;
        file.GetReferenceKey(&mut key, &mut key_size).ok()?;
        let length = loader.GetFilePathLengthFromKey(key, key_size).ok()?;
        let mut path = vec![0_u16; length as usize + 1];
        loader.GetFilePathFromKey(key, key_size, &mut path).ok()?;
        Some(FontFace {
            path: PathBuf::from(OsString::from_wide(&path[..length as usize])),
            index: face.GetIndex(),
        })
    }
}

/// The face of `family` that is nearest to `weight`.
fn nearest(family: &IDWriteFontFamily, weight: DWRITE_FONT_WEIGHT) -> Option<IDWriteFont> {
    // SAFETY: plain call.
    unsafe {
        family
            .GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL)
            .ok()
    }
}

/// The face of `family` that `find` and `has_char` use: the regular one, or
/// with `bold` the one of weight 600 to 700, the semibold one where there is
/// one, as `--weight-strong` of the mock is 600. A family without such a face
/// gives `None` for `bold`: DirectWrite would otherwise answer with the nearest
/// face, or with the regular one made bold by smearing, which has no file of
/// its own.
fn face_font(family: &IDWriteFontFamily, bold: bool) -> Option<IDWriteFont> {
    let font = nearest(
        family,
        if bold {
            DWRITE_FONT_WEIGHT_SEMI_BOLD
        } else {
            DWRITE_FONT_WEIGHT_NORMAL
        },
    )?;
    // SAFETY: plain calls.
    if bold
        && unsafe {
            !BOLD_WEIGHTS.contains(&font.GetWeight().0)
                || font.GetSimulations() != DWRITE_FONT_SIMULATIONS_NONE
        }
    {
        return None;
    }
    Some(font)
}

/// The regular face of `family`, or with `bold` its bold one (see
/// `face_font`); the caller uses the regular face when there is none.
/// `family` may be a name in any language.
pub fn find(family: &str, bold: bool) -> Option<FontFace> {
    let system = System::new()?;
    face_of(&face_font(&system.family(family)?, bold)?)
}

/// Whether the regular face of `family`, or with `bold` its bold one, has a
/// glyph for `c`. It answers from DirectWrite's tables and does not read the
/// font file, so a long list of candidates can be tried without loading them.
pub fn has_char(family: &str, bold: bool, c: char) -> bool {
    let Some(system) = System::new() else {
        return false;
    };
    let Some(font) = system
        .family(family)
        .and_then(|family| face_font(&family, bold))
    else {
        return false;
    };
    // SAFETY: plain call.
    unsafe { font.HasCharacter(u32::from(c)) }
        .map(|has| has.as_bool())
        .unwrap_or(false)
}

/// The names of all installed families, in the language of the user, sorted
/// without regard to case, each once.
pub fn families() -> Vec<String> {
    let Some(system) = System::new() else {
        return Vec::new();
    };
    let locale = user_locale();
    // SAFETY: the index stays below the count.
    let mut names: Vec<String> = unsafe {
        (0..system.collection.GetFontFamilyCount())
            .filter_map(|index| {
                let family = system.collection.GetFontFamily(index).ok()?;
                localized(&family.GetFamilyNames().ok()?, &locale)
            })
            .collect()
    };
    names.sort_by_cached_key(|name| (name.to_lowercase(), name.clone()));
    names.dedup();
    names
}

/// The text that is given to the font fallback: one character.
#[implement(IDWriteTextAnalysisSource)]
struct Text {
    text: Vec<u16>,
    /// Ended by a zero, because the fallback keeps the pointer that it gets.
    locale: Vec<u16>,
}

impl IDWriteTextAnalysisSource_Impl for Text_Impl {
    fn GetTextAtPosition(
        &self,
        position: u32,
        text: *mut *mut u16,
        length: *mut u32,
    ) -> windows::core::Result<()> {
        let rest = self.text.get(position as usize..).unwrap_or_default();
        // SAFETY: DirectWrite passes valid places. The text outlives the call.
        unsafe {
            *text = if rest.is_empty() {
                std::ptr::null_mut()
            } else {
                rest.as_ptr().cast_mut()
            };
            *length = rest.len() as u32;
        }
        Ok(())
    }

    fn GetTextBeforePosition(
        &self,
        position: u32,
        text: *mut *mut u16,
        length: *mut u32,
    ) -> windows::core::Result<()> {
        let before = self.text.get(..position as usize).unwrap_or_default();
        // SAFETY: as in `GetTextAtPosition`.
        unsafe {
            *text = if before.is_empty() {
                std::ptr::null_mut()
            } else {
                before.as_ptr().cast_mut()
            };
            *length = before.len() as u32;
        }
        Ok(())
    }

    fn GetParagraphReadingDirection(&self) -> DWRITE_READING_DIRECTION {
        DWRITE_READING_DIRECTION_LEFT_TO_RIGHT
    }

    fn GetLocaleName(
        &self,
        position: u32,
        length: *mut u32,
        locale: *mut *mut u16,
    ) -> windows::core::Result<()> {
        // SAFETY: as in `GetTextAtPosition`.
        unsafe {
            *locale = self.locale.as_ptr().cast_mut();
            *length = (self.text.len() as u32).saturating_sub(position);
        }
        Ok(())
    }

    fn GetNumberSubstitution(
        &self,
        position: u32,
        length: *mut u32,
        substitution: OutRef<IDWriteNumberSubstitution>,
    ) -> windows::core::Result<()> {
        // SAFETY: as in `GetTextAtPosition`.
        unsafe { *length = (self.text.len() as u32).saturating_sub(position) };
        substitution.write(None)
    }
}

/// The font that DirectWrite itself would draw `c` in when the font of the
/// text has no glyph for it, as Windows does for any program. Reaches
/// scripts that no listed font covers, such as Hangul.
pub fn fallback_for(c: char) -> Option<FontFace> {
    let system = System::new()?;
    let text: Vec<u16> = c.encode_utf16(&mut [0; 2]).to_vec();
    let length = text.len() as u32;
    let source: IDWriteTextAnalysisSource = Text {
        text,
        locale: user_locale(),
    }
    .into();
    let mut mapped_length = 0;
    let mut font = None;
    let mut scale = 0.0;
    // SAFETY: the source lives past the call; the outputs are valid places.
    unsafe {
        system
            .factory
            .GetSystemFontFallback()
            .ok()?
            .MapCharacters(
                &source,
                0,
                length,
                None::<&IDWriteFontCollection>,
                PCWSTR::null(),
                DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL,
                &mut mapped_length,
                &mut font,
                &mut scale,
            )
            .ok()?;
    }
    let font: IDWriteFont = font?;
    // SAFETY: plain call. DirectWrite may name a font without the glyph, and
    // reading a large file for nothing is what this avoids.
    if !unsafe { font.HasCharacter(u32::from(c)) }.ok()?.as_bool() {
        return None;
    }
    face_of(&font)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The face of `family`, or a printed note that the font is not installed.
    fn installed(family: &str) -> Option<FontFace> {
        let face = find(family, false);
        if face.is_none() {
            eprintln!("skipped: {family} is not installed on this machine");
        }
        face
    }

    #[test]
    fn the_message_font_and_consolas_are_files() {
        let message = message_font_family();
        assert!(!message.is_empty());
        for family in [message.as_str(), "Consolas"] {
            let Some(face) = installed(family) else {
                continue;
            };
            assert!(face.path.is_file(), "{family}: {face:?}");
        }
        // The message font is always installed.
        assert!(find(&message, false).is_some(), "{message}");
    }

    #[test]
    fn bold_is_a_second_face_or_nothing() {
        let Some(regular) = installed("Yu Gothic UI") else {
            return;
        };
        let bold = find("Yu Gothic UI", true).expect("Yu Gothic UI has a bold face");
        assert!(
            bold.path != regular.path || bold.index != regular.index,
            "{bold:?}"
        );
        assert!(has_char("Yu Gothic UI", true, 'ダ'));
        // A family with one face answers `None`, and not with its regular
        // face made bold.
        if let Some(only) = installed("Segoe UI Symbol") {
            let bold = find("Segoe UI Symbol", true);
            assert!(bold.as_ref().is_none_or(|bold| *bold != only), "{bold:?}");
        }
    }

    #[test]
    fn a_name_that_is_not_a_family_gives_nothing() {
        assert_eq!(find("No Such Family 3f9a1c", false), None);
        assert_eq!(find("No Such Family 3f9a1c", true), None);
        assert_eq!(find("", false), None);
        assert!(!has_char("No Such Family 3f9a1c", false, 'a'));
        assert!(!has_char("No Such Family 3f9a1c", true, 'a'));
    }

    #[test]
    fn the_families_are_listed_once_and_each_one_is_found() {
        let names = families();
        assert!(!names.is_empty());
        let unique: std::collections::HashSet<_> = names.iter().collect();
        assert_eq!(unique.len(), names.len(), "a name is listed twice");
        let lower: Vec<_> = names.iter().map(|name| name.to_lowercase()).collect();
        assert!(lower.is_sorted(), "the list is not sorted");
        // The names are those of the user's language, and `find` takes them.
        let message = message_font_family();
        let found = names
            .iter()
            .filter(|name| name.eq_ignore_ascii_case(&message))
            .count();
        assert!(found <= 1);
        let probe = names
            .iter()
            .find(|name| find(name, false).is_some())
            .expect("some listed family has a local file");
        assert!(find(probe, false).is_some());
    }

    #[test]
    fn a_name_in_another_language_finds_the_same_family() {
        // Any family that has a second name, as MS Gothic has a Japanese one.
        let Some(system) = System::new() else {
            return;
        };
        // SAFETY: indices stay below the counts.
        let pair = unsafe {
            (0..system.collection.GetFontFamilyCount()).find_map(|index| {
                let family = system.collection.GetFontFamily(index).ok()?;
                let strings = family.GetFamilyNames().ok()?;
                (strings.GetCount() > 1).then(|| {
                    let first = string_at(&strings, 0)?;
                    let other = (1..strings.GetCount())
                        .filter_map(|i| string_at(&strings, i))
                        .find(|other| *other != first)?;
                    Some((first, other))
                })?
            })
        };
        let Some((first, other)) = pair else {
            eprintln!("skipped: no installed family has a name in a second language");
            return;
        };
        assert_eq!(find(&first, false), find(&other, false), "{first} {other}");
    }

    #[test]
    fn the_fallback_for_hangul_is_a_file() {
        let face = fallback_for('한').expect("Windows names a font for Hangul");
        assert!(face.path.is_file(), "{face:?}");
        // A character that DirectWrite maps to the font of the text itself is
        // still answered with a file.
        assert!(fallback_for('a').is_none_or(|face| face.path.is_file()));
    }
}
