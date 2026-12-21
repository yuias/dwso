//! Turns an edited settings draft into the per-field [`Command`]s that apply it.
//!
//! Each `Update*` command carries its own validation, so a front end sends
//! only the fields that differ instead of replacing the whole config. The
//! commands are applied together to the current config
//! (`Session::apply_settings`); the order is fixed so that the first refusal
//! is the same for the same draft.

use std::collections::{BTreeMap, BTreeSet};

use crate::app::config::{Config, Folder, Gui, ValidationError};
use crate::ui::commands::{Command, CommandError, Names, edit_config_with};
use crate::ui::settings_fields::{ApplicationSettingsField, SettingsField};

/// The field of a settings draft that a refused change belongs to, so a front
/// end can mark it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SettingsTarget {
    App(ApplicationSettingsField),
    /// A field of the folder with this id.
    Folder(String, SettingsField),
    Gui,
}

/// Why a settings draft was refused. Nothing of it was applied.
#[derive(Debug, Clone)]
pub struct SettingsError {
    pub error: CommandError,
    /// `None` when no single field is to blame.
    pub target: Option<SettingsTarget>,
}

/// Commands that turn `original` into `draft`, in application order.
///
/// Folders present in only one of the two configs are ignored: adding and
/// removing folders is done immediately through `CreateFolder` /
/// `DeleteFolder`, not through the draft. Default headers have no command and
/// are never compared.
pub fn settings_commands(original: &Config, draft: &Config) -> Vec<Command> {
    let mut out = Vec::new();

    // General
    if original.general.language != draft.general.language {
        out.push(Command::UpdateLanguage {
            value: draft.general.language.clone(),
        });
    }
    if original.general.skip_download_preview != draft.general.skip_download_preview {
        out.push(Command::UpdateSkipDownloadPreview {
            value: draft.general.skip_download_preview,
        });
    }

    // Downloads
    let (od, dd) = (&original.download, &draft.download);
    if od.default_directory != dd.default_directory {
        out.push(Command::UpdateDefaultDirectory {
            value: dd.default_directory.clone(),
        });
    }
    if od.max_concurrent != dd.max_concurrent {
        out.push(Command::UpdateMaxConcurrent {
            value: dd.max_concurrent,
        });
    }
    if od.max_concurrent_per_folder != dd.max_concurrent_per_folder {
        out.push(Command::UpdateMaxConcurrentPerFolder {
            value: dd.max_concurrent_per_folder,
        });
    }
    if od.parallel_folder_count != dd.parallel_folder_count {
        out.push(Command::UpdateMaxActiveFolders {
            value: dd.parallel_folder_count,
        });
    }
    if od.retry_count != dd.retry_count {
        out.push(Command::UpdateRetryCount {
            value: dd.retry_count,
        });
    }

    // Connection
    if od.user_agent != dd.user_agent {
        out.push(Command::UpdateUserAgent {
            value: dd.user_agent.clone(),
        });
    }
    if od.referrer != dd.referrer {
        out.push(Command::UpdateReferrer {
            referrer: dd.referrer.clone(),
        });
    }

    // Scripts
    if original.scripts.enabled != draft.scripts.enabled {
        out.push(Command::UpdateScriptsEnabled {
            value: draft.scripts.enabled,
        });
    }
    for filename in sorted_union(&original.scripts.files, &draft.scripts.files) {
        // A missing entry means enabled, so compare effective values: an
        // explicit `true` and an absent key are the same setting.
        let before = original
            .scripts
            .files
            .get(&filename)
            .copied()
            .unwrap_or(true);
        let after = draft.scripts.files.get(&filename).copied().unwrap_or(true);
        if before != after {
            out.push(Command::SetScriptFileEnabled {
                filename,
                enabled: after,
            });
        }
    }

    // The window
    if original.gui != draft.gui {
        out.push(Command::UpdateGui {
            gui: draft.gui.clone(),
        });
    }

    // Folders
    for (id, draft_folder) in &draft.folders {
        if let Some(original_folder) = original.folders.get(id) {
            folder_commands(id, original_folder, draft_folder, &mut out);
        }
    }

    out
}

