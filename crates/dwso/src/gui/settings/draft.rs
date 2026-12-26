//! The settings as the dialog edits them: the config that the dialog opened
//! with, the config as edited, and the texts of the number boxes that are
//! being typed. Pure: nothing here draws or sends anything.
//!
//! The draft does not own the truth. While the dialog is open the engine goes
//! on, and what it reports (a reload, a new folder) is taken in by
//! [`Draft::rebase`] without losing an edit.

use crate::app::config::{Config, FONT_SIZES};
use crate::ui::settings_diff::SettingsTarget;
use crate::ui::settings_fields::ApplicationSettingsField;
use std::collections::BTreeMap;

/// The tabs, in the order they are shown.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Tab {
    General,
    Downloads,
    Scripts,
    Folders,
    Appearance,
}

impl Tab {
    pub const ALL: [Tab; 5] = [
        Tab::General,
        Tab::Downloads,
        Tab::Scripts,
        Tab::Folders,
        Tab::Appearance,
    ];

    /// The id of the label in the message files.
    pub const fn label_id(self) -> &'static str {
        match self {
            Tab::General => "settings-tab-general",
            Tab::Downloads => "settings-tab-downloads",
            Tab::Scripts => "settings-tab-scripts",
            Tab::Folders => "settings-tab-folders",
            Tab::Appearance => "gui-tab-appearance",
        }
    }

    /// The tab that the text interface shows an application field on, and the
    /// window too.
    pub fn of_field(field: ApplicationSettingsField) -> Tab {
        use ApplicationSettingsField as F;
        match field {
            F::Language | F::SkipDownloadPreview => Tab::General,
            F::ScriptsEnabled => Tab::Scripts,
            F::UserAgent
            | F::ReferrerPolicy
            | F::RetryCount
            | F::MaxConcurrent
            | F::MaxConcurrentPerFolder
            | F::MaxActiveFolders
            | F::DefaultDirectory => Tab::Downloads,
        }
    }

    /// The tab that holds the field a refused draft names.
    pub fn of_target(target: &SettingsTarget) -> Tab {
        match target {
            SettingsTarget::App(field) => Tab::of_field(*field),
            SettingsTarget::Folder(..) => Tab::Folders,
            SettingsTarget::Gui => Tab::Appearance,
        }
    }
}

/// A number that is typed into a box.
#[derive(Debug, Clone, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub enum Number {
    MaxConcurrent,
    MaxConcurrentPerFolder,
    MaxActiveFolders,
    RetryCount,
    FontSize,
    LogFontSize,
    /// The own limit of the folder with this id.
    FolderMaxConcurrent(String),
}

impl Number {
    /// Whether an empty box is a value: the setting is not set.
    pub fn optional(&self) -> bool {
        matches!(
            self,
            Number::MaxConcurrentPerFolder | Number::MaxActiveFolders
        )
    }

    pub fn is_font_size(&self) -> bool {
        matches!(self, Number::FontSize | Number::LogFontSize)
    }

    pub fn tab(&self) -> Tab {
        match self {
            Number::MaxConcurrent
            | Number::MaxConcurrentPerFolder
            | Number::MaxActiveFolders
            | Number::RetryCount => Tab::Downloads,
            Number::FontSize | Number::LogFontSize => Tab::Appearance,
            Number::FolderMaxConcurrent(_) => Tab::Folders,
        }
    }

    /// What `config` holds for this number; `None` is an optional number that
    /// is not set, and a number of a folder that is not there.
    fn read(&self, config: &Config) -> Option<u32> {
        let download = &config.download;
        match self {
            Number::MaxConcurrent => Some(download.max_concurrent),
            Number::MaxConcurrentPerFolder => download.max_concurrent_per_folder,
            Number::MaxActiveFolders => download.parallel_folder_count,
            Number::RetryCount => Some(download.retry_count),
            Number::FontSize => Some(config.gui.font_size),
            Number::LogFontSize => Some(config.gui.log_font_size),
            Number::FolderMaxConcurrent(id) => config.folders.get(id)?.max_concurrent,
        }
    }

    fn write(&self, config: &mut Config, value: Option<u32>) {
        let download = &mut config.download;
        match (self, value) {
            (Number::MaxConcurrent, Some(value)) => download.max_concurrent = value,
            (Number::MaxConcurrentPerFolder, value) => download.max_concurrent_per_folder = value,
            (Number::MaxActiveFolders, value) => download.parallel_folder_count = value,
            (Number::RetryCount, Some(value)) => download.retry_count = value,
            (Number::FontSize, Some(value)) => config.gui.font_size = value,
            (Number::LogFontSize, Some(value)) => config.gui.log_font_size = value,
            (Number::FolderMaxConcurrent(id), value) => {
                if let Some(folder) = config.folders.get_mut(id) {
                    folder.max_concurrent = value;
                }
            }
            // A required number has a value, or no text that parses.
            _ => {}
        }
    }

