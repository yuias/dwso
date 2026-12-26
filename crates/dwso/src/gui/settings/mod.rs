//! The settings dialog. It works on a draft: what the user changes stays in
//! the dialog until OK sends the differences to the core in one request, and
//! Cancel or Escape drops it. The core's answers come in through
//! [`Settings::on_settings`], [`Settings::on_applied`] and the others, and
//! never replace what the user typed.

pub mod draft;
mod folders;
mod form;
mod scripts;

use crate::app::config::{Config, Density, FONT_SIZES, OnClose, ThemeChoice};
use crate::app::referrer::ReferrerPolicy;
use crate::gui::dialogs::{Env, FOCUS_FRAMES, request_focus};
use crate::gui::fonts::DEFAULT_LOG_FONT;
use crate::gui::icons::{self, Icon};
use crate::gui::parts;
use crate::gui::style::Look;
use crate::gui::style::tokens::{
    FIELD_WIDTH, HAIRLINE, ICON_SIZE, NUMBER_BOX_WIDTH, RADIUS_MD, SELECTION_BAR,
    SETTING_LABEL_WIDTH, SETTINGS_WIDTH, SPACE_1, SPACE_2, SPACE_3, SPACE_4, SPACE_5, SPACE_6,
    TEXT_SM,
};
use crate::gui::view::Output;
use crate::gui::view::dialog::{self, Action, Card, FIXED_GAP, Fixed, Room};
use crate::ui::command_i18n::localize_command_error;
use crate::ui::intent::{Intent, Notice};
use crate::ui::settings_diff::{SettingsError, SettingsTarget};
use crate::ui::settings_fields::ApplicationSettingsField as App;
use crate::util::i18n::Translator;
use draft::{Draft, FieldError, Number, Tab};
use egui::{
    Align, CornerRadius, FontFamily, FontId, Id, Layout, Rect, Role, ScrollArea, Sense, Ui,
    WidgetInfo, pos2, vec2,
};
use form::{Form, Popup, PopupKey};

/// The tabs that are shown, in order.
const TABS: &[Tab] = &Tab::ALL;

/// How long OK waits for the answer of the core before the dialog may be used
/// again. A save can wait for a lock; it does not take this long.
const APPLY_WAIT: f64 = 10.0;

/// The room that the card leaves to the window around it.
const WINDOW_MARGIN: f32 = SPACE_6;

/// The buttons of the footer, as `dialog::button_id` counts them.
const RELOAD: usize = 0;
const CANCEL: usize = 1;
const OK: usize = 2;

fn card_id() -> Id {
    Id::unique("dialogsettings")
}

/// A select that has a list.
#[derive(Debug, Clone, PartialEq, Eq, Hash)]
enum Select {
    Language,
    OnClose,
    Theme,
    Density,
    Font,
    LogFont,
    Referrer,
    /// Whether the folder with this id runs scripts.
    FolderScripts(String),
    /// Whether it runs one script file.
    FolderScript(String, String),
    FolderReferrer(String),
}

/// The policies of a referrer, in the order the list shows them.
const POLICIES: [ReferrerPolicy; 5] = [
    ReferrerPolicy::None,
    ReferrerPolicy::SameAsUrl,
    ReferrerPolicy::UrlPath,
    ReferrerPolicy::UrlOrigin,
    ReferrerPolicy::Custom,
];

/// Why OK did not close the dialog, and where to show it.
#[derive(Debug)]
enum Problem {
    /// The core refused the draft.
    Refused(SettingsError),
    /// A number box holds no number.
    Number(FieldError),
}

#[derive(Debug)]
struct Refused {
    problem: Problem,
    /// The revision of the draft that was refused. The message goes with the
    /// next edit.
    revision: u64,
    /// The dialog did not go to the field, because the user was busy with
    /// something else: the note shows the text too.
    in_note: bool,
}

/// A request that OK sent, and has no answer to yet.
#[derive(Debug)]
struct Pending {
    /// The number that the answer carries.
    request: u64,
    /// When it was sent, on the clock of the frames.
    since: f64,
    /// The draft as it was sent.
    sent: Config,
    /// The original that the request carried. What the request asks for is the
    /// difference between it and `sent`; when the answer is Ok exactly that
    /// becomes part of the original.
    basis: Config,
    /// The revision of the draft when it was sent.
    revision: u64,
    /// The wait is over: the dialog can be used again, and an answer that
    /// still comes is taken in as before.
    stalled: bool,
}

/// What the dialog made of an answer of the core.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Answer {
    /// No request of this dialog has that number: the answer belongs to a
    /// dialog that was closed, or was answered already.
    Foreign,
    /// It was taken in, and the dialog stays.
    Open,
    /// Everything in the dialog is applied: it is done.
    Done,
}

#[derive(Debug)]
pub struct Settings {
    draft: Draft,
    tab: Tab,
    script_files: Vec<String>,
    /// The installed font families, read once when the dialog opened.
    families: Vec<String>,
    refused: Option<Refused>,
    /// A notice that arrived while the dialog is open, and the revision of the
    /// draft then.
    notice: Option<(Notice, u64)>,
    /// The requests that wait for an answer, oldest first. More than one is
    /// there when OK was pressed again after the wait was over.
    pending: Vec<Pending>,
    popup: Option<Popup<Select>>,
    /// Counts the lists that were opened, so that one list's parts are not
    /// taken for those of the one before.
    serial: u64,
    focus: Option<(Id, u8)>,
    /// Frames that the field of an error is scrolled into view for, with its
    /// message: a window that is small hides it under the footer.
    reveal: u8,
    /// The folder that the Folders tab shows.
    folder: Option<String>,
    /// The folder that the list showed as selected in the last frame, to see
    /// when another one is.
    folder_seen: Option<String>,
    /// The folder that a delete asks about.
    confirm: Option<String>,
    /// The name of the folder is to be selected as soon as it has the focus.
    select_name: bool,
    /// What the dialog asks of the core outside of OK: it goes out with the
    /// frame.
    outbox: Vec<Intent>,
}

