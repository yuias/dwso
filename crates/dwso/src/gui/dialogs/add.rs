//! The Add dialog: a URL and a referrer for one download, or for a range of
//! them. With the preview on, Add asks the server about the URL first and shows
//! what it says before anything is added.

use super::Env;
use crate::download::http_client::DownloadInfo;
use crate::gui::parts::{self, Field};
use crate::gui::style::tokens::{FACT_LABEL_WIDTH, LEADING_MD, SPACE_1, SPACE_2, SPACE_3, SPACE_5};
use crate::gui::view::Output;
use crate::gui::view::dialog::{self, Action, Button, Card};
use crate::ui::intent::Intent;
use crate::ui::item_edit::is_valid_referrer;
use crate::util::format::format_size;
use crate::util::url_expansion::{expand_url, has_range_pattern};
use crate::util::url_input::is_valid_download_url;
use egui::{Align, Id, Rect, Sense, TextStyle, Ui, pos2, vec2};

/// What is wrong with the input, shown under the field that it concerns.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Problem {
    Url,
    Range,
    Referrer,
}

/// What the URL says about a range: the part `[1-10]` of it, if it has one.
#[derive(Debug, Clone, PartialEq, Eq)]
enum Range {
    None,
    /// A pattern that expands to no URL: the end is before the start, or
    /// there are too many.
    Invalid,
    Valid {
        count: usize,
        first: String,
        last: String,
    },
}

impl Range {
    /// Expands `url` once, to count the downloads and name the first and the
    /// last. It is done when the text changes, not in every frame, because a
    /// range can have a thousand URLs.
    fn of(url: &str) -> Self {
        if !has_range_pattern(url) {
            return Range::None;
        }
        let urls = expand_url(url);
        match (urls.first(), urls.last()) {
            (Some(first), Some(last)) => Range::Valid {
                count: urls.len(),
                first: file_name(first),
                last: file_name(last),
            },
            _ => Range::Invalid,
        }
    }

    fn is_pattern(&self) -> bool {
        !matches!(self, Range::None)
    }
}

/// The last part of the path of `url`, which is the name of the download; the
/// whole text where there is none.
fn file_name(url: &str) -> String {
    url::Url::parse(url)
        .ok()
        .and_then(|parsed| parsed.path_segments()?.next_back().map(str::to_owned))
        .filter(|name| !name.is_empty())
        .unwrap_or_else(|| url.to_string())
}

/// The answer to a request for a preview.
#[derive(Debug)]
enum Answer {
    Loading,
    /// The server answered; a status of 400 or more is shown as a note.
    Info(Box<DownloadInfo>),
    Failed,
}

#[derive(Debug)]
enum Stage {
    Edit,
    /// The URL was sent for a preview. What is shown is that URL, not the
    /// text of the field, which can no longer change.
    Preview {
        request: u64,
        url: String,
        referrer: String,
        answer: Answer,
    },
}

#[derive(Debug)]
pub struct Add {
    /// The folder that the downloads go to, fixed when the dialog opens: a
    /// click on another folder meanwhile does not move it.
    folder: String,
    folder_name: String,
    url: String,
    referrer: String,
    problem: Option<Problem>,
    /// The result of [`Range::of`] for `range_of`.
    range: Range,
    range_of: String,
    stage: Stage,
    /// The field to give the keyboard focus to, and how many frames it is
    /// asked for: a dialog is first drawn in a pass that is only measured,
    /// which does not keep the focus.
    focus: Option<(Id, u8)>,
}

/// How many frames a field is asked to take the focus.
const FOCUS_FRAMES: u8 = 3;

fn url_id() -> Id {
    Id::unique("addurl")
}

fn referrer_id() -> Id {
    Id::unique("addreferrer")
}

impl Add {
    pub fn open(folder: String, folder_name: String) -> Self {
        Self {
            folder,
            folder_name,
            url: String::new(),
            referrer: String::new(),
            problem: None,
            range: Range::None,
            range_of: String::new(),
            stage: Stage::Edit,
            focus: Some((url_id(), FOCUS_FRAMES)),
        }
    }

    /// A dialog that opens with text in its fields and no field focused.
    pub fn prefilled(folder: String, folder_name: String, url: &str, referrer: &str) -> Self {
        Self {
            url: url.to_string(),
            referrer: referrer.to_string(),
            focus: None,
            ..Self::open(folder, folder_name)
        }
    }

    /// The answer to a request. One for an older request, or for a dialog that
    /// is not waiting, changes nothing.
    pub fn on_preview(&mut self, request: u64, result: &Result<DownloadInfo, String>) {
        if let Stage::Preview {
            request: asked,
            answer,
            ..
        } = &mut self.stage
            && *asked == request
        {
            *answer = match result {
                Ok(info) => Answer::Info(Box::new(info.clone())),
                Err(_) => Answer::Failed,
            };
        }
    }

