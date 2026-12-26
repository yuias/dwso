//! The contents of `config.toml`: application-wide settings plus one table per
//! download folder.

use crate::app::referrer::Referrer;
use crate::paths::ConfigDir;
use crate::script::vm::DEFAULT_HEAP_GROWTH_FACTOR;
use crate::util::atomic_write::write_atomic;
use anyhow::{Context, Result, bail};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::PathBuf;
use uuid::Uuid;

/// Name of the protected default folder. Loading recreates a folder with this
/// name whenever none exists, so rename and delete guards must compare against
/// this same value.
pub const DEFAULT_FOLDER_NAME: &str = "default";

/// How long pause, remove, and move wait for a task's start claim before
/// giving up. A configured `0` means this value too.
pub const DEFAULT_CLAIM_WAIT_MS: u64 = 2000;

/// The Chrome-like user agent sent unless a task or folder overrides it.
pub const DEFAULT_USER_AGENT: &str = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36";

/// Prefix of the error returned by [`Config::save`] after a failed load.
pub const LOAD_FAILED: &str = "config.toml failed to load; fix it and reload before saving";

/// The whole contents of `config.toml`.
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Config {
    pub general: General,
    pub download: Download,
    pub network: Network,
    pub scripts: Scripts,
    pub gui: Gui,
    /// Action name to keys. Always an array in the file; a single string is a
    /// load error.
    pub keybindings: BTreeMap<String, Vec<String>>,
    /// Folder UUID to folder.
    pub folders: BTreeMap<String, Folder>,
    /// Set by [`Config::load`] when the file was unusable; blocks `save` so
    /// the defaults never replace a file that may hold a single typo.
    #[serde(skip)]
    load_error: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct General {
    pub language: String,
    pub theme: String,
    pub skip_download_preview: bool,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Download {
    pub default_directory: PathBuf,
    pub max_concurrent: u32,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub max_concurrent_per_folder: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub parallel_folder_count: Option<u32>,
    pub retry_count: u32,
    pub retry_delay_secs: u64,
    pub user_agent: String,
    pub referrer: Referrer,
    pub claim_wait_ms: u64,
}

/// HTTP timeouts in seconds; 0 means no limit.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Network {
    pub connect_timeout_secs: u64,
    pub request_timeout_secs: u64,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Scripts {
    pub enabled: bool,
    /// Stored as written; relative to the config directory unless absolute
    /// (see [`ConfigDir::resolve_relative`]).
    pub directory: PathBuf,
    /// 0 means no limit.
    pub timeout_secs: u64,
    /// Hidden setting: how far the script heap may grow past its cap while a
    /// terminated script unwinds. Absent from `config.toml` unless the user
    /// sets it; read it through [`Scripts::heap_growth_factor`].
    #[serde(skip_serializing_if = "Option::is_none")]
    pub heap_limit_factor: Option<f64>,
    /// Script file name to enabled; a script that is not listed is on.
    pub files: BTreeMap<String, bool>,
}

/// The window's look and its behaviour on closing. The choices are texts, not
/// enums, and nothing here is checked by [`Config::validate`]: a failed
/// validation stops dwso from starting, and a typo in a look setting must not.
/// Read the values through the accessors, which give the default for an
/// unknown choice and clamp a size.
///
/// A table that an older dwso does not know is dropped when it saves.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct Gui {
    /// `system`, `light` or `dark`.
    #[serde(deserialize_with = "text_from_scalar")]
    pub theme: String,
    /// `compact` or `comfortable`.
    #[serde(deserialize_with = "text_from_scalar")]
    pub density: String,
    /// `exit`, `ask` or `tray`.
    #[serde(deserialize_with = "text_from_scalar")]
    pub on_close: String,
    /// Empty: the Windows message font.
    #[serde(deserialize_with = "text_from_scalar")]
    pub font_family: String,
    /// Logical pixels at 100 % scaling.
    #[serde(deserialize_with = "size_from_scalar::<DEFAULT_FONT_SIZE, _>")]
    pub font_size: u32,
    /// Empty: Consolas.
    #[serde(deserialize_with = "text_from_scalar")]
    pub log_font_family: String,
    #[serde(deserialize_with = "size_from_scalar::<DEFAULT_LOG_FONT_SIZE, _>")]
    pub log_font_size: u32,
}

/// The sizes that [`Gui::font_size`] and [`Gui::log_font_size`] give.
pub const FONT_SIZES: std::ops::RangeInclusive<u32> = 8..=32;

pub const DEFAULT_FONT_SIZE: u32 = 13;
const DEFAULT_LOG_FONT_SIZE: u32 = 12;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ThemeChoice {
    System,
    Light,
    Dark,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Density {
    Compact,
    Comfortable,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OnClose {
    Exit,
    Ask,
    Tray,
}

impl ThemeChoice {
    pub const NAMES: [&'static str; 3] = ["system", "light", "dark"];

    pub fn parse(text: &str) -> Option<Self> {
        match text {
            "system" => Some(Self::System),
            "light" => Some(Self::Light),
            "dark" => Some(Self::Dark),
            _ => None,
        }
    }
}

impl Density {
    pub const NAMES: [&'static str; 2] = ["compact", "comfortable"];

    pub fn parse(text: &str) -> Option<Self> {
        match text {
            "compact" => Some(Self::Compact),
            "comfortable" => Some(Self::Comfortable),
            _ => None,
        }
    }
}

impl OnClose {
    pub const NAMES: [&'static str; 3] = ["exit", "ask", "tray"];

    pub fn parse(text: &str) -> Option<Self> {
        match text {
            "exit" => Some(Self::Exit),
            "ask" => Some(Self::Ask),
            "tray" => Some(Self::Tray),
            _ => None,
        }
    }
}

impl Default for Gui {
    fn default() -> Self {
        Self {
            theme: "system".to_string(),
            density: "comfortable".to_string(),
            on_close: "exit".to_string(),
            font_family: String::new(),
            font_size: DEFAULT_FONT_SIZE,
            log_font_family: String::new(),
            log_font_size: DEFAULT_LOG_FONT_SIZE,
        }
    }
}

impl Gui {
    pub fn theme(&self) -> ThemeChoice {
        ThemeChoice::parse(&self.theme).unwrap_or(ThemeChoice::System)
    }

    pub fn density(&self) -> Density {
        Density::parse(&self.density).unwrap_or(Density::Comfortable)
    }

    pub fn on_close(&self) -> OnClose {
        OnClose::parse(&self.on_close).unwrap_or(OnClose::Exit)
    }

    /// The size of normal text, within 8 to 32.
    pub fn font_size(&self) -> f32 {
        clamp_size(self.font_size)
    }

    /// The size of the rows of the log, within 8 to 32.
    pub fn log_font_size(&self) -> f32 {
        clamp_size(self.log_font_size)
    }

    /// What differs from what the accessors use, one line per setting, for the
    /// log when the file is read.
    fn problems(&self) -> Vec<String> {
        let mut found = Vec::new();
        let choices = [
            (
                "theme",
                &self.theme,
                ThemeChoice::parse(&self.theme).is_some(),
            ),
            (
                "density",
                &self.density,
                Density::parse(&self.density).is_some(),
            ),
            (
                "on_close",
                &self.on_close,
                OnClose::parse(&self.on_close).is_some(),
            ),
        ];
        for (key, value, known) in choices {
            if !known {
                found.push(format!(
                    "gui.{key} = {value:?} is unknown; the default is used"
                ));
            }
        }
        for (key, size) in [
            ("font_size", self.font_size),
            ("log_font_size", self.log_font_size),
        ] {
            if !FONT_SIZES.contains(&size) {
                found.push(format!(
                    "gui.{key} = {size} is outside {} to {}; the nearest size is used",
                    FONT_SIZES.start(),
                    FONT_SIZES.end()
                ));
            }
        }
        found
    }
}

fn clamp_size(size: u32) -> f32 {
    size.clamp(*FONT_SIZES.start(), *FONT_SIZES.end()) as f32
}

/// Reads a number, a boolean or a text as text, so that `density = 3` is an
/// unknown choice with a warning and not a file that dwso refuses to start on.
fn text_from_scalar<'de, D: serde::Deserializer<'de>>(deserializer: D) -> Result<String, D::Error> {
    struct Scalar;
    impl serde::de::Visitor<'_> for Scalar {
        type Value = String;

        fn expecting(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
            f.write_str("a text, a number or a boolean")
        }

        fn visit_str<E>(self, value: &str) -> Result<String, E> {
            Ok(value.to_string())
        }

        fn visit_i64<E>(self, value: i64) -> Result<String, E> {
            Ok(value.to_string())
        }

        fn visit_u64<E>(self, value: u64) -> Result<String, E> {
            Ok(value.to_string())
        }

        fn visit_f64<E>(self, value: f64) -> Result<String, E> {
            Ok(value.to_string())
        }

        fn visit_bool<E>(self, value: bool) -> Result<String, E> {
            Ok(value.to_string())
        }
    }
    deserializer.deserialize_any(Scalar)
}

/// Reads a size. A negative number, one beyond `u32` and a text that is no
/// number do not fail the load: they become 0, `u32::MAX` and the default.
fn size_from_scalar<'de, const DEFAULT: u32, D: serde::Deserializer<'de>>(
    deserializer: D,
) -> Result<u32, D::Error> {
    struct Size<const DEFAULT: u32>;
    impl<const DEFAULT: u32> serde::de::Visitor<'_> for Size<DEFAULT> {
        type Value = u32;

        fn expecting(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
            f.write_str("a whole number")
        }

        fn visit_i64<E>(self, value: i64) -> Result<u32, E> {
            Ok(u32::try_from(value.max(0)).unwrap_or(u32::MAX))
        }

        fn visit_u64<E>(self, value: u64) -> Result<u32, E> {
            Ok(u32::try_from(value).unwrap_or(u32::MAX))
        }

        // Float to integer casts saturate, and NaN becomes 0.
        fn visit_f64<E>(self, value: f64) -> Result<u32, E> {
            Ok(value as u32)
        }

        fn visit_str<E>(self, value: &str) -> Result<u32, E> {
            Ok(value.trim().parse().unwrap_or(DEFAULT))
        }

        fn visit_bool<E>(self, _: bool) -> Result<u32, E> {
            Ok(DEFAULT)
        }
    }
    deserializer.deserialize_any(Size::<DEFAULT>)
}

/// One download folder. Fields left unset inherit the application-wide value.
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Folder {
    pub name: String,
    pub save_path: PathBuf,
    pub auto_date_directory: bool,
    pub auto_start_downloads: bool,
    pub prevent_duplicate_url: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub scripts_enabled: Option<bool>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub script_files: Option<BTreeMap<String, bool>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub max_concurrent: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub user_agent: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub referrer: Option<Referrer>,
    #[serde(skip_serializing_if = "BTreeMap::is_empty")]
    pub default_headers: BTreeMap<String, String>,
}

impl Default for General {
    fn default() -> Self {
        Self {
            language: "en".to_string(),
            theme: "classic".to_string(),
            skip_download_preview: true,
        }
    }
}

impl Default for Download {
    fn default() -> Self {
        Self {
            default_directory: default_download_directory(),
            max_concurrent: 3,
            max_concurrent_per_folder: None,
            parallel_folder_count: None,
            retry_count: 3,
            retry_delay_secs: 5,
            user_agent: DEFAULT_USER_AGENT.to_string(),
            referrer: Referrer::default(),
            claim_wait_ms: DEFAULT_CLAIM_WAIT_MS,
        }
    }
}

impl Default for Network {
    fn default() -> Self {
        Self {
            connect_timeout_secs: 30,
            request_timeout_secs: 300,
        }
    }
}

impl Default for Scripts {
    fn default() -> Self {
        Self {
            enabled: true,
            directory: PathBuf::from("scripts"),
            timeout_secs: 30,
            heap_limit_factor: None,
            files: BTreeMap::new(),
        }
    }
}

impl Scripts {
    /// The heap growth factor for `VmLimits`, rounded to 0.01.
    pub fn heap_growth_factor(&self) -> f64 {
        self.heap_limit_factor
            .map_or(DEFAULT_HEAP_GROWTH_FACTOR, round_to_hundredths)
    }
}

fn round_to_hundredths(value: f64) -> f64 {
    (value * 100.0).round() / 100.0
}

/// The platform Downloads folder. It only matters while `default_directory` is
/// absent from the file.
fn default_download_directory() -> PathBuf {
    dirs::download_dir()
        .or_else(|| dirs::home_dir().map(|home| home.join("Downloads")))
        .unwrap_or_else(|| PathBuf::from("Downloads"))
}

/// One problem found by [`Config::validate`].
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum ValidationError {
    #[error(
        "concurrent download constraint violated: (max per folder: {per_folder} x max active folders: {parallel}) = {calculated} > max concurrent downloads: {max_concurrent}"
    )]
    ConcurrencyConstraint {
        max_concurrent: u32,
        per_folder: u32,
        parallel: u32,
        calculated: u32,
    },
    #[error("folder {0:?}: cannot enable scripts when application-level scripts are disabled")]
    ScriptsEnabledWhenDisabled(String),
    #[error(
        "folder {folder_id:?}: folder max concurrent downloads exceed the application limit ({folder_max} > {app_max})"
    )]
    FolderMaxExceedsApp {
        folder_id: String,
        folder_max: u32,
        app_max: u32,
    },
    #[error("scripts.heap_limit_factor must be greater than 1.0 and at most 8.0")]
    HeapLimitFactorOutOfRange,
}