/// The id of a check box of the dialog.
fn check_id(salt: &str) -> Id {
    Id::unique(("settingscheck", salt.to_string()))
}

fn number_id(number: &Number) -> Id {
    Id::unique(("settingsnumber", number))
}

fn text_id(field: App) -> Id {
    Id::unique(("settingstext", field.label_key().to_string()))
}

fn select_id(which: &Select) -> Id {
    Id::unique(("settingsselect", which))
}

/// The control of the field that a refusal names, which takes the keyboard
/// focus. The settings of the window have no row of their own where `[gui]`
/// as a whole is the target.
fn field_id(target: &SettingsTarget) -> Option<Id> {
    use crate::ui::settings_fields::SettingsField as F;
    Some(match target {
        SettingsTarget::App(field) => match field {
            App::Language => select_id(&Select::Language),
            App::SkipDownloadPreview => check_id("skippreview"),
            App::DefaultDirectory | App::UserAgent => text_id(*field),
            App::MaxConcurrent => number_id(&Number::MaxConcurrent),
            App::MaxConcurrentPerFolder => number_id(&Number::MaxConcurrentPerFolder),
            App::MaxActiveFolders => number_id(&Number::MaxActiveFolders),
            App::RetryCount => number_id(&Number::RetryCount),
            App::ReferrerPolicy => select_id(&Select::Referrer),
            App::ScriptsEnabled => check_id("scripts"),
        },
        SettingsTarget::Folder(id, field) => match field {
            F::FolderName => folders::name_id(id),
            F::FolderSavePath => folders::path_id(id),
            F::FolderAutoDate | F::FolderAutoStart | F::FolderPreventDuplicateUrl => {
                check_id(&format!("{id} {}", field.label_key()))
            }
            F::FolderScripts => select_id(&Select::FolderScripts(id.clone())),
            F::FolderMaxConcurrent => number_id(&Number::FolderMaxConcurrent(id.clone())),
            F::FolderUserAgent => folders::agent_id(id),
            F::FolderReferrerPolicy => select_id(&Select::FolderReferrer(id.clone())),
            F::FolderHeaders => return None,
        },
        SettingsTarget::Gui => return None,
    })
}

impl Settings {
    /// Opens on the General tab with `config` as both the original and the
    /// draft. `families` are the installed fonts.
    pub fn open(config: Config, script_files: Vec<String>, families: Vec<String>) -> Self {
        Self {
            draft: Draft::new(config),
            tab: Tab::General,
            script_files,
            families,
            refused: None,
            notice: None,
            pending: Vec::new(),
            popup: None,
            serial: 0,
            focus: None,
            reveal: 0,
            folder: None,
            folder_seen: None,
            confirm: None,
            select_name: false,
            outbox: Vec::new(),
        }
    }

    pub fn tab(&self) -> Tab {
        self.tab
    }

    pub fn draft(&self) -> &Draft {
        &self.draft
    }

    /// Whether OK has sent a request that nothing has answered yet, and the
    /// wait for it is not over.
    pub fn is_applying(&self) -> bool {
        self.pending.iter().any(|pending| !pending.stalled)
    }

    /// The core reported its config after a reload: it is the new original,
    /// and what the user changed stays (see [`Draft::rebase`]).
    pub fn on_settings(&mut self, config: Config, script_files: Vec<String>) {
        self.draft.rebase(config);
        self.script_files = script_files;
    }

    /// The core answered a request of OK. The core answers in the order of the
    /// requests, so a request that is older than the one answered will not be
    /// answered any more.
    pub fn on_applied(&mut self, request: u64, result: Result<(), SettingsError>) -> Answer {
        let Some(at) = self
            .pending
            .iter()
            .position(|pending| pending.request == request)
        else {
            return Answer::Foreign;
        };
        let newer = self.pending.len() > at + 1;
        let answered = self
            .pending
            .drain(..=at)
            .next_back()
            .expect("`at` is in range");
        match result {
            Ok(()) => {
                // What the request asked for is the config now. What the user
                // changed after it was sent, which may be the value that the
                // original had before, is still a difference. A newer request
                // is not answered yet: the dialog waits for it.
                self.draft.applied(&answered.sent, &answered.basis);
                self.refused = None;
                if newer || self.draft.is_changed() {
                    Answer::Open
                } else {
                    Answer::Done
                }
            }
            Err(error) => {
                // A user who has edited since is typing somewhere: the tab and
                // the focus stay, or the rest of a word would land in another
                // field.
                let untouched = self.draft.revision() == answered.revision;
                if untouched
                    && self.at_a_field(&error)
                    && let Some(target) = &error.target
                {
                    self.tab = Tab::of_target(target);
                    // The editor shows one folder: the one that was refused.
                    if let SettingsTarget::Folder(id, _) = target {
                        self.folder = Some(id.clone());
                    }
                    if let Some(id) = field_id(target) {
                        self.focus = Some((id, FOCUS_FRAMES));
                    }
                    self.reveal = FOCUS_FRAMES;
                }
                self.refused = Some(Refused {
                    problem: Problem::Refused(error),
                    revision: self.draft.revision(),
                    in_note: !untouched,
                });
                Answer::Open
            }
        }
    }

