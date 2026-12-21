use crate::app::config::{Config, DEFAULT_FOLDER_NAME, Folder};
use crate::app::referrer::Referrer;
use crate::app::state::AppState;
use crate::download::{manager::DownloadManager, task::DownloadTask};
use crate::host::update_config_with;
use crate::util::i18n;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

/// Commands that can be invoked from the TUI
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "cmd", rename_all = "camelCase")]
pub enum Command {
    AddDownload {
        urls: Vec<String>,
    },
    StartDownload {
        id: String,
    },
    PauseDownload {
        id: String,
    },
    GetDownloads,
    RemoveDownload {
        id: String,
    },
    ChangeFolder {
        id: String,
        folder_id: String,
    },
    GetConfig,
    UpdateConfig {
        config: serde_json::Value,
    },

    // Application-level settings
    UpdateMaxConcurrent {
        value: u32,
    },
    UpdateMaxConcurrentPerFolder {
        value: Option<u32>,
    },
    UpdateMaxActiveFolders {
        value: Option<u32>,
    },
    UpdateRetryCount {
        value: u32,
    },
    UpdateScriptsEnabled {
        value: bool,
    },
    UpdateSkipDownloadPreview {
        value: bool,
    },
    UpdateLanguage {
        value: String,
    },
    UpdateUserAgent {
        value: String,
    },
    UpdateReferrer {
        referrer: Referrer,
    },
    UpdateDefaultDirectory {
        value: std::path::PathBuf,
    },

    // Folder-level settings
    UpdateFolderName {
        folder_id: String,
        value: String,
    },
    UpdateFolderSavePath {
        folder_id: String,
        value: std::path::PathBuf,
    },
    UpdateFolderMaxConcurrent {
        folder_id: String,
        value: Option<u32>,
    },
    UpdateFolderUserAgent {
        folder_id: String,
        value: Option<String>,
    },
    /// `None` removes the folder's referrer so it inherits the application one.
    UpdateFolderReferrer {
        folder_id: String,
        referrer: Option<Referrer>,
    },
    UpdateFolderAutoDateDirectory {
        folder_id: String,
        value: bool,
    },
    UpdateFolderAutoStartDownloads {
        folder_id: String,
        value: bool,
    },
    UpdateFolderPreventDuplicateUrl {
        folder_id: String,
        value: bool,
    },
    UpdateFolderScriptsEnabled {
        folder_id: String,
        value: Option<bool>,
    },
    CreateFolder,
    DeleteFolder {
        folder_id: String,
    },

    // Script settings
    ToggleScriptFile {
        filename: String,
    },
    ToggleFolderScriptFile {
        folder_id: String,
        filename: String,
    },
    ReloadScripts,
    /// Absolute counterpart of `ToggleScriptFile`, for draft-based editors.
    SetScriptFileEnabled {
        filename: String,
        enabled: bool,
    },
    /// Absolute counterpart of `ToggleFolderScriptFile`. `None` removes the
    /// folder override so the file inherits the application value.
    SetFolderScriptFileOverride {
        folder_id: String,
        filename: String,
        value: Option<bool>,
    },

    // Config management
    ReloadConfig,
}

/// UI-agnostic error returned by [`handle_command`].
///
/// Variants carry machine-readable data rather than pre-translated strings, so
/// the command layer stays free of any presentation dependency. The display
/// layer is responsible for turning a `CommandError` into a localized,
/// user-facing message (`ui::command_i18n::localize_command_error` does this for every front end).
/// The [`std::fmt::Display`] impl provides a plain-English fallback suitable for
/// logging or for consumers without a translation catalog.
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(tag = "kind", rename_all = "camelCase")]
pub enum CommandError {
    /// The supplied download id was not a valid UUID.
    InvalidUuid,
    /// The supplied configuration payload could not be deserialized.
    InvalidConfig,
    /// A scripting operation was requested while scripting is disabled.
    ScriptsDisabled,
    /// A config reload was requested while downloads are still active.
    ReloadActiveDownloads,
    /// A folder name edit resolved to an empty (or whitespace-only) value.
    EmptyFolderName,
    /// A default download directory edit resolved to an empty (or
    /// whitespace-only) value.
    EmptyDefaultDirectory,
    /// A folder name edit collided with another folder's display name.
    DuplicateFolderName {
        name: String,
    },
    /// An attempt to rename the protected default folder.
    DefaultFolderRename,
    /// An attempt to delete the protected default folder.
    DefaultFolderDelete,
    /// A folder was kept because some of its downloads could not be removed
    /// (another operation holds them). The others are already removed and
    /// can be undone.
    FolderBusy {
        count: usize,
    },
    StartDownload {
        error: String,
    },
    PauseDownload {
        error: String,
    },
    RemoveDownload {
        error: String,
    },
    ChangeFolder {
        error: String,
    },
    ValidationFailed {
        error: String,
    },
    SaveConfig {
        error: String,
    },
    FolderNotFound {
        folder: String,
    },
    ReloadScripts {
        error: String,
    },
    ReloadConfig {
        error: String,
    },
    /// Internal serialization failure (developer-facing, not localized).
    Serialization {
        error: String,
    },
}