fn join_errors(errors: &[ValidationError]) -> String {
    errors
        .iter()
        .map(ToString::to_string)
        .collect::<Vec<_>>()
        .join("\n")
}

impl Config {
    /// A new folder key.
    pub fn generate_folder_id() -> String {
        Uuid::new_v4().to_string()
    }

    /// The error that made [`Config::load`] fall back to the defaults, if any.
    pub fn load_error(&self) -> Option<&str> {
        self.load_error.as_deref()
    }

    /// Whether `folder_id` is the protected default folder, by the rule
    /// `load` uses to decide whether to create one.
    pub fn is_default_folder(&self, folder_id: &str) -> bool {
        self.folders
            .get(folder_id)
            .is_some_and(|f| f.name == DEFAULT_FOLDER_NAME)
    }

    /// The display name of a folder, or the key itself when the folder is
    /// unknown or unnamed.
    pub fn folder_name(&self, folder_id: &str) -> String {
        match self.folders.get(folder_id) {
            Some(f) if !f.name.is_empty() => f.name.clone(),
            _ => folder_id.to_string(),
        }
    }

    /// All folders as `(key, display name)`, ordered by display name and then
    /// by key so the order is stable when names repeat.
    pub fn sorted_folder_entries(&self) -> Vec<(String, String)> {
        let mut entries: Vec<(String, String)> = self
            .folders
            .keys()
            .map(|id| (id.clone(), self.folder_name(id)))
            .collect();
        entries.sort_by(|a, b| a.1.cmp(&b.1).then_with(|| a.0.cmp(&b.0)));
        entries
    }

