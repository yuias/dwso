//! The clipboard for a paste: the text and the HTML that it holds now, and the
//! request that these make. The read runs on the window's thread, when the
//! user pastes, and takes the clipboard only for as long as arboard needs for
//! one format.
//!
//! arboard 3.7 gives the HTML of `CF_HTML` as the fragment between its
//! `StartFragment` and `EndFragment` offsets, without the header of the
//! format, so the links of it are those of the copied part of the page.

use crate::ui::intent::Intent;
use crate::ui::url_source::UrlInput;
use arboard::{Clipboard, Error};
use std::time::{Duration, Instant};

/// How many times a format is read while another program holds the clipboard.
const ATTEMPTS: u32 = 3;

/// The time after which a held clipboard is given up on, for both formats
/// together. A read that began before it may end a little later.
const BUDGET: Duration = Duration::from_millis(100);

/// Larger text is dropped after it was read, so that it is not sent through the
/// channel to the core: it is not a few links. The same limit as for a drop.
const MAX_BYTES: usize = 1024 * 1024;

/// What the clipboard held at the moment of the paste.
#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct Contents {
    pub text: Option<String>,
    pub html: Option<String>,
}

/// Reads one format. A clipboard that another program holds is tried again;
/// a format that is not there, or that cannot be read, is `None`.
fn read_format(
    deadline: Instant,
    format: &str,
    mut get: impl FnMut() -> Result<String, Error>,
) -> Option<String> {
    for attempt in 1..=ATTEMPTS {
        match get() {
            Ok(value) if value.len() <= MAX_BYTES => return Some(value),
            Ok(value) => {
                tracing::warn!(
                    "the {format} of the clipboard is too large: {} bytes",
                    value.len()
                );
                return None;
            }
            Err(Error::ClipboardOccupied) => {
                if attempt == ATTEMPTS || Instant::now() >= deadline {
                    tracing::warn!("the clipboard is in use by another program: no {format} read");
                    return None;
                }
            }
            // The format is not on the clipboard.
            Err(error) => {
                tracing::debug!("no {format} on the clipboard: {error}");
                return None;
            }
        }
    }
    None
}

/// Reads the text and the HTML of the clipboard. They share one budget, so a
/// clipboard that another program holds costs one wait and not two. arboard
/// itself waits a few milliseconds between its tries to open the clipboard.
pub fn read() -> Contents {
    let mut clipboard = match Clipboard::new() {
        Ok(clipboard) => clipboard,
        Err(error) => {
            tracing::warn!("the clipboard cannot be opened: {error}");
            return Contents::default();
        }
    };
    let deadline = Instant::now() + BUDGET;
    let text = read_format(deadline, "text", || clipboard.get_text());
    let html = read_format(deadline, "html", || clipboard.get().html());
    Contents { text, html }
}

/// The request for the content of a paste. A clipboard with neither format
/// gives a request with no text, which the core answers with "no download URL
/// found", as it does for a text without one.
pub fn paste_intent(contents: Contents, folder: String) -> Intent {
    Intent::Register {
        input: UrlInput::Pasted {
            text: contents.text.unwrap_or_default(),
            html: contents.html.filter(|html| !html.is_empty()),
        },
        folder,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_paste_carries_the_text_and_the_html_and_an_empty_clipboard_is_a_paste_of_nothing() {
        let both = Contents {
            text: Some("see the page".to_string()),
            html: Some(r#"<a href="https://example.com/a.zip">a</a>"#.to_string()),
        };
        let Intent::Register { input, folder } = paste_intent(both.clone(), "k1".to_string())
        else {
            panic!("a paste registers its links");
        };
        assert_eq!(folder, "k1");
        assert_eq!(
            input,
            UrlInput::Pasted {
                text: both.text.unwrap(),
                html: both.html,
            }
        );

        let Intent::Register { input, .. } = paste_intent(Contents::default(), "k1".to_string())
        else {
            panic!("a paste registers its links");
        };
        assert_eq!(
            input,
            UrlInput::Pasted {
                text: String::new(),
                html: None
            }
        );
        // An empty HTML is no HTML.
        let empty_html = Contents {
            text: None,
            html: Some(String::new()),
        };
        let Intent::Register { input, .. } = paste_intent(empty_html, "k1".to_string()) else {
            panic!("a paste registers its links");
        };
        assert_eq!(
            input,
            UrlInput::Pasted {
                text: String::new(),
                html: None
            }
        );
    }

    #[test]
    fn the_links_of_the_html_fragment_that_arboard_gives_are_found() {
        // The fragment of CF_HTML as arboard returns it: no header of the
        // format, only the part that was copied.
        let fragment = concat!(
            "<a href=\"https://example.com/a.zip\">a</a> and ",
            "<a class=x href='https://example.com/b.zip'>b</a>"
        );
        let contents = Contents {
            text: Some("a and b".to_string()),
            html: Some(fragment.to_string()),
        };
        let Intent::Register { input, .. } = paste_intent(contents, "k1".to_string()) else {
            panic!("a paste registers its links");
        };
        // The text has no URL, so the links of the HTML are the ones.
        let found = crate::ui::url_source::urls_from(&input, &[]);
        assert_eq!(
            found.urls,
            ["https://example.com/a.zip", "https://example.com/b.zip"]
        );
    }

    #[test]
    fn a_held_clipboard_is_tried_three_times_and_a_missing_format_once() {
        let later = Instant::now() + Duration::from_secs(60);
        let mut calls = 0;
        let value = read_format(later, "text", || {
            calls += 1;
            if calls < 3 {
                Err(Error::ClipboardOccupied)
            } else {
                Ok("links".to_string())
            }
        });
        assert_eq!((value.as_deref(), calls), (Some("links"), 3));

        let mut calls = 0;
        let value = read_format(later, "text", || {
            calls += 1;
            Err(Error::ClipboardOccupied)
        });
        assert_eq!((value, calls), (None, 3));

        // The format is not there: no second try.
        let mut calls = 0;
        let value = read_format(later, "html", || {
            calls += 1;
            Err(Error::ContentNotAvailable)
        });
        assert_eq!((value, calls), (None, 1));

        // A budget that is spent ends the tries early.
        let mut calls = 0;
        let value = read_format(Instant::now(), "text", || {
            calls += 1;
            Err(Error::ClipboardOccupied)
        });
        assert_eq!((value, calls), (None, 1));

        // Text that is not a few links is not read.
        let value = read_format(later, "text", || Ok("x".repeat(MAX_BYTES + 1)));
        assert_eq!(value, None);
    }
}