    /// The number that `text` says. An empty text is `Ok(None)` for an
    /// optional number. A font size must lie in the range that the program
    /// uses; the file may hold another, which is clamped where it is used,
    /// but a size that is typed here is checked.
    fn parse(&self, text: &str) -> Result<Option<u32>, ()> {
        let text = text.trim();
        if text.is_empty() {
            return if self.optional() { Ok(None) } else { Err(()) };
        }
        let value: u32 = text.parse().map_err(|_| ())?;
        if self.is_font_size() && !FONT_SIZES.contains(&value) {
            return Err(());
        }
        Ok(Some(value))
    }
}

/// A box whose text is no number.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FieldError {
    pub field: Number,
    pub text: String,
}

#[derive(Debug, Clone)]
pub struct Draft {
    original: Config,
    pub config: Config,
    /// The texts of the number boxes that were edited. A box that holds a
    /// number writes it to `config` as it is typed; the text stays, so that
    /// "03" is not rewritten under the cursor.
    typed: BTreeMap<Number, String>,
    /// Counts the edits of the user, so that a message about a draft goes with
    /// the next edit of it. What the core reports is no edit.
    revision: u64,
}

impl Draft {
    pub fn new(config: Config) -> Self {
        Self {
            original: config.clone(),
            config,
            typed: BTreeMap::new(),
            revision: 0,
        }
    }

    pub fn original(&self) -> &Config {
        &self.original
    }

    pub fn revision(&self) -> u64 {
        self.revision
    }

    /// The config to change. Call it only when a value changed.
    pub fn config_mut(&mut self) -> &mut Config {
        self.revision += 1;
        &mut self.config
    }

    /// The text of a number box: what was typed, else the value.
    pub fn text(&self, number: &Number) -> String {
        match self.typed.get(number) {
            Some(text) => text.clone(),
            None => number
                .read(&self.config)
                .map(|value| value.to_string())
                .unwrap_or_default(),
        }
    }

    /// A number box was edited to `text`.
    pub fn edit_number(&mut self, number: Number, text: String) {
        self.revision += 1;
        if let Ok(value) = number.parse(&text) {
            number.write(&mut self.config, value);
        }
        self.typed.insert(number, text);
    }

    /// Whether the box was edited, so that its text is the user's, even where
    /// it holds no number.
    pub fn is_typed(&self, number: &Number) -> bool {
        self.typed.contains_key(number)
    }

    /// Takes a number of a folder back to the application's value: the box
    /// has no text of its own any more.
    pub fn inherit_number(&mut self, number: &Number) {
        self.revision += 1;
        self.typed.remove(number);
        number.write(&mut self.config, None);
    }

    /// The first box, in the order of the tabs, whose text is no number.
    pub fn parse(&self) -> Result<(), FieldError> {
        let mut bad: Vec<_> = self
            .typed
            .iter()
            .filter(|(number, text)| number.parse(text).is_err())
            .collect();
        bad.sort_by_key(|(number, _)| (number.tab() as u8, (*number).clone()));
        match bad.first() {
            Some((number, text)) => Err(FieldError {
                field: (*number).clone(),
                text: (*text).clone(),
            }),
            None => Ok(()),
        }
    }

    /// Whether OK would change anything.
    pub fn is_changed(&self) -> bool {
        !same(&self.config, &self.original)
            || self
                .typed
                .iter()
                .any(|(number, text)| number.parse(text).is_err())
    }

    /// Whether the draft is another setting than `config`.
    pub fn differs_from(&self, config: &Config) -> bool {
        !same(&self.config, config)
    }

    /// The original for a request that is sent while the request that sent
    /// `sent` has no answer. The draft's differences from the original stay
    /// differences, so the request carries everything that the draft changed,
    /// also if the first one was lost. A field where the draft is the original
    /// again, but `sent` is not, becomes a difference too: the first request
    /// may set it, and the new one has to put it back.
    pub fn basis_after(&self, sent: &Config) -> Config {
        let mut basis = merge(&self.original, &self.config, sent.clone());
        // The folders are those of the original: one that was created since
        // is in it as it is, so that what the draft changed in it is a
        // difference, and one that was deleted is not.
        basis
            .folders
            .retain(|id, _| self.original.folders.contains_key(id));
        for (id, folder) in &self.original.folders {
            basis
                .folders
                .entry(id.clone())
                .or_insert_with(|| folder.clone());
        }
        basis
    }

    /// The core applied a request. Its differences, `sent` against `basis` (the
    /// original that it carried), become part of the original, laid over what
    /// the original is now. The draft and the typed texts stay as they are:
    /// what the user changed since the request was sent is still a difference,
    /// also when it is the value that the original had before.
    pub fn applied(&mut self, sent: &Config, basis: &Config) {
        self.original = merge(sent, basis, self.original.clone());
    }