    /// A folder was created while the dialog is open: it is added to the
    /// original and to the draft, and shown with its name selected. What the
    /// user changed stays.
    pub fn on_folder_created(&mut self, id: &str, config: &Config, script_files: Vec<String>) {
        self.draft.folder_created(id, config);
        self.script_files = script_files;
        self.show_new_folder(id);
    }

    /// A folder was deleted: it is taken from both sides, and another is shown
    /// if it was the one that was.
    pub fn on_folder_deleted(&mut self, id: &str) {
        self.draft.folder_deleted(id);
        if self.confirm.as_deref() == Some(id) {
            self.confirm = None;
        }
        if self.folder.as_deref() == Some(id) {
            self.folder = None;
        }
    }

    /// The core refused a request that this dialog did not send: the one of a
    /// dialog that was closed. Nothing of it belongs to a field here, so the
    /// note shows it, in place of an older one, until the next edit.
    pub fn on_stale_refusal(&mut self, error: SettingsError) {
        self.refused = Some(Refused {
            problem: Problem::Refused(SettingsError {
                target: None,
                ..error
            }),
            revision: self.draft.revision(),
            in_note: false,
        });
    }

    /// A notice arrived while the dialog is open: it is shown in the dialog.
    pub fn on_notice(&mut self, notice: Notice) {
        self.notice = Some((notice, self.draft.revision()));
    }

    /// OK: checks the numbers, and sends what the draft changes, if it changes
    /// anything: the request gets the next number of `requests`. Gives whether
    /// the dialog is done.
    fn ok(&mut self, now: f64, requests: &mut u64, out: &mut Vec<Output>) -> bool {
        if self.is_applying() {
            return false;
        }
        if let Err(error) = self.draft.parse() {
            if TABS.contains(&error.field.tab()) {
                self.tab = error.field.tab();
            }
            // The editor shows one folder: the one with the wrong number.
            if let Number::FolderMaxConcurrent(id) = &error.field {
                self.folder = Some(id.clone());
            }
            self.focus = Some((number_id(&error.field), FOCUS_FRAMES));
            self.reveal = FOCUS_FRAMES;
            self.refused = Some(Refused {
                problem: Problem::Number(error),
                revision: self.draft.revision(),
                in_note: false,
            });
            return false;
        }
        // A request that is still out may have set values: they are what the
        // core has when this one arrives, so a value that the draft has put
        // back to the original's must be sent as a difference from them. The
        // original of the request is the original, with the values of the last
        // request in the fields where the draft equals the original.
        let basis = match self.pending.last() {
            Some(last) => self.draft.basis_after(&last.sent),
            None => self.draft.original().clone(),
        };
        if !self.draft.differs_from(&basis) {
            return true;
        }
        self.refused = None;
        self.notice = None;
        *requests += 1;
        self.pending.push(Pending {
            request: *requests,
            since: now,
            sent: self.draft.config.clone(),
            basis: basis.clone(),
            revision: self.draft.revision(),
            stalled: false,
        });
        out.push(Output::Intent(Intent::ApplySettings {
            request: *requests,
            original: Box::new(basis),
            draft: Box::new(self.draft.config.clone()),
        }));
        false
    }

    /// The refusal that still belongs to what is in the dialog.
    fn problem(&self) -> Option<&Problem> {
        self.refused
            .as_ref()
            .filter(|refused| refused.revision == self.draft.revision())
            .map(|refused| &refused.problem)
    }

    /// Whether the dialog has a row for the field that a refusal names. A
    /// refusal that has none is shown in the note, so that none is silent.
    fn at_a_field(&self, error: &SettingsError) -> bool {
        match &error.target {
            Some(SettingsTarget::App(field)) => TABS.contains(&Tab::of_field(*field)),
            Some(SettingsTarget::Folder(id, _)) => {
                TABS.contains(&Tab::Folders) && self.draft.config.folders.contains_key(id)
            }
            Some(SettingsTarget::Gui) | None => false,
        }
    }

    /// The tab with a field that was refused.
    fn marked_tab(&self) -> Option<Tab> {
        match self.problem()? {
            Problem::Refused(error) if self.at_a_field(error) => {
                error.target.as_ref().map(Tab::of_target)
            }
            Problem::Refused(_) => None,
            Problem::Number(error) => Some(error.field.tab()),
        }
    }

    /// The message at a field: the refusal of the core that names `app`, or the
    /// text of a box that is no number.
    fn message(&self, t: &Translator, app: Option<App>, number: Option<&Number>) -> Option<String> {
        match self.problem()? {
            Problem::Refused(error)
                if app.is_some() && error.target == app.map(SettingsTarget::App) =>
            {
                Some(localize_command_error(t, &error.error))
            }
            Problem::Number(error) if number == Some(&error.field) => {
                Some(number_message(t, error))
            }
            _ => None,
        }
    }