    /// Sends the URL as it is or as a range, and closes; or says what is wrong.
    /// Returns whether the dialog is done.
    fn add(&mut self, env: &mut Env<'_>, expand: bool) -> bool {
        let url = self.url.trim().to_string();
        let referrer = self.referrer.trim().to_string();
        let problem = if !is_valid_referrer(&self.referrer) {
            Some(Problem::Referrer)
        } else if !is_valid_download_url(&url) {
            Some(Problem::Url)
        } else if expand && expand_url(&url).is_empty() {
            Some(Problem::Range)
        } else {
            None
        };
        if let Some(problem) = problem {
            self.problem = Some(problem);
            let field = match problem {
                Problem::Referrer => referrer_id(),
                _ => url_id(),
            };
            self.focus = Some((field, FOCUS_FRAMES));
            return false;
        }
        // One URL is previewed when the setting asks for it; a range is
        // never previewed one by one.
        if !expand && !env.snapshot.skip_preview {
            *env.requests += 1;
            let request = *env.requests;
            env.out.push(Output::Intent(Intent::Preview {
                request,
                url: url.clone(),
                referrer: referrer.clone(),
            }));
            self.stage = Stage::Preview {
                request,
                url,
                referrer,
                answer: Answer::Loading,
            };
            return false;
        }
        self.send(env, url, referrer, expand);
        true
    }

    fn send(&self, env: &mut Env<'_>, url: String, referrer: String, expand: bool) {
        env.out.push(Output::Intent(Intent::Add {
            url,
            referrer,
            expand,
            folder: self.folder.clone(),
        }));
    }

    /// Draws a frame of the dialog. False when it was closed.
    pub fn show(&mut self, env: &mut Env<'_>) -> bool {
        if self.range_of != self.url {
            self.range = Range::of(&self.url);
            self.range_of.clone_from(&self.url);
        }
        if let Some((id, frames)) = self.focus {
            env.ctx.memory_mut(|memory| memory.request_focus(id));
            self.focus = frames
                .checked_sub(1)
                .filter(|left| *left > 0)
                .map(|left| (id, left));
        }
        let t = &*env.snapshot.translator;
        let cancel = t.t("dialog-choice-cancel");
        let add = t.t("dialog-choice-add");
        let as_range = t.t("gui-add-range");
        let close = t.t("gui-close");
        let editing = matches!(self.stage, Stage::Edit);
        let title = if editing {
            t.t_args("gui-add-title", &[("folder", &self.folder_name)])
        } else {
            t.t("gui-preview-title")
        };
        // A URL with a range makes "Add as range" the default; "Add" takes
        // the URL literally.
        let ranged = editing && self.range.is_pattern();
        let mut buttons = vec![
            Button {
                label: &cancel,
                primary: false,
                enabled: true,
            },
            Button {
                label: &add,
                primary: !ranged,
                enabled: true,
            },
        ];
        if ranged {
            buttons.push(Button {
                label: &as_range,
                primary: true,
                enabled: true,
            });
        }
        let default = buttons.len() - 1;
        let card = Card {
            id: Id::unique("dialogadd"),
            title: &title,
            close: &close,
            wide: false,
        };
        let look = env.look;
        let action = dialog::show(
            env.ctx,
            look,
            env.composition,
            &card,
            &buttons,
            Some(default),
            |ui, width| self.body(ui, width, env),
        );
        match action {
            None => true,
            Some(Action::Cancel | Action::Button(0)) => false,
            Some(Action::Button(index)) => {
                let expand = ranged && index == 2;
                if let Stage::Preview { url, referrer, .. } = &self.stage {
                    // The URL that was asked for, whether or not it has answered.
                    let (url, referrer) = (url.clone(), referrer.clone());
                    self.send(env, url, referrer, false);
                    false
                } else {
                    !self.add(env, expand)
                }
            }
        }
    }

