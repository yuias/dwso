//! What a drop or a paste hands over, before any URL is taken from it. The
//! host copies the data and does no parsing, so these types only carry bytes
//! and counts.

use crate::util::url_input::{
    MAX_URLS_PER_REGISTRATION, decode_text_file, is_valid_download_url, parse_internet_shortcut,
    parse_url_text,
};
use std::collections::HashSet;
use std::fs::File;
use std::io::Read;
use std::path::{Path, PathBuf};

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

/// The largest file that [`read_files`] reads.
pub const MAX_FILE_BYTES: u64 = 1024 * 1024;

/// Files that [`read_files`] did not return.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct FileSkips {
    /// Directories, other extensions and files that could not be read.
    pub other: usize,
    /// `.url` and `.txt` files above [`MAX_FILE_BYTES`].
    pub too_large: usize,
}

/// The URLs of one input: the first format that has a downloadable URL wins,
/// in the order `UniformResourceLocatorW`, `text/x-moz-url`, `CF_HDROP` (as
/// `files`), `CF_UNICODETEXT`, `UniformResourceLocator`. For a paste, the URLs
/// of its text, and only if there are none, the links of its HTML.
///
/// The bytes come from another program, so any length and content is accepted.
pub fn urls_from(input: &UrlInput, files: &[ReadFile]) -> Found {
    let urls = match input {
        UrlInput::Pasted { text, html } => {
            let urls = parse_url_text(text);
            match html {
                Some(html) if urls.is_empty() => html_links(html),
                _ => urls,
            }
        }
        UrlInput::Dropped(captured) => {
            let from_utf16 = |bytes: &Option<Vec<u8>>| {
                bytes
                    .as_deref()
                    .map(|bytes| parse_url_text(&decode_utf16le_to_nul(bytes)))
                    .unwrap_or_default()
            };
            let mut found = from_utf16(&captured.url_w);
            if found.is_empty() {
                // Line 1 is the URL and line 2 the title, which may look like a URL.
                found = captured
                    .moz_url
                    .as_deref()
                    .and_then(|bytes| {
                        let text = decode_utf16le_to_nul(bytes);
                        text.lines().next().map(parse_url_text)
                    })
                    .unwrap_or_default();
            }
            if found.is_empty() {
                found = urls_from_files(files);
            }
            if found.is_empty() {
                found = from_utf16(&captured.text_w);
            }
            if found.is_empty() {
                found = captured
                    .url_a
                    .as_deref()
                    .map(|bytes| {
                        let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
                        parse_url_text(&String::from_utf8_lossy(&bytes[..end]))
                    })
                    .unwrap_or_default();
            }
            found
        }
    };
    Found { urls }
}

/// UTF-16LE up to its first NUL. An odd last byte is dropped and an unpaired
/// surrogate becomes U+FFFD. The data that follows a NUL can be unrelated
/// memory, because the global block may be larger than the text.
fn decode_utf16le_to_nul(bytes: &[u8]) -> String {
    let (pairs, _) = bytes.as_chunks::<2>();
    let units: Vec<u16> = pairs
        .iter()
        .map(|&pair| u16::from_le_bytes(pair))
        .take_while(|&unit| unit != 0)
        .collect();
    String::from_utf16_lossy(&units)
}

/// The URLs of the `.url` and `.txt` files together, without duplicates and
/// at most one beyond [`MAX_URLS_PER_REGISTRATION`].
fn urls_from_files(files: &[ReadFile]) -> Vec<String> {
    let mut seen = HashSet::new();
    let mut urls = Vec::new();
    for file in files {
        let text = decode_text_file(&file.bytes);
        let found = match extension_of(&file.path).as_deref() {
            Some("url") => parse_internet_shortcut(&text).into_iter().collect(),
            Some("txt") => parse_url_text(&text),
            _ => Vec::new(),
        };
        for url in found {
            if urls.len() > MAX_URLS_PER_REGISTRATION {
                return urls;
            }
            if seen.insert(url.clone()) {
                urls.push(url);
            }
        }
    }
    urls
}

fn extension_of(path: &Path) -> Option<String> {
    Some(path.extension()?.to_str()?.to_ascii_lowercase())
}