    /// What goes in the note above the footer: a refusal that has no field,
    /// and the notices. The second is whether it is an error.
    fn note(&self, t: &Translator) -> Option<(String, bool)> {
        if let Some(Problem::Refused(error)) = self.problem()
            && (!self.at_a_field(error)
                || self.refused.as_ref().is_some_and(|refused| refused.in_note))
        {
            return Some((localize_command_error(t, &error.error), true));
        }
        if self.pending.iter().any(|pending| pending.stalled) && !self.is_applying() {
            return Some((t.t("gui-settings-no-answer"), true));
        }
        self.notice
            .as_ref()
            .filter(|(_, revision)| *revision == self.draft.revision())
            .map(|(notice, _)| (crate::gui::notice::text(t, notice), notice.is_error()))
    }

    /// The font families of a select, without the first entry, which is the
    /// default.
    fn fonts(&self, log: bool) -> Vec<&str> {
        self.families
            .iter()
            .map(String::as_str)
            .filter(|family| !(log && family.eq_ignore_ascii_case(DEFAULT_LOG_FONT)))
            .collect()
    }

    /// The entries of a list, and the one that the select holds now.
    fn options(&self, which: &Select, t: &Translator) -> (Vec<String>, Option<usize>) {
        let config = &self.draft.config;
        match which {
            Select::Language => (
                vec!["English".to_string(), "日本語".to_string()],
                ["en", "ja"]
                    .iter()
                    .position(|name| *name == config.general.language),
            ),
            Select::OnClose => (
                ["gui-on-close-exit", "gui-on-close-ask", "gui-on-close-tray"]
                    .map(|id| t.t(id))
                    .to_vec(),
                Some(match config.gui.on_close() {
                    OnClose::Exit => 0,
                    OnClose::Ask => 1,
                    OnClose::Tray => 2,
                }),
            ),
            Select::Theme => (
                ["gui-theme-system", "gui-theme-light", "gui-theme-dark"]
                    .map(|id| t.t(id))
                    .to_vec(),
                Some(match config.gui.theme() {
                    ThemeChoice::System => 0,
                    ThemeChoice::Light => 1,
                    ThemeChoice::Dark => 2,
                }),
            ),
            Select::Density => (
                ["gui-density-compact", "gui-density-comfortable"]
                    .map(|id| t.t(id))
                    .to_vec(),
                Some(match config.gui.density() {
                    Density::Compact => 0,
                    Density::Comfortable => 1,
                }),
            ),
            Select::Font | Select::LogFont => {
                let log = *which == Select::LogFont;
                let (current, default) = if log {
                    (&config.gui.log_font_family, DEFAULT_LOG_FONT.to_string())
                } else {
                    (&config.gui.font_family, t.t("gui-font-default"))
                };
                let fonts = self.fonts(log);
                let selected = if current.is_empty() {
                    Some(0)
                } else {
                    fonts
                        .iter()
                        .position(|family| family.eq_ignore_ascii_case(current))
                        .map(|at| at + 1)
                };
                let labels = std::iter::once(default)
                    .chain(fonts.into_iter().map(str::to_string))
                    .collect();
                (labels, selected)
            }
            Select::Referrer => (
                POLICIES.map(|policy| t.t(policy.display_key())).to_vec(),
                POLICIES
                    .iter()
                    .position(|policy| *policy == config.download.referrer.policy),
            ),
            Select::FolderScripts(_) | Select::FolderScript(..) | Select::FolderReferrer(_) => {
                self.folder_options(which, t).unwrap_or_default()
            }
        }
    }

    /// What a select shows when it is closed. The font lists have hundreds of
    /// entries and are built when one is opened, not for every frame.
    fn value(&self, which: &Select, t: &Translator) -> String {
        let gui = &self.draft.config.gui;
        let family = |current: &String, default: String| {
            if current.is_empty() {
                default
            } else {
                current.clone()
            }
        };
        match which {
            Select::Font => family(&gui.font_family, t.t("gui-font-default")),
            Select::LogFont => family(&gui.log_font_family, DEFAULT_LOG_FONT.to_string()),
            Select::Language if self.options(which, t).1.is_none() => {
                self.draft.config.general.language.clone()
            }
            _ => {
                let (labels, selected) = self.options(which, t);
                selected
                    .and_then(|at| labels.get(at).cloned())
                    .unwrap_or_default()
            }
        }
    }

    /// The user chose entry `index` of the list of `which`.
    fn choose(&mut self, which: &Select, index: usize) {
        let fonts: Vec<String> = match which {
            Select::Font | Select::LogFont => self
                .fonts(*which == Select::LogFont)
                .into_iter()
                .map(str::to_string)
                .collect(),
            _ => Vec::new(),
        };
        let font = |index: usize| {
            index
                .checked_sub(1)
                .and_then(|at| fonts.get(at).cloned())
                .unwrap_or_default()
        };
        let config = self.draft.config_mut();
        match which {
            Select::Language => {
                config.general.language = ["en", "ja"][index.min(1)].to_string();
            }
            Select::OnClose => config.gui.on_close = OnClose::NAMES[index.min(2)].to_string(),
            Select::Theme => config.gui.theme = ThemeChoice::NAMES[index.min(2)].to_string(),
            Select::Density => config.gui.density = Density::NAMES[index.min(1)].to_string(),
            Select::Font => config.gui.font_family = font(index),
            Select::LogFont => config.gui.log_font_family = font(index),
            Select::Referrer => {
                config.download.referrer.policy = POLICIES[index.min(POLICIES.len() - 1)];
            }
            Select::FolderScripts(_) | Select::FolderScript(..) | Select::FolderReferrer(_) => {
                self.choose_in_folder(which, index);
            }
        }
    }

