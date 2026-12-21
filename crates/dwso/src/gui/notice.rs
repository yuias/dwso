//! The text of a [`Notice`]. The core sends data, and this is the only place
//! that decides the wording.

use crate::ui::command_i18n::localize_command_error;
use crate::ui::intent::Notice;
use crate::util::i18n::Translator;
use crate::util::url_input::MAX_URLS_PER_REGISTRATION;

/// One line for the status bar. Several findings of one action are joined
/// with "; ".
pub fn text(t: &Translator, notice: &Notice) -> String {
    let count = |id: &str, n: usize| t.t_args(id, &[("count", &n)]);
    // The parts about files that were not read, shared by two variants.
    let file_parts = |skipped_files: usize, too_large: usize| {
        let mut parts = Vec::new();
        if skipped_files > 0 {
            parts.push(count("gui-notice-files-skipped", skipped_files));
        }
        if too_large > 0 {
            parts.push(count("gui-notice-too-large", too_large));
        }
        parts
    };

    match notice {
        Notice::Added {
            folder,
            summary,
            skipped_files,
            too_large,
        } => {
            let mut parts = Vec::new();
            match summary.added {
                0 => {}
                1 => parts.push(t.t_args("gui-notice-added-one", &[("folder", folder)])),
                n => parts.push(t.t_args("gui-notice-added", &[("count", &n), ("folder", folder)])),
            }
            if summary.duplicates > 0 {
                parts.push(count("status-add-duplicates", summary.duplicates));
            }
            if summary.invalid_ranges > 0 {
                parts.push(count("status-add-invalid-range", summary.invalid_ranges));
            }
            // One line has no room for up to 1000 errors, which are mostly the
            // same one; the log of each download has its own.
            if let Some(first) = summary.start_errors.first() {
                parts.push(t.t_args(
                    "status-add-start-failed",
                    &[("count", &summary.start_errors.len()), ("error", first)],
                ));
            }
            if summary.truncated {
                parts.push(count("status-add-truncated", MAX_URLS_PER_REGISTRATION));
            }
            parts.extend(file_parts(*skipped_files, *too_large));
            parts.join("; ")
        }
        Notice::NoUrl {
            skipped_files,
            too_large,
        } => {
            let mut parts = vec![t.t("gui-notice-no-url")];
            parts.extend(file_parts(*skipped_files, *too_large));
            parts.join("; ")
        }
        Notice::Busy(n) => count("gui-notice-busy", *n),
        Notice::Skipped(n) => count("status-item-edit-skipped", *n),
        Notice::NotStarted(n) => count("gui-notice-not-started", *n),
        Notice::Restored { restored, refused } => {
            let mut parts = Vec::new();
            if *restored > 0 {
                parts.push(count("gui-notice-restored", *restored));
            }
            if *refused > 0 {
                parts.push(count("gui-notice-not-restored", *refused));
            }
            parts.join("; ")
        }
        Notice::NotMoved(n) => count("gui-notice-not-moved", *n),
        Notice::OpenFailed(path) => {
            t.t_args("gui-notice-open-failed", &[("path", &path.display())])
        }
        Notice::Failed(error) => localize_command_error(t, error),
        Notice::SaveFailed(error) => t.t_args("gui-notice-save-failed", &[("error", error)]),
        Notice::ConfigReloaded => t.t("cmd-success-config-reloaded"),
        Notice::ScriptsReloaded => t.t("cmd-success-scripts-reloaded"),
        Notice::RestartRequired(fields) => fields
            .iter()
            .map(|field| {
                t.t_args(
                    "settings-restart-notice",
                    &[("label", &t.t(field.label_key()))],
                )
            })
            .collect::<Vec<_>>()
            .join("; "),
        Notice::FontMissing(name) => t.t_args("gui-notice-font-missing", &[("name", name)]),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ui::commands::CommandError;
    use crate::ui::session::AddSummary;
    use crate::ui::settings_fields::ApplicationSettingsField;
    use std::path::PathBuf;

    fn every_notice() -> Vec<Notice> {
        let busy_summary = AddSummary {
            added: 2,
            duplicates: 1,
            invalid_ranges: 1,
            start_errors: vec!["no slot".to_string()],
            truncated: true,
        };
        vec![
            Notice::Added {
                folder: "default".to_string(),
                summary: busy_summary.clone(),
                skipped_files: 1,
                too_large: 1,
            },
            Notice::Added {
                folder: "default".to_string(),
                summary: AddSummary {
                    added: 1,
                    ..AddSummary::default()
                },
                skipped_files: 0,
                too_large: 0,
            },
            Notice::NoUrl {
                skipped_files: 2,
                too_large: 1,
            },
            Notice::Busy(1),
            Notice::Skipped(1),
            Notice::NotStarted(1),
            Notice::Restored {
                restored: 1,
                refused: 1,
            },
            Notice::NotMoved(1),
            Notice::OpenFailed(PathBuf::from("downloads")),
            Notice::Failed(CommandError::EmptyFolderName),
            Notice::SaveFailed("disk full".to_string()),
            Notice::ConfigReloaded,
            Notice::ScriptsReloaded,
            Notice::RestartRequired(vec![ApplicationSettingsField::RetryCount]),
            Notice::FontMissing("Noto".to_string()),
        ]
    }

    #[test]
    fn every_notice_has_a_text_in_both_languages() {
        for lang in ["en", "ja"] {
            let t = Translator::new(lang, None);
            for notice in every_notice() {
                let text = text(&t, &notice);
                assert!(!text.is_empty(), "{lang}: {notice:?} has no text");
                assert!(!text.contains("[missing:"), "{lang}: {notice:?}: {text}");
                assert!(!text.contains("{{."), "{lang}: {notice:?}: {text}");
            }
        }
    }

    #[test]
    fn the_parts_of_added_are_joined_with_semicolons() {
        let t = Translator::new("en", None);
        let notice = Notice::Added {
            folder: "default".to_string(),
            summary: AddSummary {
                added: 2,
                duplicates: 1,
                ..AddSummary::default()
            },
            skipped_files: 0,
            too_large: 0,
        };
        assert_eq!(
            text(&t, &notice),
            "Added 2 downloads to default; 1 duplicate URL(s) skipped"
        );
    }
}