    fn body(&mut self, ui: &mut Ui, width: f32, env: &Env<'_>) {
        let (look, t) = (env.look, &*env.snapshot.translator);
        match &self.stage {
            Stage::Edit => {
                let (url_name, referrer_name) = (
                    t.t("dialog-add-download-url"),
                    t.t("dialog-add-download-referrer"),
                );
                label(ui, width, &url_name, look);
                ui.add_space(SPACE_2);
                let invalid = matches!(self.problem, Some(Problem::Url | Problem::Range));
                let field = Field {
                    id: url_id(),
                    width,
                    placeholder: "",
                    name: &url_name,
                    invalid,
                };
                let response = parts::text_field(ui, &mut self.url, &field, look);
                if response.changed() {
                    self.problem = None;
                }
                let under_url = match (self.problem, &self.range) {
                    (Some(Problem::Url), _) => Some((t.t("dialog-add-download-invalid-url"), true)),
                    (Some(Problem::Range), _) => {
                        Some((t.t("dialog-add-download-invalid-range"), true))
                    }
                    (_, Range::Valid { count, first, last }) => Some((
                        t.t_args(
                            "gui-add-range-hint",
                            &[("count", count), ("first", first), ("last", last)],
                        ),
                        false,
                    )),
                    _ => None,
                };
                if let Some((text, error)) = under_url {
                    ui.add_space(SPACE_2 + SPACE_1);
                    small_line(ui, width, &text, error, look);
                }

                ui.add_space(SPACE_5);
                label(ui, width, &referrer_name, look);
                ui.add_space(SPACE_2);
                let optional = t.t("gui-optional");
                let field = Field {
                    id: referrer_id(),
                    width,
                    placeholder: &optional,
                    name: &referrer_name,
                    invalid: self.problem == Some(Problem::Referrer),
                };
                if parts::text_field(ui, &mut self.referrer, &field, look).changed() {
                    self.problem = None;
                }
                if self.problem == Some(Problem::Referrer) {
                    ui.add_space(SPACE_2 + SPACE_1);
                    small_line(
                        ui,
                        width,
                        &t.t("dialog-item-edit-invalid-referrer"),
                        true,
                        look,
                    );
                }
            }
            Stage::Preview { url, answer, .. } => {
                let mut rows = vec![(t.t("dialog-add-download-url"), url.clone())];
                let mut message = None;
                match answer {
                    Answer::Loading => {
                        message = Some((t.t("preview-loading"), false));
                    }
                    Answer::Failed => message = Some((t.t("preview-failed"), true)),
                    Answer::Info(info) if info.status >= 400 => {
                        message = Some((
                            t.t_args("gui-preview-http", &[("status", &info.status)]),
                            true,
                        ));
                    }
                    Answer::Info(info) => {
                        let name = info.filename.clone().unwrap_or_else(|| file_name(url));
                        let size = info
                            .size
                            .map_or_else(|| t.t("preview-size-unknown"), format_size);
                        let resume = t.t(if info.resume_supported {
                            "dialog-choice-yes"
                        } else {
                            "dialog-choice-no"
                        });
                        rows.push((t.t("gui-column-name"), name));
                        rows.push((t.t("gui-column-size"), size));
                        rows.push((t.t("gui-preview-resume"), resume));
                        if let Some(modified) = &info.last_modified {
                            rows.push((t.t("gui-preview-modified"), modified.clone()));
                        }
                        if let Some(etag) = &info.etag {
                            rows.push((t.t("gui-preview-etag"), etag.clone()));
                        }
                    }
                }
                for (index, (name, value)) in rows.iter().enumerate() {
                    if index > 0 {
                        ui.add_space(SPACE_3);
                    }
                    fact(ui, width, name, value, look);
                }
                if let Some((text, error)) = message {
                    ui.add_space(SPACE_5);
                    if error {
                        parts::note(ui, width, &text, look);
                    } else {
                        small_line(ui, width, &text, false, look);
                    }
                }
            }
        }
    }
}

/// The name of a field, above it.
fn label(ui: &mut Ui, width: f32, text: &str, look: &crate::gui::style::Look) {
    let (rect, _) = ui.allocate_exact_size(vec2(width, LEADING_MD), Sense::hover());
    let galley = ui.painter().layout_no_wrap(
        text.to_owned(),
        parts::body_font(ui),
        look.palette.muted.to_color32(),
    );
    parts::paint_text(ui.painter(), galley, rect, Align::Min);
}

/// A line of the small size under a field: a hint, or in the error colour what
/// is wrong.
fn small_line(ui: &mut Ui, width: f32, text: &str, error: bool, look: &crate::gui::style::Look) {
    let (rect, _) = ui.allocate_exact_size(vec2(width, LEADING_MD), Sense::hover());
    let colour = if error {
        look.palette.error
    } else {
        look.palette.muted
    };
    let font = TextStyle::Small.resolve(ui.style());
    let galley = parts::elided(ui.painter(), text, font, colour.to_color32(), width);
    parts::paint_text(ui.painter(), galley, rect, Align::Min);
}

/// One fact of a download: the name in a column of its own, and the value,
/// cut with an ellipsis where it is too long. The whole value is the tooltip.
fn fact(ui: &mut Ui, width: f32, name: &str, value: &str, look: &crate::gui::style::Look) {
    let (rect, _) = ui.allocate_exact_size(vec2(width, LEADING_MD), Sense::hover());
    let p = look.palette;
    let font = parts::body_font(ui);
    let galley = ui
        .painter()
        .layout_no_wrap(name.to_owned(), font.clone(), p.muted.to_color32());
    parts::paint_text(ui.painter(), galley, rect, Align::Min);
    let start = rect.left() + FACT_LABEL_WIDTH + SPACE_5;
    let area = Rect::from_min_max(pos2(start, rect.top()), rect.max);
    parts::tipped_text(
        ui,
        Id::unique(("fact", name)),
        value,
        font,
        p.text.to_color32(),
        area,
        Align::Min,
    );
}
