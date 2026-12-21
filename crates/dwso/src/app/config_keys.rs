//! Dotted keys such as `download.max_concurrent`, as used by `config get`,
//! `config set`, and the control pipe's `config_get`/`config_set`.
//!
//! Folder settings are managed by the folder commands and keybindings by the
//! settings screen, so neither is addressable here.

use crate::app::config::{Config, Density, FONT_SIZES, OnClose, ThemeChoice};
use crate::app::referrer::ReferrerPolicy;
use anyhow::{Result, anyhow, bail};
use std::path::PathBuf;

/// Every key that `get_value` and `set_value` accept, besides the aliases.
pub const CONFIG_KEYS: &[&str] = &[
    "general.language",
    "general.theme",
    "general.skip_download_preview",
    "download.default_directory",
    "download.max_concurrent",
    "download.max_concurrent_per_folder",
    "download.parallel_folder_count",
    "download.retry_count",
    "download.retry_delay_secs",
    "download.user_agent",
    "download.claim_wait_ms",
    "download.referrer.policy",
    "download.referrer.custom",
    "network.connect_timeout_secs",
    "network.request_timeout_secs",
    "scripts.enabled",
    "scripts.directory",
    "scripts.timeout_secs",
    "gui.theme",
    "gui.density",
    "gui.on_close",
    "gui.font_family",
    "gui.font_size",
    "gui.log_font_family",
    "gui.log_font_size",
];

/// Shorter names that older versions and scripts use.
const ALIASES: &[(&str, &str)] = &[
    ("download.retry_delay", "download.retry_delay_secs"),
    ("scripts.timeout", "scripts.timeout_secs"),
];

fn canonical(key: &str) -> Result<&str> {
    let key = ALIASES
        .iter()
        .find(|(alias, _)| *alias == key)
        .map_or(key, |(_, target)| target);
    if CONFIG_KEYS.contains(&key) {
        Ok(key)
    } else {
        bail!("unknown configuration key: {key}")
    }
}

pub(crate) fn parse_bool(value: &str) -> Result<bool> {
    // Only the two literals; `1`, `t`, or `TRUE` are not accepted.
    match value {
        "true" => Ok(true),
        "false" => Ok(false),
        _ => bail!("{value:?} is not a boolean (true or false)"),
    }
}

pub(crate) fn parse_number<T: std::str::FromStr>(value: &str) -> Result<T> {
    value
        .parse()
        .map_err(|_| anyhow!("{value:?} is not a non-negative whole number"))
}

fn parse_optional_number(value: &str) -> Result<Option<u32>> {
    if value.is_empty() {
        Ok(None)
    } else {
        parse_number(value).map(Some)
    }
}

/// `value` as a size that the window can use. Unlike a file, which is read
/// leniently, a typed value is refused when it is outside the range.
fn parse_font_size(value: &str) -> Result<u32> {
    let size: u32 = parse_number(value)?;
    if !FONT_SIZES.contains(&size) {
        bail!(
            "{size} is outside {} to {}",
            FONT_SIZES.start(),
            FONT_SIZES.end()
        );
    }
    Ok(size)
}

/// `value` if it is one of `names`.
fn parse_choice(value: &str, names: &[&str]) -> Result<String> {
    if names.contains(&value) {
        Ok(value.to_string())
    } else {
        bail!("unknown choice {value:?} ({})", names.join(", "))
    }
}

fn policy_name(policy: ReferrerPolicy) -> &'static str {
    match policy {
        ReferrerPolicy::None => "none",
        ReferrerPolicy::SameAsUrl => "same_as_url",
        ReferrerPolicy::UrlPath => "url_path",
        ReferrerPolicy::UrlOrigin => "url_origin",
        ReferrerPolicy::Custom => "custom",
    }
}

fn parse_policy(value: &str) -> Result<ReferrerPolicy> {
    Ok(match value {
        "none" => ReferrerPolicy::None,
        "same_as_url" => ReferrerPolicy::SameAsUrl,
        "url_path" => ReferrerPolicy::UrlPath,
        "url_origin" => ReferrerPolicy::UrlOrigin,
        "custom" => ReferrerPolicy::Custom,
        _ => bail!(
            "unknown referrer policy {value:?} (none, same_as_url, url_path, url_origin, custom)"
        ),
    })
}