    /// Draws a frame of the dialog and carries out what the user did. False
    /// when it was closed.
    pub fn show(&mut self, env: &mut Env<'_>) -> bool {
        let (ctx, look) = (env.ctx, env.look);
        let t = &*env.snapshot.translator;
        let now = ctx.input(|input| input.time);

        // A request that nothing answers must not hold the dialog for ever.
        for pending in self.pending.iter_mut().filter(|pending| !pending.stalled) {
            let left = pending.since + APPLY_WAIT - now;
            if left <= 0.0 {
                pending.stalled = true;
            } else {
                ctx.request_repaint_after(std::time::Duration::from_secs_f64(left));
            }
        }

        // An open list takes the keys before anything else reads them.
        let key = self.popup.as_mut().map(|popup| popup.read_keys(ctx));
        self.close_list(key);
        request_focus(ctx, &mut self.focus);

        let window = ctx.content_rect();
        let size = vec2(
            SETTINGS_WIDTH.min((window.width() - 2.0 * WINDOW_MARGIN).max(0.0)),
            look.sizes
                .settings_height
                .min((window.height() - 2.0 * WINDOW_MARGIN).max(0.0)),
        );
        let (title, close) = (t.t("gui-cmd-settings"), t.t("gui-close"));
        let card = Card {
            id: card_id(),
            title: &title,
            close: &close,
            wide: false,
        };
        let fixed = Fixed {
            size,
            default: (!self.is_applying()).then_some(OK),
            // The question of a delete, drawn after the card, is on top of it and
            // reads the keys.
            keys: self.popup.is_none() && self.confirm.is_none(),
        };
        let active = env.snapshot.active;
        let action = dialog::show_fixed(ctx, look, env.composition, &card, &fixed, |ui, room| {
            self.body(ui, room, look, t, active)
        });

        let key = self.popup.as_mut().map(|popup| popup.show(ctx, look));
        self.close_list(key);
        self.confirm_delete(env);
        if self.reveal > 0 {
            self.reveal -= 1;
        }
        let out = &mut *env.out;
        out.extend(self.outbox.drain(..).map(Output::Intent));

        match action {
            Some(Action::Cancel | Action::Button(CANCEL)) => false,
            Some(Action::Button(OK)) => !self.ok(now, env.requests, out),
            Some(Action::Button(RELOAD)) => {
                self.notice = None;
                out.push(Output::Intent(Intent::ReloadConfig));
                true
            }
            _ => true,
        }
    }

    /// Acts on what a list reported: a chosen entry is applied, and the list
    /// closes with it.
    fn close_list(&mut self, key: Option<PopupKey>) {
        match key {
            Some(PopupKey::Choose(index)) => {
                if let Some(popup) = self.popup.take() {
                    self.choose(&popup.key, index);
                }
            }
            Some(PopupKey::Close) => self.popup = None,
            Some(PopupKey::None) | None => {}
        }
    }

    /// Everything under the header: the tabs, the panel of the tab, the note
    /// and the footer. The footer is at the bottom and the panel takes the rest.
    fn body(
        &mut self,
        ui: &mut Ui,
        room: Room,
        look: &Look,
        t: &Translator,
        active: bool,
    ) -> Option<Action> {
        let sizes = &look.sizes;
        if let Some(tab) = self.tab_bar(ui, room.width, look, t) {
            self.tab = tab;
        }
        ui.add_space(FIXED_GAP);
        let (rest, _) = ui.allocate_exact_size(
            vec2(room.width, room.height - sizes.tab_height - FIXED_GAP),
            Sense::hover(),
        );
        let mut action = None;
        form::at_with(ui, rest, Layout::bottom_up(Align::Min), |ui| {
            action = self.footer(ui, room.width, look, t, active);
            ui.add_space(FIXED_GAP);
            if let Some((text, error)) = self.note(t) {
                if error {
                    parts::note(ui, room.width, &text, look);
                } else {
                    parts::info_note(ui, room.width, &text, look);
                }
                ui.add_space(FIXED_GAP);
            }
            let panel = ui.available_rect_before_wrap();
            let enabled = !self.is_applying();
            form::at_with(ui, panel, Layout::bottom_up(Align::Min), |ui| {
                ui.add_enabled_ui(enabled, |ui| {
                    if Self::needs_restart(self.tab) {
                        Self::legend(ui, look, t);
                        ui.add_space(FIXED_GAP);
                    }
                    let scroll = ui.available_rect_before_wrap();
                    form::at(ui, scroll, |ui| {
                        // The editor of a folder scrolls beside its list.
                        if self.tab == Tab::Folders {
                            self.folders_tab(ui, look, t);
                            return;
                        }
                        // The controls keep clear of the bar while it shows.
                        ui.spacing_mut().scroll.bar_inner_margin = SPACE_3;
                        ScrollArea::vertical()
                            .id_salt(("settingspanel", self.tab as u8))
                            .auto_shrink(false)
                            .show(ui, |ui| {
                                let labels = self.labels(t);
                                let label_width =
                                    Form::label_column(ui, &labels, SETTING_LABEL_WIDTH);
                                let form = Form {
                                    look,
                                    label_width,
                                    reveal: self.reveal > 0,
                                };
                                match self.tab {
                                    Tab::General => self.general(ui, &form, t),
                                    Tab::Downloads => self.downloads(ui, &form, t),
                                    Tab::Appearance => self.appearance(ui, &form, t),
                                    Tab::Scripts => self.scripts(ui, &form, t),
                                    Tab::Folders => {}
                                }
                            });
                    });
                });
            });
        });
        action
    }