/// The `href` of every `<a>` in `fragment`, in order and without duplicates.
/// A value may be in double quotes, in single quotes or bare, the attribute
/// name is case-insensitive, and character references are decoded. Only
/// downloadable URLs without whitespace are returned. A tag or a value that
/// the fragment cuts off is ignored.
pub fn html_links(fragment: &str) -> Vec<String> {
    let bytes = fragment.as_bytes();
    let mut links = Vec::new();
    let mut seen = HashSet::new();
    let mut pos = 0;
    while let Some(offset) = bytes[pos..].iter().position(|&b| b == b'<') {
        let tag = pos + offset + 1;
        if bytes[tag..].starts_with(b"!--") {
            // A commented-out link is not a link.
            match fragment[tag..].find("-->") {
                Some(end) => pos = tag + end + 3,
                None => break,
            }
            continue;
        }
        let is_anchor = bytes
            .get(tag)
            .is_some_and(|b| b.eq_ignore_ascii_case(&b'a'))
            && bytes.get(tag + 1).is_some_and(u8::is_ascii_whitespace);
        if !is_anchor {
            pos = tag;
            continue;
        }
        let (href, end) = href_of_tag(bytes, tag + 1);
        pos = end;
        if let Some(raw) = href {
            let url = decode_entities(raw).trim().to_string();
            if is_valid_download_url(&url)
                && !url.contains(char::is_whitespace)
                && seen.insert(url.clone())
            {
                links.push(url);
            }
        }
    }
    links
}

/// The raw value of the first `href` attribute of the tag whose attributes
/// begin at `pos`, and the position after the scanned text. `None` when the
/// tag has no `href`, or ends before the value does.
fn href_of_tag(bytes: &[u8], mut pos: usize) -> (Option<&str>, usize) {
    let mut href = None;
    loop {
        while bytes
            .get(pos)
            .is_some_and(|b| b.is_ascii_whitespace() || *b == b'/')
        {
            pos += 1;
        }
        match bytes.get(pos) {
            None => return (None, pos),
            Some(b'>') => return (href, pos + 1),
            Some(_) => {}
        }
        let name_start = pos;
        while bytes
            .get(pos)
            .is_some_and(|b| !b.is_ascii_whitespace() && !matches!(b, b'=' | b'>' | b'/'))
        {
            pos += 1;
        }
        let name = &bytes[name_start..pos];
        while bytes.get(pos).is_some_and(u8::is_ascii_whitespace) {
            pos += 1;
        }
        if bytes.get(pos) != Some(&b'=') {
            continue;
        }
        pos += 1;
        while bytes.get(pos).is_some_and(u8::is_ascii_whitespace) {
            pos += 1;
        }
        let (start, end) = match bytes.get(pos) {
            None => return (None, pos),
            Some(&quote @ (b'"' | b'\'')) => {
                let Some(len) = bytes[pos + 1..].iter().position(|&b| b == quote) else {
                    return (None, bytes.len());
                };
                let range = (pos + 1, pos + 1 + len);
                pos += len + 2;
                range
            }
            Some(_) => {
                let start = pos;
                while bytes
                    .get(pos)
                    .is_some_and(|b| !b.is_ascii_whitespace() && *b != b'>')
                {
                    pos += 1;
                }
                if pos == bytes.len() {
                    // No `>` or space after a bare value: it may be cut off.
                    return (None, pos);
                }
                (start, pos)
            }
        };
        if href.is_none() && name.eq_ignore_ascii_case(b"href") {
            // `start..end` lies between ASCII bytes (quotes, spaces or `>`),
            // so it is on character boundaries of the UTF-8 source.
            href = std::str::from_utf8(&bytes[start..end]).ok();
        }
    }
}

/// Replaces `&amp; &quot; &lt; &gt; &apos;` and `&#N;` and `&#xN;`. A
/// reference without `;`, an unknown one and a number that is no character
/// stay as written. The result is not decoded a second time.
fn decode_entities(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut rest = text;
    while let Some(amp) = rest.find('&') {
        out.push_str(&rest[..amp]);
        rest = &rest[amp..];
        // The longest reference that is decoded is `&#x10FFFF;`.
        let decoded = rest
            .bytes()
            .take(10)
            .position(|b| b == b';')
            .and_then(|semi| {
                let name = &rest[1..semi];
                let ch = match name {
                    "amp" => '&',
                    "quot" => '"',
                    "lt" => '<',
                    "gt" => '>',
                    "apos" => '\'',
                    _ => {
                        let number = name.strip_prefix('#')?;
                        // `from_str_radix` also takes a sign, which is no digit here.
                        let (digits, radix) = match number.strip_prefix(['x', 'X']) {
                            Some(hex) => (hex, 16),
                            None => (number, 10),
                        };
                        if digits.is_empty() || !digits.chars().all(|c| c.is_digit(radix)) {
                            return None;
                        }
                        let code = u32::from_str_radix(digits, radix).ok()?;
                        char::from_u32(code).filter(|&c| c != '\0')?
                    }
                };
                Some((ch, semi + 1))
            });
        match decoded {
            Some((ch, len)) => {
                out.push(ch);
                rest = &rest[len..];
            }
            None => {
                out.push('&');
                rest = &rest[1..];
            }
        }
    }
    out.push_str(rest);
    out
}