/// Applies one command of `settings_commands(original, _)` to `config`, which
/// is the current config and not necessarily `original`. A refusal names the
/// field of the command.
pub fn apply_command(
    config: &mut Config,
    original: &Config,
    command: &Command,
) -> Result<(), SettingsError> {
    let result = match command {
        // The command carries the whole table of the draft. Only the values
        // that the draft changed are taken, so a `config set gui.*` made after
        // the dialog opened is not overwritten by the values it opened with.
        Command::UpdateGui { gui } => {
            merge_gui(&mut config.gui, &original.gui, gui);
            Ok(())
        }
        // The policy and the text of a referrer are one value of the config and
        // two settings of the dialog. A draft that changed the text must not
        // write back a policy that was changed elsewhere meanwhile.
        Command::UpdateReferrer { referrer } => {
            let (current, before) = (&mut config.download.referrer, &original.download.referrer);
            if before.policy != referrer.policy {
                current.policy = referrer.policy;
            }
            if before.custom != referrer.custom {
                current.custom.clone_from(&referrer.custom);
            }
            Ok(())
        }
        // A rename is checked against the final names by `check_final_names`,
        // so that a chain or a swap is not refused by the order of its renames.
        _ => edit_config_with(config, command, Names::Later),
    };
    result.map_err(|error| SettingsError {
        error,
        target: target_of(command),
    })
}

/// The rule that a rename checks at once, for a draft: after all of its
/// commands were applied to `config`, no folder that the draft renamed has the
/// name of another folder. Names that two folders had before, and the draft did
/// not touch, are not its fault. The error is that of the single command, and
/// names the folder that was renamed.
pub fn check_final_names(config: &Config, commands: &[Command]) -> Result<(), SettingsError> {
    for command in commands {
        let Command::UpdateFolderName { folder_id, .. } = command else {
            continue;
        };
        let Some(name) = config.folders.get(folder_id).map(|folder| &folder.name) else {
            continue;
        };
        if config
            .folders
            .iter()
            .any(|(id, folder)| id != folder_id && folder.name == *name)
        {
            return Err(SettingsError {
                error: CommandError::DuplicateFolderName { name: name.clone() },
                target: target_of(command),
            });
        }
    }
    Ok(())
}

fn merge_gui(current: &mut Gui, original: &Gui, draft: &Gui) {
    macro_rules! take_changed {
        ($($field:ident),*) => {
            $(if original.$field != draft.$field {
                current.$field = draft.$field.clone();
            })*
        };
    }
    take_changed!(
        theme,
        density,
        on_close,
        font_family,
        font_size,
        log_font_family,
        log_font_size
    );
}

/// The field that `command` changes, for a command of `settings_commands`.
pub fn target_of(command: &Command) -> Option<SettingsTarget> {
    use ApplicationSettingsField as App;
    let app = |field| Some(SettingsTarget::App(field));
    let folder = |id: &String, field| Some(SettingsTarget::Folder(id.clone(), field));
    match command {
        Command::UpdateLanguage { .. } => app(App::Language),
        Command::UpdateSkipDownloadPreview { .. } => app(App::SkipDownloadPreview),
        Command::UpdateDefaultDirectory { .. } => app(App::DefaultDirectory),
        Command::UpdateMaxConcurrent { .. } => app(App::MaxConcurrent),
        Command::UpdateMaxConcurrentPerFolder { .. } => app(App::MaxConcurrentPerFolder),
        Command::UpdateMaxActiveFolders { .. } => app(App::MaxActiveFolders),
        Command::UpdateRetryCount { .. } => app(App::RetryCount),
        Command::UpdateUserAgent { .. } => app(App::UserAgent),
        Command::UpdateReferrer { .. } => app(App::ReferrerPolicy),
        Command::UpdateScriptsEnabled { .. } => app(App::ScriptsEnabled),
        Command::UpdateGui { .. } => Some(SettingsTarget::Gui),
        Command::UpdateFolderName { folder_id, .. } => folder(folder_id, SettingsField::FolderName),
        Command::UpdateFolderSavePath { folder_id, .. } => {
            folder(folder_id, SettingsField::FolderSavePath)
        }
        Command::UpdateFolderAutoDateDirectory { folder_id, .. } => {
            folder(folder_id, SettingsField::FolderAutoDate)
        }
        Command::UpdateFolderAutoStartDownloads { folder_id, .. } => {
            folder(folder_id, SettingsField::FolderAutoStart)
        }
        Command::UpdateFolderPreventDuplicateUrl { folder_id, .. } => {
            folder(folder_id, SettingsField::FolderPreventDuplicateUrl)
        }
        Command::UpdateFolderScriptsEnabled { folder_id, .. }
        | Command::SetFolderScriptFileOverride { folder_id, .. } => {
            folder(folder_id, SettingsField::FolderScripts)
        }
        Command::UpdateFolderMaxConcurrent { folder_id, .. } => {
            folder(folder_id, SettingsField::FolderMaxConcurrent)
        }
        Command::UpdateFolderUserAgent { folder_id, .. } => {
            folder(folder_id, SettingsField::FolderUserAgent)
        }
        Command::UpdateFolderReferrer { folder_id, .. } => {
            folder(folder_id, SettingsField::FolderReferrerPolicy)
        }
        // A switch of one script file has no row of its own and cannot fail.
        _ => None,
    }
}