    /// Whether a tab has a setting that needs a restart, which the legend at its
    /// bottom explains.
    fn needs_restart(tab: Tab) -> bool {
        App::all()
            .into_iter()
            .any(|field| Tab::of_field(field) == tab && field.requires_restart())
    }

    /// The line that says what `*` means.
    fn legend(ui: &mut Ui, look: &Look, t: &Translator) {
        let p = look.palette;
        let (rect, _) = ui.allocate_exact_size(
            vec2(ui.available_width(), look.sizes.control_height.min(16.0)),
            Sense::hover(),
        );
        let small = FontId::new(parts::body_font(ui).size - 1.0, FontFamily::Proportional);
        let star = ui.painter().layout_no_wrap(
            "*".to_owned(),
            parts::strong_font(ui),
            p.muted.to_color32(),
        );
        let star = parts::paint_text(ui.painter(), star, rect, Align::Min);
        let text =
            ui.painter()
                .layout_no_wrap(t.t("gui-restart-required"), small, p.muted.to_color32());
        parts::paint_text(
            ui.painter(),
            text,
            Rect::from_min_max(pos2(star.right() + SPACE_2, rect.top()), rect.max),
            Align::Min,
        );
    }

    /// The labels of the rows of the shown tab, with whether each has the
    /// mark, for the width of the label column.
    fn labels(&self, t: &Translator) -> Vec<(String, bool)> {
        let app = |field: App| (t.t(field.label_key()), field.requires_restart());
        match self.tab {
            Tab::General => vec![
                app(App::Language),
                app(App::SkipDownloadPreview),
                (t.t("gui-on-close"), false),
            ],
            Tab::Downloads => [
                App::DefaultDirectory,
                App::MaxConcurrent,
                App::MaxConcurrentPerFolder,
                App::MaxActiveFolders,
                App::RetryCount,
                App::UserAgent,
                App::ReferrerPolicy,
            ]
            .map(app)
            .to_vec(),
            Tab::Appearance => [
                "gui-theme",
                "gui-density",
                "gui-font",
                "gui-font-size",
                "gui-log-font",
                "gui-log-font-size",
            ]
            .map(|id| (t.t(id), false))
            .to_vec(),
            Tab::Scripts => vec![(
                t.t(App::ScriptsEnabled.label_key()),
                App::ScriptsEnabled.requires_restart(),
            )],
            Tab::Folders => Vec::new(),
        }
    }

    /// The tabs. The width of a label is reserved in bold, so that no tab moves
    /// when another is chosen. A tab that holds a refused field has a mark.
    fn tab_bar(&self, ui: &mut Ui, width: f32, look: &Look, t: &Translator) -> Option<Tab> {
        let (p, height) = (look.palette, look.sizes.tab_height);
        let (bar, _) = ui.allocate_exact_size(vec2(width, height), Sense::hover());
        let line = Rect::from_min_max(pos2(bar.left(), bar.bottom() - HAIRLINE), bar.max);
        ui.painter().rect_filled(line, 0.0, p.line.to_color32());
        let marked = self.marked_tab();
        let mut x = bar.left();
        let mut clicked = None;
        for &tab in TABS {
            let label = t.t(tab.label_id());
            let strong = ui.painter().layout_no_wrap(
                label.clone(),
                parts::strong_font(ui),
                p.text.to_color32(),
            );
            let mark = if marked == Some(tab) {
                SPACE_3 + ICON_SIZE
            } else {
                0.0
            };
            let rect = Rect::from_min_size(
                pos2(x, bar.top()),
                vec2(strong.size().x + 2.0 * SPACE_5 + mark, height),
            );
            x = rect.right() + SPACE_1;
            let selected = self.tab == tab;
            let response =
                ui.interact(rect, Id::unique(("settingstab", tab as u8)), Sense::click());
            response.widget_info(|| WidgetInfo::selected(Role::Tab, true, selected, &label));
            if response.clicked() {
                clicked = Some(tab);
            }

            let painter = ui.painter().clone();
            let top = CornerRadius {
                nw: RADIUS_MD as u8,
                ne: RADIUS_MD as u8,
                sw: 0,
                se: 0,
            };
            if response.is_pointer_button_down_on() {
                painter.rect_filled(rect, top, p.press.to_color32());
            } else if response.hovered() {
                painter.rect_filled(rect, top, p.hover.to_color32());
            }
            let (font, ink) = if selected {
                (parts::strong_font(ui), p.text)
            } else if response.hovered() || response.is_pointer_button_down_on() {
                (parts::body_font(ui), p.text)
            } else {
                (parts::body_font(ui), p.muted)
            };
            let galley = painter.layout_no_wrap(label.clone(), font, ink.to_color32());
            let text = parts::paint_text(
                &painter,
                galley,
                Rect::from_min_max(pos2(rect.left() + SPACE_5, rect.top()), rect.max),
                Align::Min,
            );
            if marked == Some(tab) {
                icons::paint(
                    &painter,
                    Icon::Error,
                    parts::icon_rect(pos2(
                        text.right() + SPACE_3 + ICON_SIZE / 2.0,
                        rect.center().y,
                    )),
                    p.error.to_color32(),
                );
            }
            if selected {
                let bar =
                    Rect::from_min_max(pos2(rect.left(), rect.bottom() - SELECTION_BAR), rect.max);
                painter.rect_filled(bar, 0.0, p.accent.to_color32());
            }
            if response.has_focus() {
                parts::focus_ring(&painter, rect, look);
            }
        }
        clicked
    }