/// Reads the `.url` and `.txt` files (any case) of `paths` that are at most
/// [`MAX_FILE_BYTES`]. It blocks, so a caller on an async runtime runs it in
/// `spawn_blocking`.
pub fn read_files(paths: &[PathBuf]) -> (Vec<ReadFile>, FileSkips) {
    let mut files = Vec::new();
    let mut skips = FileSkips::default();
    for path in paths {
        if !matches!(extension_of(path).as_deref(), Some("url" | "txt")) {
            skips.other += 1;
            continue;
        }
        let Ok(file) = File::open(path) else {
            skips.other += 1;
            continue;
        };
        match file.metadata() {
            Ok(meta) if meta.is_file() => {
                if meta.len() > MAX_FILE_BYTES {
                    skips.too_large += 1;
                    continue;
                }
            }
            _ => {
                skips.other += 1;
                continue;
            }
        }
        // The file can grow after the size check, so the read has its own limit.
        let mut bytes = Vec::new();
        if file
            .take(MAX_FILE_BYTES + 1)
            .read_to_end(&mut bytes)
            .is_err()
        {
            skips.other += 1;
        } else if bytes.len() as u64 > MAX_FILE_BYTES {
            skips.too_large += 1;
        } else {
            files.push(ReadFile {
                path: path.clone(),
                bytes,
            });
        }
    }
    (files, skips)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn utf16(text: &str) -> Vec<u8> {
        text.encode_utf16().flat_map(u16::to_le_bytes).collect()
    }

    fn dropped(captured: Captured, files: &[ReadFile]) -> Vec<String> {
        urls_from(&UrlInput::Dropped(captured), files).urls
    }

    fn pasted(text: &str, html: Option<&str>) -> Vec<String> {
        let input = UrlInput::Pasted {
            text: text.to_string(),
            html: html.map(str::to_string),
        };
        urls_from(&input, &[]).urls
    }

    #[test]
    fn a_drop_takes_the_first_format_with_a_downloadable_url() {
        // A linked image: the URL formats hold the link target, the text the image.
        let linked_image = Captured {
            url_w: Some(utf16("https://example.com/page.zip")),
            text_w: Some(utf16("https://example.com/image.png")),
            ..Captured::default()
        };
        assert_eq!(dropped(linked_image, &[]), ["https://example.com/page.zip"]);

        // The title in line 2 of the Mozilla format is not a URL to add.
        let moz = Captured {
            moz_url: Some(utf16(
                "https://example.com/a.zip\nhttps://example.com/title",
            )),
            ..Captured::default()
        };
        assert_eq!(dropped(moz, &[]), ["https://example.com/a.zip"]);

        // `file:///` is no download address, so the next format is used.
        let local = Captured {
            url_w: Some(utf16("file:///page.html")),
            moz_url: Some(utf16("file:///page.html\ntitle")),
            text_w: Some(utf16(
                "https://example.com/a.zip\r\nhttps://example.com/b.zip",
            )),
            url_a: Some(b"file:///page.html".to_vec()),
            ..Captured::default()
        };
        assert_eq!(
            dropped(local, &[]),
            ["https://example.com/a.zip", "https://example.com/b.zip"]
        );

        let ansi_only = Captured {
            url_a: Some(b"https://example.com/c.zip\0unrelated".to_vec()),
            ..Captured::default()
        };
        assert_eq!(dropped(ansi_only, &[]), ["https://example.com/c.zip"]);
        assert!(dropped(Captured::default(), &[]).is_empty());
    }

    #[test]
    fn odd_or_broken_bytes_give_no_panic_and_what_is_readable() {
        // The text ends at the first NUL; the block after it is not read.
        let mut with_garbage = utf16("https://example.com/a.zip");
        with_garbage.extend_from_slice(&[0, 0]);
        with_garbage.extend(utf16("https://example.com/after"));
        let cut = Captured {
            text_w: Some(with_garbage),
            ..Captured::default()
        };
        assert_eq!(dropped(cut, &[]), ["https://example.com/a.zip"]);

        // No NUL, an odd length and an unpaired surrogate before the URL.
        let mut odd = utf16("\u{1F600}");
        odd.truncate(2); // the high surrogate alone
        odd.extend(utf16(" https://example.com/b.zip"));
        odd.push(0x41);
        let broken = Captured {
            text_w: Some(odd),
            url_a: Some(vec![0xFF, 0xFE, 0xD8]),
            ..Captured::default()
        };
        assert_eq!(dropped(broken, &[]), ["https://example.com/b.zip"]);

        let tiny = Captured {
            url_w: Some(vec![0x68]),
            moz_url: Some(Vec::new()),
            text_w: Some(vec![0, 0]),
            ..Captured::default()
        };
        assert!(dropped(tiny, &[]).is_empty());
    }

    #[test]
    fn files_give_their_urls_and_the_others_are_counted() {
        let dir = tempfile::TempDir::new().unwrap();
        let write = |name: &str, content: &[u8]| {
            let path = dir.path().join(name);
            std::fs::write(&path, content).unwrap();
            path
        };
        let paths = vec![
            write(
                "a.url",
                b"[InternetShortcut]\r\nURL=https://example.com/a.zip\r\n",
            ),
            write(
                "B.TXT",
                b"https://example.com/b.zip\nhttps://example.com/c.zip",
            ),
            write("pack.zip", b"PK"),
            write("big.txt", &vec![b'x'; MAX_FILE_BYTES as usize + 1]),
            dir.path().to_path_buf(),
            dir.path().join("missing.txt"),
        ];

        let (files, skips) = read_files(&paths);

        assert_eq!(
            skips,
            FileSkips {
                other: 3,
                too_large: 1
            }
        );
        assert_eq!(files.len(), 2);
        let input = UrlInput::Dropped(Captured {
            paths,
            ..Captured::default()
        });
        assert_eq!(
            urls_from(&input, &files).urls,
            [
                "https://example.com/a.zip",
                "https://example.com/b.zip",
                "https://example.com/c.zip"
            ]
        );
    }

    #[test]
    fn a_paste_reads_the_html_only_when_its_text_has_no_url() {
        let html = concat!(
            r#"<p><A class=x HREF="https://example.com/a?x=1&amp;y=2">first</A> "#,
            "<a href='https://example.com/b.zip'>second</a> ",
            "<a href=https://example.com/c.zip>third</a> ",
            r#"<a href="https://example.com/a?x=1&#38;y=2">again</a> "#,
            r#"<a href="javascript:void(0)">js</a> <a href="/relative">rel</a> "#,
            r#"<abbr href="https://example.com/not-a-link">x</abbr> "#,
            r#"<!-- <a href="https://example.com/old"> -->"#,
        );
        // Two links whose text is no URL.
        assert_eq!(
            pasted("first second", Some(html)),
            [
                "https://example.com/a?x=1&y=2",
                "https://example.com/b.zip",
                "https://example.com/c.zip"
            ]
        );
        assert_eq!(
            pasted("see https://example.com/t.zip", Some(html)),
            ["https://example.com/t.zip"]
        );
        assert!(pasted("no link", None).is_empty());
    }

    #[test]
    fn html_cut_inside_a_tag_or_an_entity_gives_no_panic() {
        for cut in [
            "<",
            "<a",
            "<a ",
            "<a href",
            "<a href=",
            r#"<a href=""#,
            r#"<a href="https://exa"#,
            "<a href=https://example.com/x",
            "<a href='https://example.com/x'",
            "<!-- <a href",
            "<a href=\"&#",
            "<a href=\"&#x",
            "<a href=\"&#xFFFFFFFFFF;\">",
            "<a href=\"&amp",
            "<a href=\"日本語&",
            "日本<a\u{3000}href=\"https://example.com/日\u{3000}",
        ] {
            assert!(html_links(cut).is_empty(), "{cut}");
        }
        // A reference that is no character stays as written; the rest is kept.
        assert_eq!(
            html_links(r#"<a href="https://example.com/?a=&#0;&#x110000;&#+65;&lt;&bogus;">"#),
            ["https://example.com/?a=&#0;&#x110000;&#+65;<&bogus;"]
        );
    }
}