/// The field to blame for a problem that `validate` found after `commands`
/// were applied. For the rule that per folder times folders is at most the
/// total, it is the last changed one of total, per folder and folders; none
/// of them changed means that something else broke the rule.
pub fn validation_target(error: &ValidationError, commands: &[Command]) -> Option<SettingsTarget> {
    use ApplicationSettingsField as App;
    match error {
        ValidationError::ConcurrencyConstraint { .. } => [
            App::MaxActiveFolders,
            App::MaxConcurrentPerFolder,
            App::MaxConcurrent,
        ]
        .into_iter()
        .find(|field| {
            commands
                .iter()
                .any(|command| target_of(command) == Some(SettingsTarget::App(*field)))
        })
        .map(SettingsTarget::App),
        ValidationError::FolderMaxExceedsApp { folder_id, .. } => Some(SettingsTarget::Folder(
            folder_id.clone(),
            SettingsField::FolderMaxConcurrent,
        )),
        ValidationError::ScriptsEnabledWhenDisabled(folder_id) => Some(SettingsTarget::Folder(
            folder_id.clone(),
            SettingsField::FolderScripts,
        )),
        ValidationError::HeapLimitFactorOutOfRange => None,
    }
}

fn folder_commands(id: &str, original: &Folder, draft: &Folder, out: &mut Vec<Command>) {
    let folder_id = || id.to_string();
    for field in SettingsField::all() {
        match field {
            SettingsField::FolderName => {
                if original.name != draft.name {
                    out.push(Command::UpdateFolderName {
                        folder_id: folder_id(),
                        value: draft.name.clone(),
                    });
                }
            }
            SettingsField::FolderSavePath => {
                if original.save_path != draft.save_path {
                    out.push(Command::UpdateFolderSavePath {
                        folder_id: folder_id(),
                        value: draft.save_path.clone(),
                    });
                }
            }
            SettingsField::FolderAutoDate => {
                if original.auto_date_directory != draft.auto_date_directory {
                    out.push(Command::UpdateFolderAutoDateDirectory {
                        folder_id: folder_id(),
                        value: draft.auto_date_directory,
                    });
                }
            }
            SettingsField::FolderAutoStart => {
                if original.auto_start_downloads != draft.auto_start_downloads {
                    out.push(Command::UpdateFolderAutoStartDownloads {
                        folder_id: folder_id(),
                        value: draft.auto_start_downloads,
                    });
                }
            }
            SettingsField::FolderPreventDuplicateUrl => {
                if original.prevent_duplicate_url != draft.prevent_duplicate_url {
                    out.push(Command::UpdateFolderPreventDuplicateUrl {
                        folder_id: folder_id(),
                        value: draft.prevent_duplicate_url,
                    });
                }
            }
            SettingsField::FolderScripts => {
                if original.scripts_enabled != draft.scripts_enabled {
                    out.push(Command::UpdateFolderScriptsEnabled {
                        folder_id: folder_id(),
                        value: draft.scripts_enabled,
                    });
                }
                // Per-file overrides belong to the same Scripts row, so they
                // follow it directly.
                let empty = BTreeMap::new();
                let before = original.script_files.as_ref().unwrap_or(&empty);
                let after = draft.script_files.as_ref().unwrap_or(&empty);
                for filename in sorted_union(before, after) {
                    let (b, a) = (
                        before.get(&filename).copied(),
                        after.get(&filename).copied(),
                    );
                    if b != a {
                        out.push(Command::SetFolderScriptFileOverride {
                            folder_id: folder_id(),
                            filename,
                            value: a,
                        });
                    }
                }
            }
            SettingsField::FolderMaxConcurrent => {
                if original.max_concurrent != draft.max_concurrent {
                    out.push(Command::UpdateFolderMaxConcurrent {
                        folder_id: folder_id(),
                        value: draft.max_concurrent,
                    });
                }
            }
            SettingsField::FolderUserAgent => {
                if original.user_agent != draft.user_agent {
                    out.push(Command::UpdateFolderUserAgent {
                        folder_id: folder_id(),
                        value: draft.user_agent.clone(),
                    });
                }
            }
            SettingsField::FolderReferrerPolicy => {
                if original.referrer != draft.referrer {
                    out.push(Command::UpdateFolderReferrer {
                        folder_id: folder_id(),
                        referrer: draft.referrer.clone(),
                    });
                }
            }
            // Read-only in the settings UI; no command edits it.
            SettingsField::FolderHeaders => {}
        }
    }
}

