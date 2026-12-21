//! What a drop or a paste hands over, before any URL is taken from it. The
//! host copies the data and does no parsing, so these types only carry bytes
//! and counts.

use std::path::PathBuf;

/// The formats that one drop offered, as raw bytes of the wire format, and the
/// files it listed. A format that was not offered, or was larger than the
/// capture limit, is `None`.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Captured {
    /// `UniformResourceLocatorW`: UTF-16LE.
    pub url_w: Option<Vec<u8>>,
    /// `text/x-moz-url`: UTF-16LE, the URL on the first line.
    pub moz_url: Option<Vec<u8>>,
    /// `CF_UNICODETEXT`: UTF-16LE.
    pub text_w: Option<Vec<u8>>,
    /// `UniformResourceLocator`: the ANSI bytes.
    pub url_a: Option<Vec<u8>>,
    /// The paths of `CF_HDROP`, at most 64.
    pub paths: Vec<PathBuf>,
    /// Paths beyond the limit.
    pub skipped_paths: usize,
    /// Formats that were left out because they were too large.
    pub too_large: usize,
}

/// The input of one registration.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum UrlInput {
    Dropped(Captured),
    /// The clipboard: its text, and its HTML when it has any.
    Pasted {
        text: String,
        html: Option<String>,
    },
}

/// A dropped file that was read.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ReadFile {
    pub path: PathBuf,
    pub bytes: Vec<u8>,
}

/// The downloadable URLs of one input, in the order of their formats.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Found {
    pub urls: Vec<String>,
}
