//! Localization for [`CommandError`] values returned by `ui::commands`.
//!
//! Keeping this mapping outside the command layer is what lets that layer stay
//! free of any i18n dependency: `CommandError` carries machine-readable data,
//! and this is where each variant becomes a translated, user-facing string.
//! It takes only a `Translator` so every front end can share it.

use crate::ui::commands::CommandError;
use crate::util::i18n::Translator;

/// Translate a [`CommandError`] into a localized, user-facing message.
pub fn localize_command_error(i18n: &Translator, err: &CommandError) -> String {
    match err {
        CommandError::InvalidUuid => i18n.t("cmd-error-invalid-uuid"),
        CommandError::InvalidConfig => i18n.t("cmd-error-invalid-config"),
        CommandError::ScriptsDisabled => i18n.t("cmd-error-scripts-disabled"),
        CommandError::ReloadActiveDownloads => i18n.t("cmd-error-reload-active-downloads"),
        CommandError::EmptyFolderName => i18n.t("cmd-error-empty-folder-name"),
        CommandError::EmptyDefaultDirectory => i18n.t("cmd-error-empty-default-directory"),
        CommandError::EmptyFolderSavePath => i18n.t("cmd-error-empty-folder-save-path"),
        CommandError::DuplicateFolderName { name } => {
            i18n.t_args("cmd-error-duplicate-folder-name", &[("name", name)])
        }
        CommandError::DefaultFolderRename => i18n.t("cmd-error-default-folder-rename"),
        CommandError::DefaultFolderDelete => i18n.t("cmd-error-default-folder-delete"),
        CommandError::FolderBusy { count } => {
            i18n.t_args("cmd-error-folder-busy", &[("count", count)])
        }
        CommandError::StartDownload { error } => {
            i18n.t_args("cmd-error-start-download", &[("error", error)])
        }
        CommandError::PauseDownload { error } => {
            i18n.t_args("cmd-error-pause-download", &[("error", error)])
        }
        CommandError::RemoveDownload { error } => {
            i18n.t_args("cmd-error-remove-download", &[("error", error)])
        }
        CommandError::ChangeFolder { error } => {
            i18n.t_args("cmd-error-change-folder", &[("error", error)])
        }
        CommandError::ValidationFailed { error } => {
            i18n.t_args("cmd-error-validation-failed", &[("error", error)])
        }
        CommandError::SaveConfig { error } => {
            i18n.t_args("cmd-error-save-config", &[("error", error)])
        }
        CommandError::FolderNotFound { folder } => {
            i18n.t_args("cmd-error-folder-not-found", &[("folder", folder)])
        }
        CommandError::ReloadScripts { error } => {
            i18n.t_args("cmd-error-reload-scripts", &[("error", error)])
        }
        CommandError::ReloadConfig { error } => {
            i18n.t_args("cmd-error-reload-config", &[("error", error)])
        }
        // Internal/developer-facing; no translation catalog entry.
        CommandError::Serialization { error } => error.clone(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn text(s: &str) -> String {
        s.to_string()
    }

    #[test]
    fn every_variant_has_a_message_in_both_languages() {
        let errors = [
            CommandError::InvalidUuid,
            CommandError::InvalidConfig,
            CommandError::ScriptsDisabled,
            CommandError::ReloadActiveDownloads,
            CommandError::EmptyFolderName,
            CommandError::EmptyDefaultDirectory,
            CommandError::EmptyFolderSavePath,
            CommandError::DuplicateFolderName {
                name: text("Movies"),
            },
            CommandError::DefaultFolderRename,
            CommandError::DefaultFolderDelete,
            CommandError::FolderBusy { count: 2 },
            CommandError::StartDownload { error: text("E") },
            CommandError::PauseDownload { error: text("E") },
            CommandError::RemoveDownload { error: text("E") },
            CommandError::ChangeFolder { error: text("E") },
            CommandError::ValidationFailed { error: text("E") },
            CommandError::SaveConfig { error: text("E") },
            CommandError::FolderNotFound { folder: text("E") },
            CommandError::ReloadScripts { error: text("E") },
            CommandError::ReloadConfig { error: text("E") },
        ];
        for lang in ["en", "ja"] {
            let translator = Translator::new(lang, None);
            for err in &errors {
                let msg = localize_command_error(&translator, err);
                assert!(
                    !msg.contains("[missing:") && !msg.contains("{{"),
                    "{lang} {err:?}: {msg}"
                );
            }
        }

        let en = Translator::new("en", None);
        let duplicate = CommandError::DuplicateFolderName {
            name: text("Movies"),
        };
        assert!(localize_command_error(&en, &duplicate).contains("Movies"));
        // Developer-facing text is passed through untranslated.
        let serialization = CommandError::Serialization {
            error: text("bad json"),
        };
        assert_eq!(localize_command_error(&en, &serialization), "bad json");
    }
}
