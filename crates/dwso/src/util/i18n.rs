//! UI message lookup.
//!
//! The embedded `locales/en.toml` and `locales/ja.toml` are the base. A file
//! `<config>/locales/<lang>.toml` replaces single messages, so a user can fix
//! one wording without copying the whole file. Both files are flat
//! `id = "text"` tables whose texts may contain `{{.name}}` placeholders.

use std::collections::HashMap;
use std::fmt::{Display, Write as _};
use std::fs;
use std::io;
use std::path::Path;
use std::sync::{Arc, LazyLock, PoisonError, RwLock};

const EN: &str = include_str!("../../../../locales/en.toml");
const JA: &str = include_str!("../../../../locales/ja.toml");

type Messages = HashMap<String, String>;

/// Resolves message ids for one language, falling back to English.
pub struct Translator {
    lang: &'static str,
    /// Messages of `lang`; empty when `lang` is English.
    primary: Messages,
    english: Messages,
}

impl Translator {
    /// Builds a translator for `lang`, which is `"en"` or `"ja"` (case and
    /// surrounding blanks are ignored). Any other language yields English and
    /// a logged warning. `locales_dir` is the directory holding override
    /// files; a bad override is logged and skipped.
    ///
    /// # Panics
    ///
    /// Panics when an embedded message file does not parse, which is a bug in
    /// the shipped files and not a runtime condition.
    pub fn new(lang: &str, locales_dir: Option<&Path>) -> Self {
        let (translator, warnings) = Self::build(lang, locales_dir);
        for warning in warnings {
            tracing::warn!("{warning}");
        }
        translator
    }

    /// Builds the translator and returns the warnings instead of logging them,
    /// so tests can assert on them without a tracing subscriber.
    fn build(lang: &str, locales_dir: Option<&Path>) -> (Self, Vec<String>) {
        let mut warnings = Vec::new();
        let lang = match lang.trim().to_ascii_lowercase().as_str() {
            "en" => "en",
            "ja" => "ja",
            other => {
                warnings.push(format!("unsupported language '{other}', using English"));
                "en"
            }
        };

        let mut english = parse_embedded("en.toml", EN);
        let mut primary = if lang == "ja" {
            parse_embedded("ja.toml", JA)
        } else {
            Messages::new()
        };
        if let Some(dir) = locales_dir {
            // Applied after the embedded files so each override wins.
            load_override(&dir.join("en.toml"), &mut english, &mut warnings);
            if lang == "ja" {
                load_override(&dir.join("ja.toml"), &mut primary, &mut warnings);
            }
        }

        (
            Self {
                lang,
                primary,
                english,
            },
            warnings,
        )
    }

    /// The language in use, `"en"` or `"ja"`.
    pub fn lang(&self) -> &'static str {
        self.lang
    }

    /// Returns the message for `id`, or `[missing: <id>]` when neither the
    /// selected language nor English has it.
    pub fn t(&self, id: &str) -> String {
        self.t_args(id, &[])
    }

    /// Like [`Translator::t`], with `{{.name}}` placeholders replaced by the
    /// matching entry of `args`. A placeholder without an entry stays as written.
    pub fn t_args(&self, id: &str, args: &[(&str, &dyn Display)]) -> String {
        match self.primary.get(id).or_else(|| self.english.get(id)) {
            Some(template) => render(template, args),
            None => {
                tracing::debug!(id, "missing translation");
                format!("[missing: {id}]")
            }
        }
    }
}

fn parse_embedded(name: &str, text: &str) -> Messages {
    toml::from_str(text).unwrap_or_else(|e| panic!("embedded {name} is invalid: {e}"))
}

/// Merges the override file at `path` into `messages`. A missing file is
/// normal; a file that cannot be read or is not a flat table of strings is
/// skipped as a whole.
fn load_override(path: &Path, messages: &mut Messages, warnings: &mut Vec<String>) {
    let text = match fs::read_to_string(path) {
        Ok(text) => text,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return,
        Err(e) => {
            warnings.push(format!("ignoring locale override {}: {e}", path.display()));
            return;
        }
    };
    match toml::from_str::<Messages>(&text) {
        Ok(overrides) => messages.extend(overrides),
        Err(e) => warnings.push(format!("ignoring locale override {}: {e}", path.display())),
    }
}