impl Config {
    /// The setting addressed by a dotted key, formatted as `config get` prints
    /// it. An unset optional number reads as an empty string.
    pub fn get_value(&self, key: &str) -> Result<String> {
        let (general, d, n, s, g) = (
            &self.general,
            &self.download,
            &self.network,
            &self.scripts,
            &self.gui,
        );
        let optional = |v: Option<u32>| v.map(|n| n.to_string()).unwrap_or_default();
        Ok(match canonical(key)? {
            "general.language" => general.language.clone(),
            "general.theme" => general.theme.clone(),
            "general.skip_download_preview" => general.skip_download_preview.to_string(),
            "download.default_directory" => d.default_directory.to_string_lossy().into_owned(),
            "download.max_concurrent" => d.max_concurrent.to_string(),
            "download.max_concurrent_per_folder" => optional(d.max_concurrent_per_folder),
            "download.parallel_folder_count" => optional(d.parallel_folder_count),
            "download.retry_count" => d.retry_count.to_string(),
            "download.retry_delay_secs" => d.retry_delay_secs.to_string(),
            "download.user_agent" => d.user_agent.clone(),
            "download.claim_wait_ms" => d.claim_wait_ms.to_string(),
            "download.referrer.policy" => policy_name(d.referrer.policy).to_string(),
            "download.referrer.custom" => d.referrer.custom.clone(),
            "network.connect_timeout_secs" => n.connect_timeout_secs.to_string(),
            "network.request_timeout_secs" => n.request_timeout_secs.to_string(),
            "scripts.enabled" => s.enabled.to_string(),
            "scripts.directory" => s.directory.to_string_lossy().into_owned(),
            "scripts.timeout_secs" => s.timeout_secs.to_string(),
            "gui.theme" => g.theme.clone(),
            "gui.density" => g.density.clone(),
            "gui.on_close" => g.on_close.clone(),
            "gui.font_family" => g.font_family.clone(),
            "gui.font_size" => g.font_size.to_string(),
            "gui.log_font_family" => g.log_font_family.clone(),
            "gui.log_font_size" => g.log_font_size.to_string(),
            _ => unreachable!("canonical() only returns keys from CONFIG_KEYS"),
        })
    }

    /// Parses `value` and assigns it to the setting addressed by `key`. The
    /// configuration is unchanged when the value does not parse. Only the type
    /// is checked here, and for the `gui.*` choices and sizes the range;
    /// `validate` (run by `save`) checks the rules between settings. An empty value unsets `download.max_concurrent_per_folder` and
    /// `download.parallel_folder_count`.
    pub fn set_value(&mut self, key: &str, value: &str) -> Result<()> {
        let key = canonical(key)?;
        self.assign(key, value)
            .map_err(|e| e.context(format!("invalid value for {key}")))
    }