    /// Reload config at the left, Cancel and OK at the right.
    fn footer(
        &mut self,
        ui: &mut Ui,
        width: f32,
        look: &Look,
        t: &Translator,
        active: bool,
    ) -> Option<Action> {
        let (rect, _) =
            ui.allocate_exact_size(vec2(width, look.sizes.dialog_button_height), Sense::hover());
        let mut action = None;
        let reload = if active {
            Some(t.t("cmd-error-reload-active-downloads"))
        } else if self.draft.is_changed() {
            Some(t.t("gui-reload-unsaved"))
        } else {
            None
        };
        let enabled = reload.is_none() && !self.is_applying();
        form::at_with(ui, rect, Layout::left_to_right(Align::Center), |ui| {
            let response = parts::button(
                ui,
                dialog::button_id(card_id(), RELOAD),
                &t.t("gui-reload-config"),
                false,
                enabled,
                look,
            );
            if response.clicked() {
                action = Some(Action::Button(RELOAD));
            }
            if let Some(tip) = reload {
                response.on_hover_text(tip);
            }
        });
        let (cancel, ok) = (t.t("dialog-choice-cancel"), t.t("gui-ok"));
        let pending = self.is_applying();
        form::at_with(ui, rect, Layout::right_to_left(Align::Center), |ui| {
            ui.spacing_mut().item_spacing.x = SPACE_4;
            let id = dialog::button_id(card_id(), OK);
            if parts::button(ui, id, &ok, true, !pending, look).clicked() {
                action = Some(Action::Button(OK));
            }
            let id = dialog::button_id(card_id(), CANCEL);
            if parts::button(ui, id, &cancel, false, true, look).clicked() {
                action = Some(Action::Button(CANCEL));
            }
        });
        action
    }

    /// A select in `controls`, `width` wide: a click opens its list.
    #[allow(clippy::too_many_arguments)]
    fn select(
        &mut self,
        ui: &mut Ui,
        form: &Form<'_>,
        t: &Translator,
        controls: Rect,
        which: Select,
        name: &str,
        width: f32,
        muted: bool,
    ) {
        let rect = Rect::from_min_size(
            controls.min,
            vec2(width.min(controls.width()), form.look.sizes.control_height),
        );
        let open = self.popup.as_ref().is_some_and(|popup| popup.key == which);
        if open && let Some(popup) = &mut self.popup {
            popup.anchor = rect;
        }
        let value = self.value(&which, t);
        let id = select_id(&which);
        let response =
            parts::select_button(ui, id, rect, &value, name, open, true, muted, form.look);
        if response.clicked() && !open {
            let (labels, selected) = self.options(&which, t);
            self.serial += 1;
            self.popup = Some(Popup::open(which, labels, selected, rect, self.serial));
        }
    }

    /// The text of the unit that follows a number box.
    fn unit(ui: &mut Ui, form: &Form<'_>, controls: Rect, text: &str) {
        let width = NUMBER_BOX_WIDTH * 1.5;
        let size = TEXT_SM + parts::body_font(ui).size - crate::gui::style::tokens::TEXT_MD;
        let galley = ui.painter().layout_no_wrap(
            text.to_owned(),
            FontId::new(size, FontFamily::Proportional),
            form.look.palette.muted.to_color32(),
        );
        let row = Rect::from_min_size(
            pos2(controls.left() + width + SPACE_3, controls.top()),
            vec2(controls.width(), form.look.sizes.control_height),
        );
        parts::paint_text(ui.painter(), galley, row, Align::Min);
    }

    /// A row with a number box. `app` is the setting that the row is, for its
    /// mark and for a refusal that names it.
    #[allow(clippy::too_many_arguments)]
    fn number_row(
        &mut self,
        ui: &mut Ui,
        form: &Form<'_>,
        t: &Translator,
        label: &str,
        app: Option<App>,
        number: Number,
        unit: Option<String>,
    ) {
        let restart = app
            .is_some_and(|field| field.requires_restart())
            .then(|| t.t("gui-restart-required"));
        let controls = form.row(ui, label, restart.as_deref(), false);
        let message = self.message(t, app, Some(&number));
        let placeholder = if number.optional() {
            t.t("settings-value-not-set")
        } else {
            String::new()
        };
        let mut text = self.draft.text(&number);
        let response = form.number_box(
            ui,
            controls,
            number_id(&number),
            label,
            &placeholder,
            &mut text,
            message.is_some(),
            false,
        );
        if response.changed() {
            self.draft.edit_number(number, text);
        }
        if let Some(unit) = unit {
            Self::unit(ui, form, controls, &unit);
        }
        if let Some(message) = message {
            form.message(ui, controls, &message);
        }
        form.gap(ui);
    }