/// Substitutes `{{.name}}` placeholders in one pass, so a value that itself
/// contains `{{.x}}` is not expanded again.
fn render(template: &str, args: &[(&str, &dyn Display)]) -> String {
    let mut out = String::with_capacity(template.len());
    let mut rest = template;
    while let Some(start) = rest.find("{{.") {
        let after = &rest[start + 3..];
        let Some(end) = after.find("}}") else {
            break;
        };
        out.push_str(&rest[..start]);
        match args.iter().find(|(name, _)| *name == &after[..end]) {
            // Writing into a String cannot fail.
            Some((_, value)) => _ = write!(out, "{value}"),
            None => out.push_str(&rest[start..start + 3 + end + 2]),
        }
        rest = &after[end + 2..];
    }
    out.push_str(rest);
    out
}

static CURRENT: LazyLock<RwLock<Arc<Translator>>> =
    LazyLock::new(|| RwLock::new(Arc::new(Translator::new("en", None))));

/// Selects the language used by [`t`] and [`t_args`]. Called at startup and
/// when the configuration is reloaded.
pub fn init(lang: &str, locales_dir: Option<&Path>) {
    let translator = Arc::new(Translator::new(lang, locales_dir));
    *CURRENT.write().unwrap_or_else(PoisonError::into_inner) = translator;
}

/// The process-wide translator set by [`init`] (English until then).
pub fn current() -> Arc<Translator> {
    CURRENT
        .read()
        .unwrap_or_else(PoisonError::into_inner)
        .clone()
}

/// Message for `id` in the process-wide language.
pub fn t(id: &str) -> String {
    current().t(id)
}

/// Message for `id` with placeholders filled, in the process-wide language.
pub fn t_args(id: &str, args: &[(&str, &dyn Display)]) -> String {
    current().t_args(id, args)
}

#[cfg(test)]
mod tests {
    use super::*;
    use regex::Regex;
    use std::collections::BTreeSet;
    use std::path::PathBuf;
    use tempfile::TempDir;

    fn placeholders(msg: &str) -> BTreeSet<String> {
        Regex::new(r"\{\{\.([A-Za-z0-9_]+)\}\}")
            .unwrap()
            .captures_iter(msg)
            .map(|c| c[1].to_string())
            .collect()
    }

    fn write_override(dir: &TempDir, lang: &str, content: &str) {
        fs::write(dir.path().join(format!("{lang}.toml")), content).unwrap();
    }

    fn embedded(lang: &str) -> Messages {
        match lang {
            "en" => parse_embedded("en.toml", EN),
            _ => parse_embedded("ja.toml", JA),
        }
    }

    #[test]
    fn locales_have_same_ids_and_variables() {
        let en = embedded("en");
        let ja = embedded("ja");
        assert!(!en.is_empty(), "en.toml is empty");
        for (id, msg) in &en {
            let other = ja
                .get(id)
                .unwrap_or_else(|| panic!("id '{id}' is in en.toml but not in ja.toml"));
            assert_eq!(
                placeholders(msg),
                placeholders(other),
                "variables of '{id}' differ between en and ja"
            );
        }
        for id in ja.keys() {
            assert!(
                en.contains_key(id),
                "id '{id}' is in ja.toml but not in en.toml"
            );
        }
    }

    #[test]
    fn every_template_renders_its_variables() {
        for lang in ["en", "ja"] {
            let translator = Translator::new(lang, None);
            for (id, msg) in embedded(lang) {
                let vars = placeholders(&msg);
                let values: Vec<String> = vars.iter().map(|v| format!("<<{v}>>")).collect();
                let args: Vec<(&str, &dyn Display)> = vars
                    .iter()
                    .zip(&values)
                    .map(|(v, value)| (v.as_str(), value as &dyn Display))
                    .collect();
                let got = translator.t_args(&id, &args);
                assert!(
                    !got.contains("[missing:") && !got.contains("{{"),
                    "{lang} '{id}' rendered '{got}'"
                );
                for value in &values {
                    assert!(got.contains(value), "{lang} '{id}': '{got}' lacks {value}");
                }
            }
        }
    }