    fn assign(&mut self, key: &str, value: &str) -> Result<()> {
        let (general, d, n, s, g) = (
            &mut self.general,
            &mut self.download,
            &mut self.network,
            &mut self.scripts,
            &mut self.gui,
        );
        match key {
            "general.language" => general.language = value.to_string(),
            "general.theme" => general.theme = value.to_string(),
            "general.skip_download_preview" => general.skip_download_preview = parse_bool(value)?,
            "download.default_directory" => d.default_directory = PathBuf::from(value),
            "download.max_concurrent" => d.max_concurrent = parse_number(value)?,
            "download.max_concurrent_per_folder" => {
                d.max_concurrent_per_folder = parse_optional_number(value)?;
            }
            "download.parallel_folder_count" => {
                d.parallel_folder_count = parse_optional_number(value)?;
            }
            "download.retry_count" => d.retry_count = parse_number(value)?,
            "download.retry_delay_secs" => d.retry_delay_secs = parse_number(value)?,
            "download.user_agent" => d.user_agent = value.to_string(),
            "download.claim_wait_ms" => d.claim_wait_ms = parse_number(value)?,
            "download.referrer.policy" => d.referrer.policy = parse_policy(value)?,
            "download.referrer.custom" => d.referrer.custom = value.to_string(),
            "network.connect_timeout_secs" => n.connect_timeout_secs = parse_number(value)?,
            "network.request_timeout_secs" => n.request_timeout_secs = parse_number(value)?,
            "scripts.enabled" => s.enabled = parse_bool(value)?,
            "scripts.directory" => s.directory = PathBuf::from(value),
            "scripts.timeout_secs" => s.timeout_secs = parse_number(value)?,
            "gui.theme" => {
                g.theme = parse_choice(value, &ThemeChoice::NAMES)?;
            }
            "gui.density" => {
                g.density = parse_choice(value, &Density::NAMES)?;
            }
            "gui.on_close" => {
                g.on_close = parse_choice(value, &OnClose::NAMES)?;
            }
            "gui.font_family" => g.font_family = value.to_string(),
            "gui.font_size" => g.font_size = parse_font_size(value)?,
            "gui.log_font_family" => g.log_font_family = value.to_string(),
            "gui.log_font_size" => g.log_font_size = parse_font_size(value)?,
            _ => unreachable!("canonical() only returns keys from CONFIG_KEYS"),
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use pretty_assertions::assert_eq;

    #[test]
    fn every_key_reads_and_writes() {
        // (key, value to set, value read back); the list must name each key.
        let cases = [
            ("general.language", "ja", "ja"),
            ("general.theme", "midnight", "midnight"),
            ("general.skip_download_preview", "false", "false"),
            ("download.default_directory", "/data/dl", "/data/dl"),
            ("download.max_concurrent", "9", "9"),
            ("download.max_concurrent_per_folder", "2", "2"),
            ("download.parallel_folder_count", "3", "3"),
            ("download.retry_count", "6", "6"),
            ("download.retry_delay_secs", "7", "7"),
            ("download.user_agent", "Test/1.0", "Test/1.0"),
            ("download.claim_wait_ms", "0", "0"),
            ("download.referrer.policy", "custom", "custom"),
            (
                "download.referrer.custom",
                "https://r.example/",
                "https://r.example/",
            ),
            ("network.connect_timeout_secs", "0", "0"),
            ("network.request_timeout_secs", "45", "45"),
            ("scripts.enabled", "false", "false"),
            ("scripts.directory", "my_scripts", "my_scripts"),
            ("scripts.timeout_secs", "12", "12"),
            ("gui.theme", "dark", "dark"),
            ("gui.density", "comfortable", "comfortable"),
            ("gui.on_close", "tray", "tray"),
            ("gui.font_family", "Segoe UI", "Segoe UI"),
            ("gui.font_size", "14", "14"),
            ("gui.log_font_family", "Consolas", "Consolas"),
            ("gui.log_font_size", "32", "32"),
        ];
        let named: Vec<&str> = cases.iter().map(|c| c.0).collect();
        assert_eq!(named, CONFIG_KEYS);

        let mut cfg = Config::default();
        for (key, value, want) in cases {
            cfg.set_value(key, value)
                .unwrap_or_else(|e| panic!("{key}: {e:#}"));
            assert_eq!(cfg.get_value(key).unwrap(), want, "{key}");
        }
        assert_eq!(cfg.download.max_concurrent_per_folder, Some(2));
        assert_eq!(cfg.download.referrer.policy, ReferrerPolicy::Custom);
        assert_eq!(cfg.scripts.directory, PathBuf::from("my_scripts"));
    }

    #[test]
    fn defaults_read_in_the_printed_format() {
        let cfg = Config::default();
        assert_eq!(
            cfg.get_value("general.skip_download_preview").unwrap(),
            "true"
        );
        assert_eq!(cfg.get_value("download.referrer.policy").unwrap(), "none");
        assert_eq!(
            cfg.get_value("download.max_concurrent_per_folder").unwrap(),
            ""
        );
        assert_eq!(cfg.get_value("download.claim_wait_ms").unwrap(), "2000");
        assert_eq!(cfg.get_value("scripts.directory").unwrap(), "scripts");
    }

    #[test]
    fn aliases_address_the_canonical_keys() {
        let mut cfg = Config::default();
        cfg.set_value("download.retry_delay", "8").unwrap();
        assert_eq!(cfg.download.retry_delay_secs, 8);
        assert_eq!(cfg.get_value("download.retry_delay").unwrap(), "8");
        cfg.set_value("scripts.timeout", "12").unwrap();
        assert_eq!(cfg.scripts.timeout_secs, 12);
        assert_eq!(cfg.get_value("scripts.timeout").unwrap(), "12");
    }

    #[test]
    fn an_empty_value_unsets_optional_numbers() {
        let mut cfg = Config::default();
        cfg.set_value("download.parallel_folder_count", "4")
            .unwrap();
        cfg.set_value("download.max_concurrent_per_folder", "2")
            .unwrap();
        cfg.set_value("download.parallel_folder_count", "").unwrap();
        cfg.set_value("download.max_concurrent_per_folder", "")
            .unwrap();
        assert_eq!(cfg.download.parallel_folder_count, None);
        assert_eq!(cfg.download.max_concurrent_per_folder, None);
        assert_eq!(cfg.get_value("download.parallel_folder_count").unwrap(), "");
    }

    #[test]
    fn bad_input_is_rejected_and_changes_nothing() {
        let cases = [
            ("no.such.key", "1"),
            ("folders.x.name", "a"),
            ("download.max_concurrent", "many"),
            ("download.max_concurrent", "-1"),
            ("download.retry_count", ""),
            ("download.max_concurrent_per_folder", "x"),
            ("download.referrer.policy", "sometimes"),
            ("scripts.enabled", "maybe"),
            ("scripts.enabled", "1"),
            ("scripts.enabled", "0"),
            ("scripts.enabled", "t"),
            ("scripts.enabled", "TRUE"),
            ("scripts.enabled", "False"),
            ("gui.theme", "blue"),
            ("gui.density", "3"),
            ("gui.on_close", "maybe"),
            ("gui.font_size", "7"),
            ("gui.font_size", "99"),
            ("gui.log_font_size", "-1"),
        ];
        let mut cfg = Config::default();
        let before = cfg.clone();
        for (key, value) in cases {
            assert!(cfg.set_value(key, value).is_err(), "{key} = {value:?}");
            assert_eq!(cfg, before, "{key} = {value:?} changed the config");
        }

        let err = cfg.get_value("no.such.key").unwrap_err().to_string();
        assert_eq!(err, "unknown configuration key: no.such.key");
        let err = format!("{:#}", cfg.set_value("scripts.enabled", "1").unwrap_err());
        assert!(
            err.starts_with("invalid value for scripts.enabled"),
            "{err}"
        );
    }
}