impl std::fmt::Display for CommandError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            CommandError::InvalidUuid => write!(f, "Invalid download ID"),
            CommandError::InvalidConfig => write!(f, "Invalid configuration"),
            CommandError::ScriptsDisabled => write!(f, "Scripting is disabled"),
            CommandError::ReloadActiveDownloads => {
                write!(f, "Cannot reload configuration while downloads are active")
            }
            CommandError::EmptyFolderName => write!(f, "Folder name cannot be empty"),
            CommandError::EmptyDefaultDirectory => {
                write!(f, "Default download directory cannot be empty")
            }
            CommandError::DuplicateFolderName { name } => {
                write!(f, "A folder named '{name}' already exists")
            }
            CommandError::DefaultFolderRename => {
                write!(f, "Cannot rename the default folder")
            }
            CommandError::DefaultFolderDelete => {
                write!(f, "Cannot delete the default folder")
            }
            CommandError::FolderBusy { count } => write!(
                f,
                "The folder was kept because {count} download(s) are busy; try again"
            ),
            CommandError::StartDownload { error } => write!(f, "Failed to start download: {error}"),
            CommandError::PauseDownload { error } => write!(f, "Failed to pause download: {error}"),
            CommandError::RemoveDownload { error } => {
                write!(f, "Failed to remove download: {error}")
            }
            CommandError::ChangeFolder { error } => write!(f, "Failed to change folder: {error}"),
            CommandError::ValidationFailed { error } => write!(f, "Validation failed: {error}"),
            CommandError::SaveConfig { error } => {
                write!(f, "Failed to save configuration: {error}")
            }
            CommandError::FolderNotFound { folder } => write!(f, "Folder not found: {folder}"),
            CommandError::ReloadScripts { error } => {
                write!(f, "Failed to reload scripts: {error}")
            }
            CommandError::ReloadConfig { error } => {
                write!(f, "Failed to reload configuration: {error}")
            }
            CommandError::Serialization { error } => write!(f, "{error}"),
        }
    }
}

impl std::error::Error for CommandError {}

/// Response to a command
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(untagged)]
pub enum CommandResponse {
    Success { data: serde_json::Value },
    Error(CommandError),
}

impl CommandResponse {
    /// Convenience constructor for the common `{"status": "ok"}` success.
    fn ok() -> Self {
        CommandResponse::Success {
            data: serde_json::json!({"status": "ok"}),
        }
    }
}

/// Applies `edit` to a clone of the shared config, validates and saves the
/// clone, and only swaps it into the shared state once both succeed. A
/// validation or save failure (including an error the closure itself raises,
/// e.g. an unknown folder) returns before the swap, so a rejected edit never
/// leaves memory and disk diverged. This is the same sequence the control
/// pipe's `config_set` uses, so a save after a failed load is refused here too.
async fn commit_config_edit(
    state: &AppState,
    manager: &DownloadManager,
    edit: impl FnOnce(&mut Config) -> Result<(), CommandError>,
) -> Result<(), CommandError> {
    update_config_with(
        state,
        manager,
        edit,
        |error| CommandError::ValidationFailed { error },
        |error| CommandError::SaveConfig { error },
    )
    .await
}