    /// Takes in a config that the engine reports while the dialog is open, as
    /// the new original. A field that the draft did not change takes the new
    /// value, on both sides. A field that the draft changed keeps its value,
    /// also when the engine changed it too: the dialog's value wins, and stays
    /// a difference that OK applies. Folders that appeared are added, and
    /// folders that are gone are removed.
    pub fn rebase(&mut self, incoming: Config) {
        let merged = merge(&self.config, &self.original, incoming.clone());
        // A box that held a number takes the value that the field now has
        // unless the user's number is the difference: its text then stays.
        let before = std::mem::replace(&mut self.original, incoming);
        self.typed.retain(|number, text| match number.parse(text) {
            Ok(value) => value != number.read(&before),
            Err(()) => true,
        });
        self.config = merged;
    }

    /// A folder that was created while the dialog is open, on both sides.
    pub fn folder_created(&mut self, id: &str, config: &Config) {
        if let Some(folder) = config.folders.get(id) {
            self.original.folders.insert(id.to_string(), folder.clone());
            self.config.folders.insert(id.to_string(), folder.clone());
        }
    }

    /// A folder that was deleted, on both sides.
    pub fn folder_deleted(&mut self, id: &str) {
        self.original.folders.remove(id);
        self.config.folders.remove(id);
        self.typed
            .remove(&Number::FolderMaxConcurrent(id.to_string()));
    }
}

/// Whether two configs are the same setting for the engine: a script that is
/// not listed is on, so an explicit `true` is no difference, and a folder
/// with an empty list of overrides has none.
fn same(a: &Config, b: &Config) -> bool {
    if a == b {
        return true;
    }
    let normal = |config: &Config| {
        let mut config = config.clone();
        config.scripts.files.retain(|_, on| !*on);
        for folder in config.folders.values_mut() {
            if folder.script_files.as_ref().is_some_and(BTreeMap::is_empty) {
                folder.script_files = None;
            }
        }
        config
    };
    normal(a) == normal(b)
}

/// `incoming` with every field that `changed` has another value for than
/// `base` set to the value of `changed`: what a change that was made from
/// `base` to `changed` asks for, laid over the config that is current now.
fn merge(changed: &Config, base: &Config, incoming: Config) -> Config {
    let mut merged = incoming;
    macro_rules! keep {
        ($($path:tt).+) => {
            if changed.$($path).+ != base.$($path).+ {
                merged.$($path).+ = changed.$($path).+.clone();
            }
        };
    }
    keep!(general.language);
    keep!(general.skip_download_preview);
    keep!(download.default_directory);
    keep!(download.max_concurrent);
    keep!(download.max_concurrent_per_folder);
    keep!(download.parallel_folder_count);
    keep!(download.retry_count);
    keep!(download.user_agent);
    // The policy and the text are two settings, though the config has them as
    // one value: a policy changed elsewhere is not undone by an edit of the text.
    keep!(download.referrer.policy);
    keep!(download.referrer.custom);
    keep!(scripts.enabled);
    keep!(gui.theme);
    keep!(gui.density);
    keep!(gui.on_close);
    keep!(gui.font_family);
    keep!(gui.font_size);
    keep!(gui.log_font_family);
    keep!(gui.log_font_size);

    // A missing entry is a script that is on.
    let on = |files: &BTreeMap<String, bool>, name: &str| files.get(name).copied().unwrap_or(true);
    for name in changed
        .scripts
        .files
        .keys()
        .chain(base.scripts.files.keys())
    {
        let value = on(&changed.scripts.files, name);
        if value != on(&base.scripts.files, name) {
            merged.scripts.files.insert(name.clone(), value);
        }
    }

    for (id, folder) in &mut merged.folders {
        let (Some(mine), Some(before)) = (changed.folders.get(id), base.folders.get(id)) else {
            continue;
        };
        macro_rules! keep_folder {
            ($($field:ident),*) => {
                $(if mine.$field != before.$field {
                    folder.$field = mine.$field.clone();
                })*
            };
        }
        keep_folder!(
            name,
            save_path,
            auto_date_directory,
            auto_start_downloads,
            prevent_duplicate_url,
            scripts_enabled,
            max_concurrent,
            user_agent,
            referrer
        );
        let empty = BTreeMap::new();
        let (mine_files, before_files) = (
            mine.script_files.as_ref().unwrap_or(&empty),
            before.script_files.as_ref().unwrap_or(&empty),
        );
        let mut files = folder.script_files.clone().unwrap_or_default();
        for name in mine_files.keys().chain(before_files.keys()) {
            let value = mine_files.get(name).copied();
            if value != before_files.get(name).copied() {
                match value {
                    Some(value) => files.insert(name.clone(), value),
                    None => files.remove(name),
                };
            }
        }
        folder.script_files = (!files.is_empty()).then_some(files);
    }
    merged
}