    #[test]
    fn lookup_and_missing_id() {
        let en = Translator::new("en", None);
        let ja = Translator::new("ja", None);
        assert_eq!(en.lang(), "en");
        assert_eq!(en.t("cmd-error-invalid-uuid"), "Invalid UUID");
        assert_eq!(ja.t("cmd-error-invalid-uuid"), "無効なUUID");
        assert_eq!(
            en.t_args("cmd-error-folder-not-found", &[("folder", &"Docs")]),
            "Folder 'Docs' not found"
        );
        assert_eq!(en.t("no-such-id"), "[missing: no-such-id]");
        assert_eq!(ja.t("no-such-id"), "[missing: no-such-id]");
    }

    #[test]
    fn render_handles_unknown_repeated_and_nested_placeholders() {
        let args: &[(&str, &dyn Display)] = &[("a", &"{{.b}}"), ("n", &7)];
        assert_eq!(
            render("{{.a}}|{{.a}}|{{.n}}|{{.zz}}", args),
            "{{.b}}|{{.b}}|7|{{.zz}}"
        );
        assert_eq!(render("open {{.a", args), "open {{.a");
        assert_eq!(render("no placeholders", args), "no placeholders");
    }

    #[test]
    fn unsupported_language_uses_english() {
        for lang in ["fr", "", "en-US"] {
            let (translator, warnings) = Translator::build(lang, None);
            assert_eq!(translator.lang(), "en", "language '{lang}'");
            assert_eq!(translator.t("cmd-error-invalid-uuid"), "Invalid UUID");
            assert_eq!(warnings.len(), 1, "language '{lang}': {warnings:?}");
            assert!(warnings[0].contains("unsupported language"), "{warnings:?}");
        }
        let (translator, warnings) = Translator::build(" JA ", None);
        assert_eq!(translator.lang(), "ja");
        assert_eq!(translator.t("cmd-error-invalid-uuid"), "無効なUUID");
        assert!(warnings.is_empty(), "{warnings:?}");
    }

    #[test]
    fn override_replaces_one_message() {
        let dir = TempDir::new().unwrap();
        write_override(&dir, "ja", "cmd-error-invalid-uuid = \"UUIDが違う\"\n");

        let (translator, warnings) = Translator::build("ja", Some(dir.path()));
        assert!(warnings.is_empty(), "{warnings:?}");
        assert_eq!(translator.t("cmd-error-invalid-uuid"), "UUIDが違う");
        assert_eq!(
            translator.t("cmd-error-invalid-config"),
            "無効な設定フォーマット"
        );
        // The ja override does not touch English.
        let (english, _) = Translator::build("en", Some(dir.path()));
        assert_eq!(english.t("cmd-error-invalid-uuid"), "Invalid UUID");
    }

    #[test]
    fn override_with_variables() {
        let dir = TempDir::new().unwrap();
        write_override(
            &dir,
            "en",
            "cmd-error-folder-not-found = \"No such folder: {{.folder}}\"\n",
        );
        let translator = Translator::new("en", Some(dir.path()));
        assert_eq!(
            translator.t_args("cmd-error-folder-not-found", &[("folder", &"Docs")]),
            "No such folder: Docs"
        );
    }

    #[test]
    fn missing_japanese_message_falls_back_to_english() {
        let dir = TempDir::new().unwrap();
        write_override(&dir, "en", "english-only = \"only in English\"\n");

        let translator = Translator::new("ja", Some(dir.path()));
        assert_eq!(translator.t("english-only"), "only in English");
        assert_eq!(translator.t("neither-has-it"), "[missing: neither-has-it]");
    }