pub async fn handle_command(
    command: Command,
    state: AppState,
    download_manager: DownloadManager,
) -> CommandResponse {
    match command {
        Command::AddDownload { urls } => {
            let config = state.config.read().await;
            for url in urls {
                let task = DownloadTask::new(url, config.download.default_directory.clone());
                download_manager.add_download(task).await;
            }
            CommandResponse::ok()
        }
        Command::StartDownload { id } => {
            if let Ok(uuid) = uuid::Uuid::parse_str(&id) {
                match download_manager
                    .start_download(uuid, state.script_sender.clone(), state.config.clone())
                    .await
                {
                    Ok(_) => CommandResponse::ok(),
                    Err(e) => CommandResponse::Error(CommandError::StartDownload {
                        error: e.to_string(),
                    }),
                }
            } else {
                CommandResponse::Error(CommandError::InvalidUuid)
            }
        }
        Command::PauseDownload { id } => {
            if let Ok(uuid) = uuid::Uuid::parse_str(&id) {
                match download_manager.pause_download(uuid).await {
                    Ok(_) => CommandResponse::ok(),
                    Err(e) => CommandResponse::Error(CommandError::PauseDownload {
                        error: e.to_string(),
                    }),
                }
            } else {
                CommandResponse::Error(CommandError::InvalidUuid)
            }
        }
        Command::GetDownloads => {
            let downloads = download_manager.get_all_downloads().await;
            match serde_json::to_value(&downloads) {
                Ok(data) => CommandResponse::Success { data },
                Err(e) => CommandResponse::Error(CommandError::Serialization {
                    error: format!("Failed to serialize downloads: {}", e),
                }),
            }
        }
        Command::RemoveDownload { id } => {
            if let Ok(uuid) = uuid::Uuid::parse_str(&id) {
                match download_manager.remove_download(uuid).await {
                    Ok(_) => CommandResponse::ok(),
                    Err(e) => CommandResponse::Error(CommandError::RemoveDownload {
                        error: e.to_string(),
                    }),
                }
            } else {
                CommandResponse::Error(CommandError::InvalidUuid)
            }
        }
        Command::ChangeFolder { id, folder_id } => {
            if let Ok(uuid) = uuid::Uuid::parse_str(&id) {
                match download_manager
                    .change_folder(uuid, folder_id, Some(&state.config))
                    .await
                {
                    Ok(_) => CommandResponse::ok(),
                    Err(e) => CommandResponse::Error(CommandError::ChangeFolder {
                        error: e.to_string(),
                    }),
                }
            } else {
                CommandResponse::Error(CommandError::InvalidUuid)
            }
        }
        Command::GetConfig => {
            let config = state.config.read().await;
            match serde_json::to_value(&*config) {
                Ok(data) => CommandResponse::Success { data },
                Err(e) => CommandResponse::Error(CommandError::Serialization {
                    error: format!("Failed to serialize config: {}", e),
                }),
            }
        }
        Command::UpdateConfig { config } => {
            let new_config: Config = match serde_json::from_value(config) {
                Ok(c) => c,
                Err(_) => return CommandResponse::Error(CommandError::InvalidConfig),
            };
            match commit_config_edit(&state, &download_manager, |cfg| {
                // Find the previous default folder's id (if any) before it is
                // overwritten, so a replacement that renames or drops it away
                // (leaving no folder named `DEFAULT_FOLDER_NAME`, or leaving that
                // id under a different name) can be refused. Without this, a
                // full-config replace would bypass the same guard `UpdateFolderName`
                // enforces, and the next `Config::load` would silently recreate a
                // second default folder.
                let previous_default_id = cfg
                    .folders
                    .iter()
                    .find(|(_, f)| f.name == DEFAULT_FOLDER_NAME)
                    .map(|(id, _)| id.clone());

                let still_has_default = new_config
                    .folders
                    .values()
                    .any(|f| f.name == DEFAULT_FOLDER_NAME);
                // Also refused if the previous default id was dropped entirely
                // (not just renamed in place): an absent id no longer has that
                // name either, and a replacement could otherwise drop the old
                // default id while adding an unrelated one named "default".
                let previous_id_lost = previous_default_id.as_ref().is_some_and(|id| {
                    !new_config
                        .folders
                        .get(id)
                        .is_some_and(|f| f.name == DEFAULT_FOLDER_NAME)
                });

                if !still_has_default || previous_id_lost {
                    return Err(CommandError::DefaultFolderRename);
                }

                *cfg = new_config;
                Ok(())
            })
            .await
            {
                Ok(()) => CommandResponse::ok(),
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateMaxConcurrent { value } => {
            match commit_config_edit(&state, &download_manager, |config| {
                config.download.max_concurrent = value;
                Ok(())
            })
            .await
            {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateMaxConcurrentPerFolder { value } => {
            match commit_config_edit(&state, &download_manager, |config| {
                config.download.max_concurrent_per_folder = value;
                Ok(())
            })
            .await
            {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateMaxActiveFolders { value } => {
            match commit_config_edit(&state, &download_manager, |config| {
                config.download.parallel_folder_count = value;
                Ok(())
            })
            .await
            {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateRetryCount { value } => {
            match commit_config_edit(&state, &download_manager, |config| {
                config.download.retry_count = value;
                Ok(())
            })
            .await
            {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateScriptsEnabled { value } => {
            match commit_config_edit(&state, &download_manager, |config| {
                config.scripts.enabled = value;
                Ok(())
            })
            .await
            {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }
        Command::UpdateSkipDownloadPreview { value } => {
            match commit_config_edit(&state, &download_manager, |config| {
                config.general.skip_download_preview = value;
                Ok(())
            })
            .await
            {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }
        Command::UpdateLanguage { value } => {
            match commit_config_edit(&state, &download_manager, |config| {
                config.general.language = value.clone();
                Ok(())
            })
            .await
            {
                Ok(()) => {
                    i18n::init(&value, Some(&state.config_dir.locales_dir()));
                    CommandResponse::Success {
                        data: serde_json::json!({"status": "ok", "value": value}),
                    }
                }
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateUserAgent { value } => {
            match commit_config_edit(&state, &download_manager, |config| {
                config.download.user_agent = value.clone();
                Ok(())
            })
            .await
            {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateReferrer { referrer } => {
            match commit_config_edit(&state, &download_manager, |config| {
                config.download.referrer = referrer;
                Ok(())
            })
            .await
            {
                Ok(()) => CommandResponse::ok(),
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateDefaultDirectory { value } => {
            if value.to_string_lossy().trim().is_empty() {
                return CommandResponse::Error(CommandError::EmptyDefaultDirectory);
            }

            match commit_config_edit(&state, &download_manager, |config| {
                config.download.default_directory = value.clone();
                Ok(())
            })
            .await
            {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateFolderName { folder_id, value } => {
            let new_name = value.trim().to_string();
            if new_name.is_empty() {
                return CommandResponse::Error(CommandError::EmptyFolderName);
            }

            let result = commit_config_edit(&state, &download_manager, |config| {
                // The default folder's name is what config load uses to find it
                // (`Config::is_default_folder`); renaming it away would make load
                // recreate a second folder named "default" on the next start. Setting
                // it to its current name (no-op) is fine and must not error, since
                // e.g. re-submitting an unchanged field should not be a rejection.
                if config.is_default_folder(&folder_id) && new_name != DEFAULT_FOLDER_NAME {
                    return Err(CommandError::DefaultFolderRename);
                }

                if config
                    .folders
                    .iter()
                    .any(|(id, f)| id.as_str() != folder_id.as_str() && f.name == new_name)
                {
                    return Err(CommandError::DuplicateFolderName {
                        name: new_name.clone(),
                    });
                }

                let folder = config.folders.entry(folder_id.clone()).or_default();
                folder.name = new_name.clone();
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": folder_id, "value": new_name}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateFolderSavePath { folder_id, value } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                let folder = config.folders.entry(folder_id.clone()).or_default();
                folder.save_path = value.clone();
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": folder_id}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateFolderMaxConcurrent { folder_id, value } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                let folder = config.folders.entry(folder_id.clone()).or_default();
                folder.max_concurrent = value;
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": folder_id, "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateFolderUserAgent { folder_id, value } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                let folder = config.folders.entry(folder_id.clone()).or_default();
                folder.user_agent = value.clone();
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": folder_id}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateFolderReferrer {
            folder_id,
            referrer,
        } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                let folder = config.folders.entry(folder_id.clone()).or_default();
                folder.referrer = referrer.clone();
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": folder_id}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateFolderAutoDateDirectory { folder_id, value } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                let folder = config.folders.entry(folder_id.clone()).or_default();
                folder.auto_date_directory = value;
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": folder_id, "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateFolderAutoStartDownloads { folder_id, value } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                let folder = config.folders.entry(folder_id.clone()).or_default();
                folder.auto_start_downloads = value;
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": folder_id, "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateFolderPreventDuplicateUrl { folder_id, value } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                let folder = config.folders.entry(folder_id.clone()).or_default();
                folder.prevent_duplicate_url = value;
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": folder_id, "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::UpdateFolderScriptsEnabled { folder_id, value } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                let folder = config.folders.entry(folder_id.clone()).or_default();
                folder.scripts_enabled = value;
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": folder_id, "value": value}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::CreateFolder => {
            let new_folder_id = Config::generate_folder_id();
            let result = commit_config_edit(&state, &download_manager, |config| {
                let mut counter = 1;
                let mut display_name = format!("folder_{}", counter);
                while config.folders.values().any(|f| f.name == display_name) {
                    counter += 1;
                    display_name = format!("folder_{}", counter);
                }

                let new_folder = Folder {
                    name: display_name,
                    save_path: config.download.default_directory.clone(),
                    ..Folder::default()
                };

                config.folders.insert(new_folder_id.clone(), new_folder);
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": new_folder_id}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::DeleteFolder { folder_id } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                if config.is_default_folder(&folder_id) {
                    return Err(CommandError::DefaultFolderDelete);
                }
                if !config.folders.contains_key(&folder_id) {
                    return Err(CommandError::FolderNotFound {
                        folder: folder_id.clone(),
                    });
                }
                config.folders.remove(&folder_id);
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({"status": "ok", "folder_id": folder_id}),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::ToggleScriptFile { filename } => {
            // Toggle the enabled status (default is true if not in map)
            let mut new_status = true;
            let result = commit_config_edit(&state, &download_manager, |config| {
                let current_status = config.scripts.files.get(&filename).copied().unwrap_or(true);
                new_status = !current_status;
                config.scripts.files.insert(filename.clone(), new_status);
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({
                        "status": "ok",
                        "filename": filename,
                        "enabled": new_status
                    }),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::ToggleFolderScriptFile {
            folder_id,
            filename,
        } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                // Get application-level status first (before the mutable borrow)
                let app_status = config.scripts.files.get(&filename).copied().unwrap_or(true);

                let folder = config.folders.get_mut(&folder_id).ok_or_else(|| {
                    CommandError::FolderNotFound {
                        folder: folder_id.clone(),
                    }
                })?;

                // Get or create the script_files map for this folder
                let script_files = folder.script_files.get_or_insert_with(BTreeMap::new);

                // Get current effective status (inherit from Application if not overridden)
                let current_status = script_files.get(&filename).copied().unwrap_or(app_status);

                // Toggle: enabled -> disabled, disabled -> remove override (inherit)
                if script_files.contains_key(&filename) {
                    // Already overridden - remove the override to inherit from Application
                    script_files.remove(&filename);
                } else {
                    // Not overridden - set opposite of current inherited value
                    script_files.insert(filename.clone(), !current_status);
                }

                // If script_files becomes empty, set to None to inherit all
                if script_files.is_empty() {
                    folder.script_files = None;
                }

                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({
                        "status": "ok",
                        "folder_id": folder_id,
                        "filename": filename,
                    }),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::SetScriptFileEnabled { filename, enabled } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                config.scripts.files.insert(filename.clone(), enabled);
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({
                        "status": "ok",
                        "filename": filename,
                        "enabled": enabled
                    }),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::SetFolderScriptFileOverride {
            folder_id,
            filename,
            value,
        } => {
            let result = commit_config_edit(&state, &download_manager, |config| {
                let folder = config.folders.get_mut(&folder_id).ok_or_else(|| {
                    CommandError::FolderNotFound {
                        folder: folder_id.clone(),
                    }
                })?;

                match value {
                    Some(enabled) => {
                        folder
                            .script_files
                            .get_or_insert_with(BTreeMap::new)
                            .insert(filename.clone(), enabled);
                    }
                    None => {
                        if let Some(script_files) = folder.script_files.as_mut() {
                            script_files.remove(&filename);
                            // An empty map means "inherit everything", the same
                            // state as no map.
                            if script_files.is_empty() {
                                folder.script_files = None;
                            }
                        }
                    }
                }
                Ok(())
            })
            .await;

            match result {
                Ok(()) => CommandResponse::Success {
                    data: serde_json::json!({
                        "status": "ok",
                        "folder_id": folder_id,
                        "filename": filename,
                        "value": value
                    }),
                },
                Err(e) => CommandResponse::Error(e),
            }
        }

        Command::ReloadScripts => {
            if state.script_sender.is_none() {
                return CommandResponse::Error(CommandError::ScriptsDisabled);
            }
            match state.reload_scripts().await {
                Ok(()) => CommandResponse::ok(),
                Err(e) => CommandResponse::Error(CommandError::ReloadScripts {
                    error: format!("{e:#}"),
                }),
            }
        }

        Command::ReloadConfig => {
            // Check if any downloads are active
            let has_active = download_manager.has_active_downloads().await;
            if has_active {
                return CommandResponse::Error(CommandError::ReloadActiveDownloads);
            }

            // Reads a config that is already on disk rather than deriving one
            // from an edit, so there is nothing to validate or save here;
            // `commit_config_edit` does not apply. `Config::load` reports a
            // broken file through `load_error` and returns defaults, which must
            // never replace the running configuration.
            let new_config = Config::load(&state.config_dir);
            if let Some(error) = new_config.load_error() {
                return CommandResponse::Error(CommandError::ReloadConfig {
                    error: error.to_string(),
                });
            }
            i18n::init(
                &new_config.general.language,
                Some(&state.config_dir.locales_dir()),
            );
            let mut config = state.config.write().await;
            *config = new_config;
            download_manager.apply_limits(&config);
            state.changed.notify_one();
            CommandResponse::ok()
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::referrer::ReferrerPolicy;
    use crate::download::manager::test_support::{TestEnv, test_manager};
    use futures_util::FutureExt;
    use std::path::PathBuf;

    /// A temporary config directory, the state around `config`, and a manager.
    fn fixture(config: Config) -> (TestEnv, AppState, DownloadManager) {
        let env = TestEnv::new();
        let state = env.app_state(config);
        let manager = test_manager(&env);
        (env, state, manager)
    }

    fn folder_named(name: &str) -> Folder {
        Folder {
            name: name.to_string(),
            ..Folder::default()
        }
    }

    /// Sends `command` and returns the error, failing the test on success.
    async fn error_of(
        command: Command,
        state: &AppState,
        manager: &DownloadManager,
    ) -> CommandError {
        match handle_command(command, state.clone(), manager.clone()).await {
            CommandResponse::Error(e) => e,
            other => panic!("expected an error, got {other:?}"),
        }
    }

    /// Sends `command` and fails the test unless it succeeds.
    async fn succeed(command: Command, state: &AppState, manager: &DownloadManager) {
        let response = handle_command(command, state.clone(), manager.clone()).await;
        assert!(
            matches!(response, CommandResponse::Success { .. }),
            "got {response:?}"
        );
    }

    #[tokio::test]
    async fn update_max_concurrent_validates_then_applies_live() {
        let mut config = Config::default();
        // 5 * 2 = 10, exactly at the initial limit, so this setup is valid
        // before the update under test.
        config.download.max_concurrent = 10;
        config.download.max_concurrent_per_folder = Some(5);
        config.download.parallel_folder_count = Some(2);
        let (_env, state, manager) = fixture(config);

        let rejected = error_of(Command::UpdateMaxConcurrent { value: 3 }, &state, &manager).await;
        assert!(matches!(rejected, CommandError::ValidationFailed { .. }));
        assert_eq!(state.config.read().await.download.max_concurrent, 10);

        succeed(Command::UpdateMaxConcurrent { value: 20 }, &state, &manager).await;
        assert_eq!(state.config.read().await.download.max_concurrent, 20);
        assert_eq!(manager.limits().total, 20);
    }

    #[tokio::test]
    async fn update_folder_max_concurrent_rejected_keeps_old_value() {
        let mut config = Config::default();
        config.download.max_concurrent = 3;
        config.folders.insert(
            "folder-1".to_string(),
            Folder {
                max_concurrent: Some(2),
                ..Folder::default()
            },
        );
        let (_env, state, manager) = fixture(config);

        let rejected = error_of(
            Command::UpdateFolderMaxConcurrent {
                folder_id: "folder-1".to_string(),
                value: Some(5),
            },
            &state,
            &manager,
        )
        .await;

        assert!(matches!(rejected, CommandError::ValidationFailed { .. }));
        let config = state.config.read().await;
        assert_eq!(config.folders["folder-1"].max_concurrent, Some(2));
    }

    #[tokio::test]
    async fn script_file_commands_persist_and_clear_overrides() {
        let mut config = Config::default();
        config
            .folders
            .insert("folder-1".to_string(), folder_named("Downloads"));
        let (env, state, manager) = fixture(config);
        let set_app = |enabled| Command::SetScriptFileEnabled {
            filename: "a.js".to_string(),
            enabled,
        };
        let set_folder = |folder: &str, value| Command::SetFolderScriptFileOverride {
            folder_id: folder.to_string(),
            filename: "a.js".to_string(),
            value,
        };

        succeed(set_app(false), &state, &manager).await;
        // Set absolutely, not toggled: repeating the command keeps the value.
        succeed(set_app(false), &state, &manager).await;
        assert_eq!(
            state.config.read().await.scripts.files.get("a.js"),
            Some(&false)
        );
        succeed(set_app(true), &state, &manager).await;
        // The value reached disk, not just memory.
        let on_disk = Config::load(&env.dir);
        assert_eq!(on_disk.load_error(), None);
        assert_eq!(on_disk.scripts.files.get("a.js"), Some(&true));

        succeed(set_folder("folder-1", Some(false)), &state, &manager).await;
        let overridden = state.config.read().await.folders["folder-1"]
            .script_files
            .clone();
        assert_eq!(
            overridden,
            Some(BTreeMap::from([("a.js".to_string(), false)]))
        );
        succeed(set_folder("folder-1", None), &state, &manager).await;
        assert!(
            state.config.read().await.folders["folder-1"]
                .script_files
                .is_none()
        );

        let missing = error_of(set_folder("nope", None), &state, &manager).await;
        assert!(matches!(missing, CommandError::FolderNotFound { .. }));
    }

    #[tokio::test]
    async fn folder_name_edits_are_validated() {
        let mut config = Config::default();
        config
            .folders
            .insert("folder-1".to_string(), folder_named("default"));
        config
            .folders
            .insert("folder-2".to_string(), folder_named("Movies"));
        let (_env, state, manager) = fixture(config);
        let rename = |folder: &str, value: &str| Command::UpdateFolderName {
            folder_id: folder.to_string(),
            value: value.to_string(),
        };

        let empty = error_of(rename("folder-2", "   "), &state, &manager).await;
        assert!(matches!(empty, CommandError::EmptyFolderName));
        let away_from_default = error_of(rename("folder-1", "Renamed"), &state, &manager).await;
        assert!(matches!(
            away_from_default,
            CommandError::DefaultFolderRename
        ));
        // Taking the reserved name is a duplicate, not a second default.
        let to_default = error_of(rename("folder-2", "default"), &state, &manager).await;
        assert!(matches!(
            to_default,
            CommandError::DuplicateFolderName { .. }
        ));

        let config = state.config.read().await;
        assert_eq!(config.folders["folder-1"].name, "default");
        assert_eq!(config.folders["folder-2"].name, "Movies");
    }

    #[tokio::test]
    async fn folder_and_app_edits_persist_to_disk() {
        let folder_id = Config::generate_folder_id();
        let mut config = Config::default();
        config.folders.insert(folder_id.clone(), Folder::default());
        let (env, state, manager) = fixture(config);
        let id = folder_id.clone();

        let empty = error_of(
            Command::UpdateDefaultDirectory {
                value: PathBuf::new(),
            },
            &state,
            &manager,
        )
        .await;
        assert!(matches!(empty, CommandError::EmptyDefaultDirectory));

        let custom = Referrer {
            policy: ReferrerPolicy::Custom,
            custom: "https://example.com/start".to_string(),
        };
        let commands = [
            Command::UpdateDefaultDirectory {
                value: PathBuf::from("custom_default_downloads"),
            },
            Command::UpdateReferrer {
                referrer: custom.clone(),
            },
            Command::UpdateFolderName {
                folder_id: id.clone(),
                value: "Renamed".to_string(),
            },
            Command::UpdateFolderSavePath {
                folder_id: id.clone(),
                value: PathBuf::from("custom_downloads"),
            },
            Command::UpdateFolderAutoDateDirectory {
                folder_id: id.clone(),
                value: true,
            },
            Command::UpdateFolderReferrer {
                folder_id: id.clone(),
                referrer: Some(custom.clone()),
            },
        ];
        for command in commands {
            succeed(command, &state, &manager).await;
        }

        // Reload from disk, as a fresh process would after a quit; the folder
        // key stays the same across a rename.
        let on_disk = Config::load(&env.dir);
        assert_eq!(on_disk.load_error(), None);
        assert_eq!(
            on_disk.download.default_directory,
            PathBuf::from("custom_default_downloads")
        );
        assert_eq!(on_disk.download.referrer, custom);
        let folder = &on_disk.folders[&folder_id];
        assert_eq!(folder.name, "Renamed");
        assert_eq!(folder.save_path, PathBuf::from("custom_downloads"));
        assert!(folder.auto_date_directory);
        assert_eq!(folder.referrer, Some(custom));

        succeed(
            Command::UpdateFolderReferrer {
                folder_id: id,
                referrer: None,
            },
            &state,
            &manager,
        )
        .await;
        assert_eq!(Config::load(&env.dir).folders[&folder_id].referrer, None);
    }

    #[tokio::test]
    async fn create_and_delete_folder_persist_to_disk() {
        let (env, state, manager) = fixture(Config::default());

        let created = handle_command(Command::CreateFolder, state.clone(), manager.clone()).await;
        let folder_id = match created {
            CommandResponse::Success { data } => data["folder_id"]
                .as_str()
                .expect("response carries the new folder_id")
                .to_string(),
            other => panic!("expected Success, got {other:?}"),
        };
        assert!(Config::load(&env.dir).folders.contains_key(&folder_id));

        succeed(
            Command::DeleteFolder {
                folder_id: folder_id.clone(),
            },
            &state,
            &manager,
        )
        .await;
        assert!(!Config::load(&env.dir).folders.contains_key(&folder_id));
    }

    #[tokio::test]
    async fn delete_folder_rejects_default_and_missing_folders() {
        let mut config = Config::default();
        config
            .folders
            .insert("folder-1".to_string(), folder_named("default"));
        let (_env, state, manager) = fixture(config);
        let delete = |folder: &str| Command::DeleteFolder {
            folder_id: folder.to_string(),
        };

        let default = error_of(delete("folder-1"), &state, &manager).await;
        assert!(matches!(default, CommandError::DefaultFolderDelete));
        let missing = error_of(delete("does-not-exist"), &state, &manager).await;
        assert!(matches!(missing, CommandError::FolderNotFound { .. }));
        assert!(state.config.read().await.folders.contains_key("folder-1"));
    }

    #[tokio::test]
    async fn update_config_refuses_losing_the_default_folder() {
        let mut config = Config::default();
        config
            .folders
            .insert("folder-1".to_string(), folder_named("default"));
        let (env, state, manager) = fixture(config.clone());
        let replace = |replacement: &Config| Command::UpdateConfig {
            config: serde_json::to_value(replacement).unwrap(),
        };

        // The only folder is renamed away from "default", which would make the
        // next `Config::load` create a second one.
        let mut renamed = config.clone();
        renamed.folders.get_mut("folder-1").unwrap().name = "Renamed".to_string();
        let error = error_of(replace(&renamed), &state, &manager).await;
        assert!(matches!(error, CommandError::DefaultFolderRename));

        // The old default id is dropped and an unrelated folder takes the name:
        // `still_has_default` alone would pass this.
        let mut swapped = config.clone();
        swapped.folders.remove("folder-1");
        swapped
            .folders
            .insert("folder-2".to_string(), folder_named("default"));
        let error = error_of(replace(&swapped), &state, &manager).await;
        assert!(matches!(error, CommandError::DefaultFolderRename));
        {
            let current = state.config.read().await;
            assert!(current.folders.contains_key("folder-1"));
            assert!(!current.folders.contains_key("folder-2"));
        }

        // A replacement that keeps the default folder is applied and saved.
        let mut accepted = config.clone();
        accepted.download.max_concurrent += 1;
        succeed(replace(&accepted), &state, &manager).await;
        assert_eq!(state.config.read().await.download.max_concurrent, 4);
        assert_eq!(Config::load(&env.dir).download.max_concurrent, 4);
    }

    /// Restores the process-wide translator when dropped, so a failing
    /// assertion cannot leave Japanese selected for other tests.
    struct RestoreEnglish;

    impl Drop for RestoreEnglish {
        fn drop(&mut self) {
            i18n::init("en", None);
        }
    }

    // Changing the language and reloading set the process-wide translator;
    // tests reading it must be serialized under the same key.
    #[tokio::test]
    #[serial_test::serial(i18n)]
    async fn update_language_switches_the_messages_at_once() {
        let _restore = RestoreEnglish;
        i18n::init("en", None);
        let (_env, state, manager) = fixture(Config::default());

        let response = handle_command(
            Command::UpdateLanguage {
                value: "ja".to_string(),
            },
            state.clone(),
            manager,
        )
        .await;

        assert!(matches!(response, CommandResponse::Success { .. }));
        assert_eq!(state.config.read().await.general.language, "ja");
        assert_eq!(i18n::current().lang(), "ja");
    }

    #[tokio::test]
    #[serial_test::serial(i18n)]
    async fn reload_config_applies_the_file_and_keeps_state_on_errors() {
        let _restore = RestoreEnglish;
        let (env, state, manager) = fixture(Config::default());
        std::fs::write(
            env.dir.config_file(),
            "[general]\nlanguage = \"ja\"\n[download]\nmax_concurrent = 5\n",
        )
        .unwrap();

        // A held claim counts as an active download.
        let claim = manager.hold_claim_for_test(uuid::Uuid::new_v4());
        let busy = error_of(Command::ReloadConfig, &state, &manager).await;
        assert!(matches!(busy, CommandError::ReloadActiveDownloads));
        assert_eq!(state.config.read().await.download.max_concurrent, 3);
        assert!(state.changed.notified().now_or_never().is_none());
        drop(claim);

        succeed(Command::ReloadConfig, &state, &manager).await;
        assert!(state.changed.notified().now_or_never().is_some());
        assert_eq!(state.config.read().await.download.max_concurrent, 5);
        assert_eq!(manager.limits().total, 5);
        assert_eq!(state.config.read().await.general.language, "ja");
        assert_eq!(i18n::current().lang(), "ja");

        // A broken file is reported and the running configuration is kept.
        std::fs::write(env.dir.config_file(), "this is = not [ toml\n").unwrap();
        let broken = error_of(Command::ReloadConfig, &state, &manager).await;
        assert!(
            matches!(&broken, CommandError::ReloadConfig { error } if error.contains("config.toml")),
            "got {broken:?}"
        );
        assert_eq!(state.config.read().await.download.max_concurrent, 5);
        assert!(state.changed.notified().now_or_never().is_none());

        // No executor is running, so there is nothing to reload.
        let scripts = error_of(Command::ReloadScripts, &state, &manager).await;
        assert!(matches!(scripts, CommandError::ScriptsDisabled));
    }
}