fn sorted_union(a: &BTreeMap<String, bool>, b: &BTreeMap<String, bool>) -> Vec<String> {
    a.keys()
        .chain(b.keys())
        .cloned()
        .collect::<BTreeSet<_>>()
        .into_iter()
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::referrer::{Referrer, ReferrerPolicy};
    use std::path::PathBuf;

    fn config_with_folders(ids: &[&str]) -> Config {
        let mut config = Config::default();
        for id in ids {
            config.folders.insert(
                id.to_string(),
                Folder {
                    name: id.to_string(),
                    ..Folder::default()
                },
            );
        }
        config
    }

    fn custom_referrer(text: &str) -> Referrer {
        Referrer {
            policy: ReferrerPolicy::Custom,
            custom: text.to_string(),
        }
    }

    #[test]
    fn unchanged_and_unmatched_folders_yield_no_commands() {
        let original = config_with_folders(&["a"]);
        assert!(settings_commands(&original, &original.clone()).is_empty());

        let mut with_new = original.clone();
        with_new.folders.insert(
            "new".to_string(),
            Folder {
                name: "new".to_string(),
                ..Folder::default()
            },
        );
        let mut without = original.clone();
        without.folders.clear();
        assert!(settings_commands(&original, &with_new).is_empty());
        assert!(settings_commands(&original, &without).is_empty());
    }

    #[test]
    fn folder_script_override_to_inherit_yields_none_value() {
        let mut original = config_with_folders(&["a"]);
        original.folders.get_mut("a").unwrap().script_files =
            Some(BTreeMap::from([("x.js".to_string(), false)]));
        let mut draft = original.clone();
        draft.folders.get_mut("a").unwrap().script_files = None;

        assert_eq!(
            settings_commands(&original, &draft),
            vec![Command::SetFolderScriptFileOverride {
                folder_id: "a".to_string(),
                filename: "x.js".to_string(),
                value: None,
            }]
        );
    }

    #[test]
    fn a_validation_problem_is_blamed_on_the_field_that_caused_it() {
        let folder = |id: &str, field| Some(SettingsTarget::Folder(id.to_string(), field));
        let exceeds = ValidationError::FolderMaxExceedsApp {
            folder_id: "a".to_string(),
            folder_max: 5,
            app_max: 3,
        };
        let scripts = ValidationError::ScriptsEnabledWhenDisabled("b".to_string());
        assert_eq!(
            validation_target(&exceeds, &[]),
            folder("a", SettingsField::FolderMaxConcurrent)
        );
        assert_eq!(
            validation_target(&scripts, &[]),
            folder("b", SettingsField::FolderScripts)
        );
        assert_eq!(
            validation_target(&ValidationError::HeapLimitFactorOutOfRange, &[]),
            None
        );

        // Of total, per folder and folders, the last that the draft changed.
        let constraint = ValidationError::ConcurrencyConstraint {
            max_concurrent: 3,
            per_folder: 3,
            parallel: 2,
            calculated: 6,
        };
        let total = Command::UpdateMaxConcurrent { value: 3 };
        let per_folder = Command::UpdateMaxConcurrentPerFolder { value: Some(3) };
        let folders = Command::UpdateMaxActiveFolders { value: Some(2) };
        let app = |field| Some(SettingsTarget::App(field));
        assert_eq!(
            validation_target(&constraint, &[total.clone(), per_folder.clone(), folders]),
            app(ApplicationSettingsField::MaxActiveFolders)
        );
        assert_eq!(
            validation_target(&constraint, &[total.clone(), per_folder]),
            app(ApplicationSettingsField::MaxConcurrentPerFolder)
        );
        assert_eq!(
            validation_target(&constraint, &[total]),
            app(ApplicationSettingsField::MaxConcurrent)
        );
        assert_eq!(validation_target(&constraint, &[]), None);
    }

    #[test]
    fn order_is_stable() {
        let original = config_with_folders(&["a", "b"]);
        let mut draft = original.clone();

        {
            let b = draft.folders.get_mut("b").unwrap();
            b.name = "b2".to_string();
            b.max_concurrent = Some(1);
        }
        {
            let a = draft.folders.get_mut("a").unwrap();
            a.name = "a2".to_string();
            a.prevent_duplicate_url = true;
            a.scripts_enabled = Some(false);
            a.script_files = Some(BTreeMap::from([
                ("z.js".to_string(), true),
                ("m.js".to_string(), false),
            ]));
            a.referrer = Some(custom_referrer("f"));
        }
        draft.scripts.files.insert("y.js".to_string(), false);
        draft.scripts.files.insert("c.js".to_string(), false);
        draft.gui.theme = "dark".to_string();
        draft.scripts.enabled = !original.scripts.enabled;
        draft.download.referrer = custom_referrer("x");
        draft.download.user_agent = "ua".to_string();
        draft.download.retry_count += 1;
        draft.download.parallel_folder_count = Some(2);
        draft.download.max_concurrent_per_folder = Some(1);
        draft.download.max_concurrent += 1;
        draft.download.default_directory = PathBuf::from("elsewhere");
        draft.general.skip_download_preview = !original.general.skip_download_preview;
        draft.general.language = "ja".to_string();

        let expected = vec![
            Command::UpdateLanguage {
                value: "ja".to_string(),
            },
            Command::UpdateSkipDownloadPreview {
                value: draft.general.skip_download_preview,
            },
            Command::UpdateDefaultDirectory {
                value: PathBuf::from("elsewhere"),
            },
            Command::UpdateMaxConcurrent {
                value: draft.download.max_concurrent,
            },
            Command::UpdateMaxConcurrentPerFolder { value: Some(1) },
            Command::UpdateMaxActiveFolders { value: Some(2) },
            Command::UpdateRetryCount {
                value: draft.download.retry_count,
            },
            Command::UpdateUserAgent {
                value: "ua".to_string(),
            },
            Command::UpdateReferrer {
                referrer: custom_referrer("x"),
            },
            Command::UpdateScriptsEnabled {
                value: draft.scripts.enabled,
            },
            Command::SetScriptFileEnabled {
                filename: "c.js".to_string(),
                enabled: false,
            },
            Command::SetScriptFileEnabled {
                filename: "y.js".to_string(),
                enabled: false,
            },
            Command::UpdateGui {
                gui: draft.gui.clone(),
            },
            Command::UpdateFolderName {
                folder_id: "a".to_string(),
                value: "a2".to_string(),
            },
            Command::UpdateFolderPreventDuplicateUrl {
                folder_id: "a".to_string(),
                value: true,
            },
            Command::UpdateFolderScriptsEnabled {
                folder_id: "a".to_string(),
                value: Some(false),
            },
            Command::SetFolderScriptFileOverride {
                folder_id: "a".to_string(),
                filename: "m.js".to_string(),
                value: Some(false),
            },
            Command::SetFolderScriptFileOverride {
                folder_id: "a".to_string(),
                filename: "z.js".to_string(),
                value: Some(true),
            },
            Command::UpdateFolderReferrer {
                folder_id: "a".to_string(),
                referrer: Some(custom_referrer("f")),
            },
            Command::UpdateFolderName {
                folder_id: "b".to_string(),
                value: "b2".to_string(),
            },
            Command::UpdateFolderMaxConcurrent {
                folder_id: "b".to_string(),
                value: Some(1),
            },
        ];
        assert_eq!(settings_commands(&original, &draft), expected);
    }
}