    /// The key of the folder with the given name. When several folders share
    /// the name, the first in [`Config::sorted_folder_entries`] order wins.
    pub fn find_folder_id_by_name(&self, name: &str) -> Option<String> {
        self.sorted_folder_entries()
            .into_iter()
            .find(|(id, _)| self.folders[id].name == name)
            .map(|(id, _)| id)
    }

    /// Reads `config.toml`.
    ///
    /// A missing file gives the defaults, and keys absent from the file keep
    /// their defaults. When no folder is named [`DEFAULT_FOLDER_NAME`], one is
    /// created and the configuration is saved, so the folder keeps its key on
    /// the next start; a failed save there is logged, not fatal.
    ///
    /// When the file cannot be read, parsed, or validated, the result is the
    /// defaults with an in-memory default folder and [`Config::load_error`]
    /// set, so a caller can report the error and carry on. `save` on that
    /// configuration fails, so the user's file is never replaced by defaults.
    pub fn load(dir: &ConfigDir) -> Self {
        let path = dir.config_file();
        let read = match std::fs::read_to_string(&path) {
            Ok(data) => Self::parse(&data, &path.display().to_string()),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Self::default()),
            Err(e) => Err(anyhow::Error::new(e).context(format!("read {}", path.display()))),
        };
        match read {
            Ok(mut cfg) => {
                for problem in cfg.gui.problems() {
                    tracing::warn!("config.toml: {problem}");
                }
                if cfg.ensure_default_folder()
                    && let Err(e) = cfg.save(dir)
                {
                    tracing::error!(error = %format!("{e:#}"), "save config after creating the default folder");
                }
                cfg
            }
            Err(e) => {
                let mut cfg = Self::default();
                cfg.ensure_default_folder();
                cfg.load_error = Some(format!("{e:#}"));
                cfg
            }
        }
    }

    /// Decodes and validates TOML data. Keys absent from `data` keep their
    /// defaults. `source` names the data in error messages. Unlike `load` it
    /// neither adds the default folder nor saves, and the result can be saved
    /// even when the current `config.toml` failed to load, which is what
    /// replacing the file with an imported one needs.
    pub fn parse(data: &str, source: &str) -> Result<Self> {
        let mut cfg: Config = toml::from_str(data).map_err(|e| match e.span() {
            Some(span) => {
                let before = data.get(..span.start).unwrap_or(data);
                let line = before.matches('\n').count() + 1;
                let col = before.rsplit('\n').next().map_or(0, |l| l.chars().count()) + 1;
                anyhow::anyhow!("parse {source}:{line}:{col}: {}", e.message())
            }
            None => anyhow::anyhow!("parse {source}: {}", e.message()),
        })?;
        for (id, folder) in &mut cfg.folders {
            if folder.name.is_empty() {
                folder.name = id.clone();
            }
            if folder.save_path.as_os_str().is_empty() {
                folder.save_path = cfg.download.default_directory.clone();
            }
        }
        if let Err(errors) = cfg.validate() {
            bail!(
                "invalid configuration in {source}: {}",
                join_errors(&errors)
            );
        }
        Ok(cfg)
    }

    /// Adds the default folder when no folder carries its name and reports
    /// whether it did.
    fn ensure_default_folder(&mut self) -> bool {
        if self.folders.values().any(|f| f.name == DEFAULT_FOLDER_NAME) {
            return false;
        }
        self.folders.insert(
            Self::generate_folder_id(),
            Folder {
                name: DEFAULT_FOLDER_NAME.to_string(),
                save_path: self.download.default_directory.clone(),
                ..Folder::default()
            },
        );
        true
    }

    /// Checks the configuration and returns every problem found.
    pub fn validate(&self) -> Result<(), Vec<ValidationError>> {
        let mut errors = Vec::new();
        let d = &self.download;
        if let (Some(per_folder), Some(parallel)) =
            (d.max_concurrent_per_folder, d.parallel_folder_count)
        {
            // Saturating: both values are user-entered and unbounded.
            let calculated = per_folder.saturating_mul(parallel);
            if calculated > d.max_concurrent {
                errors.push(ValidationError::ConcurrencyConstraint {
                    max_concurrent: d.max_concurrent,
                    per_folder,
                    parallel,
                    calculated,
                });
            }
        }
        // The rounded value is the one in use, so it is the one checked. The
        // negated range also rejects NaN.
        if let Some(factor) = self.scripts.heap_limit_factor {
            let factor = round_to_hundredths(factor);
            if !(factor > 1.0 && factor <= 8.0) {
                errors.push(ValidationError::HeapLimitFactorOutOfRange);
            }
        }
        for (id, folder) in &self.folders {
            if folder.scripts_enabled == Some(true) && !self.scripts.enabled {
                errors.push(ValidationError::ScriptsEnabledWhenDisabled(id.clone()));
            }
            if let Some(folder_max) = folder.max_concurrent
                && folder_max > d.max_concurrent
            {
                errors.push(ValidationError::FolderMaxExceedsApp {
                    folder_id: id.clone(),
                    folder_max,
                    app_max: d.max_concurrent,
                });
            }
        }
        if errors.is_empty() {
            Ok(())
        } else {
            Err(errors)
        }
    }

    /// Validates the configuration and writes `config.toml` atomically: the
    /// data goes to a temporary file in the same directory, which then
    /// replaces the old file, so a crash leaves either the old or the new
    /// content.
    pub fn save(&self, dir: &ConfigDir) -> Result<()> {
        if let Some(cause) = &self.load_error {
            bail!("{LOAD_FAILED}: {cause}");
        }
        if let Err(errors) = self.validate() {
            bail!("cannot save invalid config: {}", join_errors(&errors));
        }
        let data = toml::to_string(self).context("encode config")?;
        write_atomic(&dir.config_file(), data.as_bytes())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::referrer::ReferrerPolicy;
    use crate::paths::{Lookup, resolve};
    use pretty_assertions::assert_eq;
    use tempfile::TempDir;

    const FULL_FIXTURE: &str = include_str!("../../tests/fixtures/config_all_keys.toml");
    const FIXTURE_FOLDER: &str = "3f2b8a52-8f6c-4d41-9b7e-5c1d2a6e9f10";

    fn env() -> (TempDir, ConfigDir) {
        let tmp = TempDir::new().unwrap();
        let dir = resolve(&Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        })
        .unwrap();
        (tmp, dir)
    }

    fn default_folder_id(cfg: &Config) -> String {
        cfg.find_folder_id_by_name(DEFAULT_FOLDER_NAME)
            .expect("a default folder")
    }

    fn write_config(dir: &ConfigDir, content: &str) {
        std::fs::write(dir.config_file(), content).unwrap();
    }

    fn assert_no_temp_files(dir: &ConfigDir) {
        for entry in std::fs::read_dir(dir.path()).unwrap() {
            let name = entry.unwrap().file_name().to_string_lossy().into_owned();
            assert!(
                !name.ends_with(".tmp"),
                "temporary file left behind: {name}"
            );
        }
    }

    #[test]
    fn missing_file_gives_defaults_and_a_default_folder() {
        let (_tmp, dir) = env();
        let cfg = Config::load(&dir);
        assert_eq!(cfg.load_error(), None);

        let id = default_folder_id(&cfg);
        assert_eq!(cfg.folders.len(), 1);
        assert!(cfg.is_default_folder(&id));
        assert_eq!(cfg.folders[&id].save_path, cfg.download.default_directory);

        let want = Config {
            folders: cfg.folders.clone(),
            ..Config::default()
        };
        assert_eq!(cfg, want);
        assert_eq!(cfg.general.language, "en");
        assert_eq!(cfg.general.theme, "classic");
        assert!(cfg.general.skip_download_preview);
        assert_eq!(cfg.download.max_concurrent, 3);
        assert_eq!(cfg.download.retry_count, 3);
        assert_eq!(cfg.download.retry_delay_secs, 5);
        assert_eq!(cfg.download.referrer.policy, ReferrerPolicy::None);
        assert_eq!(cfg.download.user_agent, DEFAULT_USER_AGENT);
        assert_eq!(cfg.network.connect_timeout_secs, 30);
        assert_eq!(cfg.network.request_timeout_secs, 300);
        assert!(cfg.scripts.enabled);
        assert_eq!(cfg.scripts.directory, PathBuf::from("scripts"));
        assert_eq!(cfg.scripts.timeout_secs, 30);
        assert!(cfg.keybindings.is_empty());
    }

    #[test]
    fn config_default_has_no_folders() {
        assert!(Config::default().folders.is_empty());
    }

    #[test]
    fn default_folder_is_created_once_and_keeps_its_key() {
        let (_tmp, dir) = env();
        assert!(!dir.config_file().exists());
        let first = Config::load(&dir);
        // The key is persisted by the first load, not only held in memory.
        assert!(dir.config_file().exists());
        let second = Config::load(&dir);
        let third = Config::load(&dir);
        let id = default_folder_id(&first);
        assert_eq!(default_folder_id(&second), id);
        assert_eq!(default_folder_id(&third), id);
        assert_eq!(second.folders.len(), 1);
        assert_no_temp_files(&dir);
    }

    #[test]
    fn a_folder_named_default_under_any_key_is_the_default_folder() {
        let (_tmp, dir) = env();
        write_config(&dir, "[folders.custom-key]\nname = \"default\"\n");
        let before = std::fs::read_to_string(dir.config_file()).unwrap();
        let cfg = Config::load(&dir);
        assert_eq!(cfg.folders.len(), 1);
        assert!(cfg.is_default_folder("custom-key"));
        // Nothing was created, so nothing is rewritten.
        assert_eq!(std::fs::read_to_string(dir.config_file()).unwrap(), before);
    }

    #[test]
    fn full_fixture_loads_with_every_value() {
        let cfg = Config::parse(FULL_FIXTURE, "config_all_keys.toml").unwrap();

        assert_eq!(cfg.general.language, "ja");
        assert_eq!(cfg.general.theme, "midnight");
        assert!(!cfg.general.skip_download_preview);

        let d = &cfg.download;
        assert_eq!(d.default_directory, PathBuf::from("/data/downloads"));
        assert_eq!(d.max_concurrent, 8);
        assert_eq!(d.max_concurrent_per_folder, Some(2));
        assert_eq!(d.parallel_folder_count, Some(4));
        assert_eq!(d.retry_count, 5);
        assert_eq!(d.retry_delay_secs, 7);
        assert_eq!(d.user_agent, "ExampleAgent/2.0");
        assert_eq!(d.claim_wait_ms, 750);
        assert_eq!(d.referrer.policy, ReferrerPolicy::Custom);
        assert_eq!(d.referrer.custom, "https://example.com/start");

        assert_eq!(cfg.network.connect_timeout_secs, 12);
        assert_eq!(cfg.network.request_timeout_secs, 0);

        assert!(!cfg.scripts.enabled);
        assert_eq!(cfg.scripts.directory, PathBuf::from("my_scripts"));
        assert_eq!(cfg.scripts.timeout_secs, 0);
        assert_eq!(
            cfg.scripts.files,
            BTreeMap::from([
                ("pixiv.js".to_string(), false),
                ("keep.js".to_string(), true)
            ])
        );

        assert_eq!(
            cfg.keybindings,
            BTreeMap::from([
                (
                    "move_up".to_string(),
                    vec!["k".to_string(), "Up".to_string()]
                ),
                ("quit".to_string(), vec![]),
            ])
        );

        let g = &cfg.gui;
        assert_eq!(
            (g.theme(), g.density(), g.on_close()),
            (ThemeChoice::Dark, Density::Compact, OnClose::Tray)
        );
        assert_eq!(g.font_family, "Segoe UI");
        assert_eq!((g.font_size(), g.log_font_size()), (14.0, 10.0));
        assert_eq!(g.log_font_family, "Cascadia Mono");

        assert_eq!(cfg.folders.len(), 1);
        let f = &cfg.folders[FIXTURE_FOLDER];
        assert_eq!(f.name, "Images");
        assert_eq!(f.save_path, PathBuf::from("/downloads/images"));
        assert!(f.auto_date_directory);
        assert!(f.auto_start_downloads);
        assert!(f.prevent_duplicate_url);
        assert_eq!(f.scripts_enabled, Some(false));
        assert_eq!(
            f.script_files,
            Some(BTreeMap::from([("filename_cleanup.js".to_string(), false)]))
        );
        assert_eq!(f.max_concurrent, Some(2));
        assert_eq!(f.user_agent.as_deref(), Some("ExampleAgent/1.0"));
        assert_eq!(
            f.referrer,
            Some(Referrer {
                policy: ReferrerPolicy::UrlOrigin,
                custom: String::new()
            })
        );
        assert_eq!(
            f.default_headers,
            BTreeMap::from([("Accept-Language".to_string(), "en".to_string())])
        );
    }

    #[test]
    fn full_fixture_survives_load_and_gains_a_default_folder() {
        let (_tmp, dir) = env();
        write_config(&dir, FULL_FIXTURE);
        let cfg = Config::load(&dir);
        assert_eq!(cfg.load_error(), None);
        assert_eq!(cfg.folders.len(), 2);
        assert_eq!(cfg.folders[FIXTURE_FOLDER].name, "Images");
        // The default folder was persisted next to the user's folder.
        let again = Config::load(&dir);
        assert_eq!(again, cfg);
    }

    #[test]
    fn partial_file_keeps_defaults_and_unknown_keys_are_ignored() {
        let cfg = Config::parse(
            "[download]\nretry_count = 9\nnot_a_key = true\n\n[future_section]\nx = 1\n",
            "test",
        )
        .unwrap();
        assert_eq!(cfg.download.retry_count, 9);
        assert_eq!(cfg.download.max_concurrent, 3);
        assert_eq!(cfg.download.claim_wait_ms, 2000);
        assert_eq!(cfg.network, Network::default());
        assert_eq!(cfg.scripts, Scripts::default());
    }

    #[test]
    fn gui_values_that_do_not_fit_still_load() {
        let defaults = Gui::default();
        assert_eq!(Config::parse("", "test").unwrap().gui, defaults);
        assert_eq!(
            (
                defaults.theme(),
                defaults.density(),
                defaults.on_close(),
                defaults.font_size(),
                defaults.log_font_size()
            ),
            (
                ThemeChoice::System,
                Density::Comfortable,
                OnClose::Exit,
                13.0,
                12.0
            )
        );

        // A value of the wrong kind or out of range must not stop dwso from
        // starting, so it is read as what it is and corrected when it is used.
        let (_tmp, dir) = env();
        write_config(
            &dir,
            "[gui]\ntheme = \"blue\"\ndensity = 3\non_close = true\nfont_size = 99\nlog_font_size = -4\n",
        );
        let cfg = Config::load(&dir);
        assert_eq!(cfg.load_error(), None);
        assert_eq!(cfg.gui.density, "3");
        assert_eq!(
            (cfg.gui.theme(), cfg.gui.density(), cfg.gui.on_close()),
            (ThemeChoice::System, Density::Comfortable, OnClose::Exit)
        );
        assert_eq!((cfg.gui.font_size(), cfg.gui.log_font_size()), (32.0, 8.0));
        assert_eq!(cfg.gui.problems().len(), 5);

        // A size that is no number gives the default size of its setting.
        let text = "[gui]\nfont_size = \"big\"\nlog_font_size = true\n";
        let cfg = Config::parse(text, "test").unwrap();
        assert_eq!((cfg.gui.font_size(), cfg.gui.log_font_size()), (13.0, 12.0));

        for (names, parse) in [
            (
                &ThemeChoice::NAMES[..],
                (|t| ThemeChoice::parse(t).is_some()) as fn(&str) -> bool,
            ),
            (&Density::NAMES[..], |t| Density::parse(t).is_some()),
            (&OnClose::NAMES[..], |t| OnClose::parse(t).is_some()),
        ] {
            assert!(names.iter().all(|name| parse(name)), "{names:?}");
        }
    }

    #[test]
    fn claim_wait_ms_defaults_to_2000_and_reads_a_value() {
        let cfg = Config::parse("[download]\nmax_concurrent = 3\n", "test").unwrap();
        assert_eq!(cfg.download.claim_wait_ms, 2000);
        let cfg = Config::parse("[download]\nclaim_wait_ms = 500\n", "test").unwrap();
        assert_eq!(cfg.download.claim_wait_ms, 500);
    }

    #[test]
    fn folder_without_name_or_save_path_gets_the_key_and_default_directory() {
        let cfg = Config::parse(
            "[download]\ndefault_directory = \"/data/dl\"\n\n[folders.abc]\nauto_start_downloads = true\n",
            "test",
        )
        .unwrap();
        assert_eq!(cfg.folders["abc"].name, "abc");
        assert_eq!(cfg.folders["abc"].save_path, PathBuf::from("/data/dl"));
    }

    #[test]
    fn single_string_keybinding_is_a_load_error_naming_the_line() {
        let (_tmp, dir) = env();
        let content = "[general]\nlanguage = \"en\"\n\n[keybindings]\nquit = \"q\"\n";
        write_config(&dir, content);
        let cfg = Config::load(&dir);
        let err = cfg.load_error().expect("load error");
        assert!(err.contains("config.toml:5:"), "{err}");
        assert!(cfg.save(&dir).is_err());
        assert_eq!(std::fs::read_to_string(dir.config_file()).unwrap(), content);
    }

    #[test]
    fn syntax_error_names_line_and_column_and_blocks_save() {
        let (_tmp, dir) = env();
        let content = "[download]\nmax_concurrent = 3\nretry_count = = 1\n";
        write_config(&dir, content);
        let cfg = Config::load(&dir);
        let err = cfg.load_error().expect("load error");
        assert!(err.contains("config.toml:3:15"), "{err}");

        // Usable defaults with the in-memory default folder.
        assert_eq!(cfg.download.max_concurrent, 3);
        assert_eq!(cfg.folders.len(), 1);

        let save_err = format!("{:#}", cfg.save(&dir).unwrap_err());
        assert!(save_err.starts_with(LOAD_FAILED), "{save_err}");
        assert_eq!(std::fs::read_to_string(dir.config_file()).unwrap(), content);
        assert_no_temp_files(&dir);
    }

    #[test]
    fn unusable_files_load_as_defaults_and_stay_untouched() {
        let cases = [
            ("wrong type", "[download]\nmax_concurrent = \"many\"\n"),
            ("negative number", "[download]\nretry_count = -1\n"),
            (
                "fails validation",
                "[download]\nmax_concurrent = 3\nmax_concurrent_per_folder = 3\nparallel_folder_count = 2\n",
            ),
            (
                "unknown referrer policy",
                "[download.referrer]\npolicy = \"sometimes\"\n",
            ),
        ];
        for (name, content) in cases {
            let (_tmp, dir) = env();
            write_config(&dir, content);
            let cfg = Config::load(&dir);
            assert!(cfg.load_error().is_some(), "{name}");
            assert_eq!(cfg.download.max_concurrent, 3, "{name}");
            assert_eq!(cfg.folders.len(), 1, "{name}");
            assert!(cfg.save(&dir).is_err(), "{name}");
            assert_eq!(
                std::fs::read_to_string(dir.config_file()).unwrap(),
                content,
                "{name}"
            );
        }
    }

    #[test]
    fn parse_result_is_savable_after_a_failed_load() {
        let (_tmp, dir) = env();
        write_config(&dir, "not toml [[[");
        let broken = Config::load(&dir);
        assert!(broken.save(&dir).is_err());

        let imported = Config::parse("[download]\nretry_count = 4\n", "import").unwrap();
        imported.save(&dir).unwrap();
        let loaded = Config::load(&dir);
        assert_eq!(loaded.load_error(), None);
        assert_eq!(loaded.download.retry_count, 4);
    }

    #[test]
    fn validation_reports_every_problem() {
        let mut cfg = Config::default();
        cfg.download.max_concurrent = 10;
        cfg.download.max_concurrent_per_folder = Some(6);
        cfg.download.parallel_folder_count = Some(2);
        cfg.scripts.enabled = false;
        cfg.folders.insert(
            "a".into(),
            Folder {
                name: "a".into(),
                scripts_enabled: Some(true),
                max_concurrent: Some(11),
                ..Folder::default()
            },
        );
        let errors = cfg.validate().unwrap_err();
        assert_eq!(
            errors,
            vec![
                ValidationError::ConcurrencyConstraint {
                    max_concurrent: 10,
                    per_folder: 6,
                    parallel: 2,
                    calculated: 12,
                },
                ValidationError::ScriptsEnabledWhenDisabled("a".into()),
                ValidationError::FolderMaxExceedsApp {
                    folder_id: "a".into(),
                    folder_max: 11,
                    app_max: 10,
                },
            ]
        );
        let message = join_errors(&errors);
        assert!(
            message.contains("12 > max concurrent downloads: 10"),
            "{message}"
        );
    }

    #[test]
    fn validation_accepts_boundaries_and_inheriting_folders() {
        let mut cfg = Config::default();
        cfg.download.max_concurrent = 10;
        cfg.download.max_concurrent_per_folder = Some(5);
        cfg.download.parallel_folder_count = Some(2);
        // The per-folder checks run for every folder: equal limits and
        // explicit scripts on or off are all valid while app scripts are on.
        cfg.folders.insert(
            "on".into(),
            Folder {
                scripts_enabled: Some(true),
                max_concurrent: Some(10),
                ..Folder::default()
            },
        );
        cfg.folders.insert(
            "off".into(),
            Folder {
                scripts_enabled: Some(false),
                ..Folder::default()
            },
        );
        assert_eq!(cfg.validate(), Ok(()));

        cfg.scripts.enabled = false;
        cfg.folders.get_mut("on").unwrap().scripts_enabled = None;
        assert_eq!(cfg.validate(), Ok(()));
    }

    fn factor_config(value: &str) -> Result<Config> {
        Config::parse(&format!("[scripts]\nheap_limit_factor = {value}\n"), "test")
    }

    #[test]
    fn heap_limit_factor_defaults_and_is_not_written() {
        let (_tmp, dir) = env();
        let cfg = Config::parse("", "test").unwrap();
        assert_eq!(cfg.scripts.heap_limit_factor, None);
        assert_eq!(cfg.scripts.heap_growth_factor(), 2.0);

        cfg.save(&dir).unwrap();
        let written = std::fs::read_to_string(dir.config_file()).unwrap();
        assert!(!written.contains("heap_limit_factor"), "{written}");
    }

    #[test]
    fn heap_limit_factor_is_written_once_set() {
        let (_tmp, dir) = env();
        let cfg = factor_config("2.5").unwrap();
        cfg.save(&dir).unwrap();
        let written = std::fs::read_to_string(dir.config_file()).unwrap();
        assert!(written.contains("heap_limit_factor = 2.5"), "{written}");
    }

    #[test]
    fn heap_limit_factor_accepts_values_in_range() {
        for (text, expected) in [("2.5", 2.5), ("8.0", 8.0), ("1.01", 1.01), ("3", 3.0)] {
            let cfg = factor_config(text).unwrap_or_else(|e| panic!("{text}: {e:#}"));
            assert_eq!(cfg.scripts.heap_growth_factor(), expected, "{text}");
        }
    }

    #[test]
    fn heap_limit_factor_rejects_values_out_of_range() {
        for text in ["1.0", "0.5", "8.01", "nan", "inf", "-2.0", "1.004"] {
            let err = factor_config(text).unwrap_err().to_string();
            assert!(err.contains("scripts.heap_limit_factor"), "{text}: {err}");
        }
        let mut cfg = Config::default();
        cfg.scripts.heap_limit_factor = Some(f64::NAN);
        assert_eq!(
            cfg.validate(),
            Err(vec![ValidationError::HeapLimitFactorOutOfRange])
        );
    }

    #[test]
    fn heap_limit_factor_is_read_to_two_decimals() {
        let cfg = factor_config("2.345").unwrap();
        assert_eq!(cfg.scripts.heap_growth_factor(), 2.35);
    }

    #[test]
    fn validation_multiplication_saturates() {
        let mut cfg = Config::default();
        cfg.download.max_concurrent_per_folder = Some(u32::MAX);
        cfg.download.parallel_folder_count = Some(u32::MAX);
        assert!(matches!(
            cfg.validate().unwrap_err().as_slice(),
            [ValidationError::ConcurrencyConstraint {
                calculated: u32::MAX,
                ..
            }]
        ));
    }

    #[test]
    fn save_rejects_invalid_configs_without_writing() {
        type Mutate = fn(&mut Config);
        let cases: [(&str, Mutate, &str); 3] = [
            (
                "scripts enabled in a folder while app scripts are off",
                |c| {
                    c.scripts.enabled = false;
                    c.folders.insert(
                        "f".into(),
                        Folder {
                            name: "f".into(),
                            scripts_enabled: Some(true),
                            ..Folder::default()
                        },
                    );
                },
                "cannot enable scripts",
            ),
            (
                "per folder times parallel exceeds the global limit",
                |c| {
                    c.download.max_concurrent = 10;
                    c.download.max_concurrent_per_folder = Some(6);
                    c.download.parallel_folder_count = Some(2);
                },
                "constraint violated",
            ),
            (
                "folder limit above the app limit",
                |c| {
                    c.folders.insert(
                        "f".into(),
                        Folder {
                            name: "f".into(),
                            max_concurrent: Some(4),
                            ..Folder::default()
                        },
                    );
                },
                "exceed the application limit",
            ),
        ];
        for (name, mutate, want) in cases {
            let (_tmp, dir) = env();
            let mut cfg = Config::default();
            mutate(&mut cfg);
            let err = format!("{:#}", cfg.save(&dir).unwrap_err());
            assert!(err.contains("cannot save invalid config"), "{name}: {err}");
            assert!(err.contains(want), "{name}: {err}");
            assert!(!dir.config_file().exists(), "{name}");
        }
    }

    #[test]
    fn save_then_load_round_trips_every_field() {
        let (_tmp, dir) = env();
        let want = Config {
            general: General {
                language: "ja".into(),
                theme: "modern".into(),
                skip_download_preview: false,
            },
            download: Download {
                default_directory: PathBuf::from("/data/dl"),
                max_concurrent: 10,
                max_concurrent_per_folder: Some(5),
                parallel_folder_count: Some(2),
                retry_count: 7,
                retry_delay_secs: 9,
                user_agent: "Test/1.0".into(),
                referrer: Referrer {
                    policy: ReferrerPolicy::Custom,
                    custom: "https://ref.example/".into(),
                },
                claim_wait_ms: 500,
            },
            network: Network {
                connect_timeout_secs: 11,
                request_timeout_secs: 0,
            },
            scripts: Scripts {
                enabled: true,
                directory: PathBuf::from("my_scripts"),
                timeout_secs: 60,
                heap_limit_factor: None,
                files: BTreeMap::from([("a.js".into(), false), ("b.js".into(), true)]),
            },
            gui: Gui {
                theme: "light".into(),
                density: "compact".into(),
                on_close: "ask".into(),
                font_family: "Segoe UI".into(),
                font_size: 15,
                log_font_family: "Consolas".into(),
                log_font_size: 9,
            },
            keybindings: BTreeMap::from([
                ("move_down".into(), vec!["j".into(), "Down".into()]),
                ("quit".into(), vec!["q".into()]),
                ("undo".into(), vec![]),
            ]),
            folders: BTreeMap::from([
                (
                    Config::generate_folder_id(),
                    Folder {
                        name: DEFAULT_FOLDER_NAME.into(),
                        save_path: PathBuf::from("downloads"),
                        ..Folder::default()
                    },
                ),
                (
                    Config::generate_folder_id(),
                    Folder {
                        name: "videos".into(),
                        save_path: PathBuf::from("videos"),
                        auto_date_directory: true,
                        auto_start_downloads: true,
                        prevent_duplicate_url: true,
                        scripts_enabled: Some(false),
                        script_files: Some(BTreeMap::from([("a.js".into(), true)])),
                        max_concurrent: Some(2),
                        user_agent: Some("Folder/2.0".into()),
                        referrer: Some(Referrer {
                            policy: ReferrerPolicy::UrlOrigin,
                            custom: String::new(),
                        }),
                        default_headers: BTreeMap::from([("Cookie".into(), "a=b".into())]),
                    },
                ),
            ]),
            ..Config::default()
        };
        want.save(&dir).unwrap();

        let got = Config::load(&dir);
        assert_eq!(got, want);
        assert_no_temp_files(&dir);

        // Equal configurations produce byte-identical files.
        let first = std::fs::read_to_string(dir.config_file()).unwrap();
        got.save(&dir).unwrap();
        assert_eq!(std::fs::read_to_string(dir.config_file()).unwrap(), first);
    }

    #[test]
    fn folder_flags_for_queueing_persist() {
        let (_tmp, dir) = env();
        let mut cfg = Config::load(&dir);
        let id = default_folder_id(&cfg);
        let folder = cfg.folders.get_mut(&id).unwrap();
        folder.prevent_duplicate_url = true;
        folder.auto_start_downloads = true;
        cfg.save(&dir).unwrap();

        let loaded = Config::load(&dir);
        assert!(loaded.folders[&id].prevent_duplicate_url);
        assert!(loaded.folders[&id].auto_start_downloads);
    }

    #[test]
    fn optional_keys_are_omitted_when_unset() {
        let text = toml::to_string(&Config::default()).unwrap();
        for key in [
            "max_concurrent_per_folder",
            "parallel_folder_count",
            "custom",
            "scripts_enabled",
        ] {
            assert!(!text.contains(key), "{key} written:\n{text}");
        }
        for key in [
            "[general]",
            "[download]",
            "[download.referrer]",
            "[network]",
            "[scripts]",
            "claim_wait_ms = 2000",
        ] {
            assert!(text.contains(key), "{key} missing:\n{text}");
        }
    }

    #[test]
    fn example_config_values_equal_the_defaults() {
        let example = include_str!("../../../../examples/config.example.toml");
        let cfg = Config::parse(example, "config.example.toml").unwrap();
        // `default_directory` is commented out in the file, so it comes from
        // the same platform lookup as the defaults.
        assert!(example.contains("# default_directory = "));
        assert_eq!(cfg, Config::default());
    }

    #[test]
    fn folder_lookups() {
        let mut cfg = Config::default();
        let folder = |name: &str| Folder {
            name: name.into(),
            ..Folder::default()
        };
        cfg.folders.insert("c".into(), folder("beta"));
        cfg.folders.insert("a".into(), folder("beta"));
        cfg.folders.insert("b".into(), folder("alpha"));
        cfg.folders.insert("unnamed".into(), folder(""));

        assert_eq!(cfg.folder_name("b"), "alpha");
        assert_eq!(cfg.folder_name("unnamed"), "unnamed");
        assert_eq!(cfg.folder_name("missing"), "missing");
        assert_eq!(
            cfg.sorted_folder_entries(),
            vec![
                ("b".to_string(), "alpha".to_string()),
                ("a".to_string(), "beta".to_string()),
                ("c".to_string(), "beta".to_string()),
                ("unnamed".to_string(), "unnamed".to_string()),
            ]
        );
        // Several folders share a name: the first in sorted order wins.
        assert_eq!(cfg.find_folder_id_by_name("beta").as_deref(), Some("a"));
        assert_eq!(cfg.find_folder_id_by_name("nope"), None);
        assert!(!cfg.is_default_folder("b"));
        cfg.folders.insert("d".into(), folder(DEFAULT_FOLDER_NAME));
        assert!(cfg.is_default_folder("d"));
        assert!(!cfg.is_default_folder("missing"));
    }
}