    #[test]
    fn override_with_a_table_is_ignored_and_logged() {
        let dir = TempDir::new().unwrap();
        write_override(
            &dir,
            "en",
            "cmd-error-invalid-uuid = \"changed\"\n[section]\nother = \"x\"\n",
        );
        let (translator, warnings) = Translator::build("en", Some(dir.path()));
        // The whole file is skipped, including its valid top-level message.
        assert_eq!(translator.t("cmd-error-invalid-uuid"), "Invalid UUID");
        assert_eq!(translator.t("other"), "[missing: other]");
        assert_eq!(warnings.len(), 1, "{warnings:?}");
        assert!(
            warnings[0].contains("ignoring locale override"),
            "{warnings:?}"
        );
        assert!(warnings[0].contains("en.toml"), "{warnings:?}");
    }

    #[test]
    fn broken_or_unreadable_override_is_ignored_and_logged() {
        let dir = TempDir::new().unwrap();
        write_override(&dir, "en", "this is = not [ toml\n");
        // A directory named like the file cannot be read as text.
        fs::create_dir(dir.path().join("ja.toml")).unwrap();

        let (translator, warnings) = Translator::build("ja", Some(dir.path()));
        assert_eq!(translator.t("cmd-error-invalid-uuid"), "無効なUUID");
        assert_eq!(warnings.len(), 2, "{warnings:?}");
        assert!(
            warnings
                .iter()
                .all(|w| w.contains("ignoring locale override"))
        );
    }

    #[test]
    fn missing_override_files_are_not_a_warning() {
        let dir = TempDir::new().unwrap();
        let (_, warnings) = Translator::build("ja", Some(&dir.path().join("absent")));
        assert!(warnings.is_empty(), "{warnings:?}");
    }

    /// Literals in the UI code that look like message ids but are not.
    const NOT_MESSAGE_IDS: &[&str] = &[
        "chosen-dir",
        "does-not-exist",
        "folder-1",
        "folder-2",
        "folder-default-dir",
        "xdg-open",
    ];

    /// Candidate message ids: string literals made of lowercase words joined
    /// by hyphens. Comments and char literals are skipped so quotes in them do
    /// not shift the pairing of real string literals.
    fn id_like_literals(source: &str) -> Vec<String> {
        let tokens = Regex::new(r#"//[^\n]*|'(?:[^'\\\n]|\\.)'|"((?:[^"\\]|\\.)*)""#).unwrap();
        let id = Regex::new(r"^[a-z]+(-[a-z0-9]+)+$").unwrap();
        tokens
            .captures_iter(source)
            .filter_map(|c| c.get(1))
            .map(|m| m.as_str().to_string())
            .filter(|s| id.is_match(s))
            .collect()
    }

    #[test]
    fn id_like_literals_skips_comments_and_char_literals() {
        let source = "let a = \"move-up\"; // the \"not-me\" key\nlet b = '\"'; let c = \"two-words\"; let d = \"Plain text\";";
        assert_eq!(id_like_literals(source), ["move-up", "two-words"]);
    }

    fn rust_files(dir: &Path, out: &mut Vec<PathBuf>) {
        for entry in fs::read_dir(dir).unwrap() {
            let path = entry.unwrap().path();
            if path.is_dir() {
                rust_files(&path, out);
            } else if path.extension().is_some_and(|e| e == "rs") {
                out.push(path);
            }
        }
    }

    #[test]
    fn ui_message_ids_exist_in_en_toml() {
        let en = embedded("en");
        let src = Path::new(env!("CARGO_MANIFEST_DIR")).join("src");
        let mut files = Vec::new();
        for sub in ["ui", "tui", "gui"] {
            let dir = src.join(sub);
            if dir.is_dir() {
                rust_files(&dir, &mut files);
            }
        }
        // The names of design tokens and icons look like message ids.
        let gui = src.join("gui");
        files.retain(|file| !file.starts_with(gui.join("style")) && file != &gui.join("icons.rs"));
        for file in files {
            let source = fs::read_to_string(&file).unwrap();
            for literal in id_like_literals(&source) {
                assert!(
                    NOT_MESSAGE_IDS.contains(&literal.as_str()) || en.contains_key(&literal),
                    "{}: '{literal}' is not a message id in en.toml",
                    file.display()
                );
            }
        }
    }
}