    /// A row with a text box over the rest of the row. Gives the text when it
    /// was edited.
    fn text_row(
        &mut self,
        ui: &mut Ui,
        form: &Form<'_>,
        t: &Translator,
        field: App,
        value: String,
    ) -> Option<String> {
        let label = t.t(field.label_key());
        let controls = form.row(ui, &label, None, false);
        let message = self.message(t, Some(field), None);
        let rect = Rect::from_min_size(
            controls.min,
            vec2(controls.width(), form.look.sizes.control_height),
        );
        let mut text = value;
        let response = form.text_box(
            ui,
            rect,
            text_id(field),
            &label,
            &mut text,
            message.is_some(),
            false,
            false,
        );
        if let Some(message) = message {
            form.message(ui, controls, &message);
        }
        form.gap(ui);
        response.changed().then_some(text)
    }

    /// A row with a select of the wide kind.
    fn select_row(
        &mut self,
        ui: &mut Ui,
        form: &Form<'_>,
        t: &Translator,
        label: &str,
        app: Option<App>,
        which: Select,
    ) {
        let controls = form.row(ui, label, None, false);
        let message = self.message(t, app, None);
        self.select(
            ui,
            form,
            t,
            controls,
            which,
            label,
            FIELD_WIDTH * 5.0 / 4.0,
            false,
        );
        if let Some(message) = message {
            form.message(ui, controls, &message);
        }
        form.gap(ui);
    }

    fn general(&mut self, ui: &mut Ui, form: &Form<'_>, t: &Translator) {
        let label = t.t(App::Language.label_key());
        self.select_row(ui, form, t, &label, Some(App::Language), Select::Language);

        let label = t.t(App::SkipDownloadPreview.label_key());
        let controls = form.row(ui, &label, None, false);
        let checked = self.draft.config.general.skip_download_preview;
        if form
            .check(ui, controls, check_id("skippreview"), checked, &label)
            .clicked()
        {
            self.draft.config_mut().general.skip_download_preview = !checked;
        }
        form.gap(ui);

        let label = t.t("gui-on-close");
        self.select_row(ui, form, t, &label, None, Select::OnClose);
    }

    fn downloads(&mut self, ui: &mut Ui, form: &Form<'_>, t: &Translator) {
        let directory = self
            .draft
            .config
            .download
            .default_directory
            .to_string_lossy()
            .into_owned();
        if let Some(text) = self.text_row(ui, form, t, App::DefaultDirectory, directory) {
            self.draft.config_mut().download.default_directory = text.into();
        }
        for (field, number) in [
            (App::MaxConcurrent, Number::MaxConcurrent),
            (App::MaxConcurrentPerFolder, Number::MaxConcurrentPerFolder),
            (App::MaxActiveFolders, Number::MaxActiveFolders),
            (App::RetryCount, Number::RetryCount),
        ] {
            let label = t.t(field.label_key());
            self.number_row(ui, form, t, &label, Some(field), number, None);
        }
        let agent = self.draft.config.download.user_agent.clone();
        if let Some(text) = self.text_row(ui, form, t, App::UserAgent, agent) {
            self.draft.config_mut().download.user_agent = text;
        }

        let label = t.t(App::ReferrerPolicy.label_key());
        let controls = form.row(ui, &label, None, false);
        let narrow = NUMBER_BOX_WIDTH * 5.0 / 2.0;
        self.select(
            ui,
            form,
            t,
            controls,
            Select::Referrer,
            &label,
            narrow,
            false,
        );
        if self.draft.config.download.referrer.policy == ReferrerPolicy::Custom {
            let rect = Rect::from_min_max(
                pos2(controls.left() + narrow + SPACE_3, controls.top()),
                pos2(
                    controls.right(),
                    controls.top() + form.look.sizes.control_height,
                ),
            );
            let mut text = self.draft.config.download.referrer.custom.clone();
            let response = form.text_box(
                ui,
                rect,
                Id::unique(("settingstext", "referrer")),
                &label,
                &mut text,
                false,
                false,
                false,
            );
            if response.changed() {
                self.draft.config_mut().download.referrer.custom = text;
            }
        }
        if let Some(message) = self.message(t, Some(App::ReferrerPolicy), None) {
            form.message(ui, controls, &message);
        }
        form.gap(ui);
    }

    fn appearance(&mut self, ui: &mut Ui, form: &Form<'_>, t: &Translator) {
        let range = t.t_args(
            "gui-font-range",
            &[("min", FONT_SIZES.start()), ("max", FONT_SIZES.end())],
        );
        self.select_row(ui, form, t, &t.t("gui-theme"), None, Select::Theme);
        self.select_row(ui, form, t, &t.t("gui-density"), None, Select::Density);
        self.select_row(ui, form, t, &t.t("gui-font"), None, Select::Font);
        self.number_row(
            ui,
            form,
            t,
            &t.t("gui-font-size"),
            None,
            Number::FontSize,
            Some(range.clone()),
        );
        self.select_row(ui, form, t, &t.t("gui-log-font"), None, Select::LogFont);
        self.number_row(
            ui,
            form,
            t,
            &t.t("gui-log-font-size"),
            None,
            Number::LogFontSize,
            Some(range),
        );
    }
}

/// The text under a box that holds no number.
fn number_message(t: &Translator, error: &FieldError) -> String {
    if error.field.is_font_size() {
        t.t_args(
            "gui-font-size-invalid",
            &[("min", FONT_SIZES.start()), ("max", FONT_SIZES.end())],
        )
    } else if error.field.optional() {
        t.t_args(
            "settings-invalid-number-optional",
            &[("value", &error.text)],
        )
    } else {
        t.t_args("settings-invalid-number", &[("value", &error.text)])
    }
}
