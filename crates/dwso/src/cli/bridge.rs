//! `dwso bridge install | uninstall | status`: manages the Chrome Native
//! Messaging host registration that lets the browser extension talk to dwso
//! through `dwso-bridge.exe`.
//!
//! What gets installed:
//!   1. `%LOCALAPPDATA%\dwso\com.dwso.bridge.json`, the host manifest.
//!   2. A registry value at
//!      `HKCU\Software\Google\Chrome\NativeMessagingHosts\com.dwso.bridge`
//!      whose default value is the absolute path to that JSON file.
//!
//! Only Chrome is registered; other Chromium-based browsers read the same
//! manifest format from their own registry keys.

use super::{BridgeAction, Commands, error};

/// Runs a `bridge` command and returns its exit code. Any other command comes
/// back unchanged. It needs neither the config nor the queue, so `main` calls
/// it before they are loaded.
pub fn handle(command: Commands) -> Result<i32, Commands> {
    let Commands::Bridge { action } = command else {
        return Err(command);
    };
    Ok(run(action))
}

#[cfg(not(windows))]
fn run(_action: BridgeAction) -> i32 {
    eprintln!("Error: dwso bridge is only supported on Windows");
    error::ERROR
}

#[cfg(windows)]
fn run(action: BridgeAction) -> i32 {
    let result = imp::Target::system().and_then(|target| match action {
        BridgeAction::Install {
            extension_ids,
            bridge_path,
        } => {
            let bridge = match bridge_path {
                Some(path) => path,
                None => std::env::current_exe()
                    .map_err(|e| error::CliError::from(anyhow::anyhow!("locate dwso.exe: {e}")))?
                    .with_file_name(imp::BRIDGE_EXE),
            };
            imp::install(&target, &extension_ids, &bridge)
        }
        BridgeAction::Uninstall => imp::uninstall(&target),
        BridgeAction::Status => Ok(imp::status(&target)),
    });
    match result {
        Ok(text) => {
            print!("{text}");
            error::SUCCESS
        }
        Err(e) => {
            eprintln!("Error: {}", e.message);
            e.code
        }
    }
}

#[cfg(windows)]
mod imp {
    use std::fmt::Write as _;
    use std::path::{Path, PathBuf};

    use anyhow::{Context, anyhow};
    use serde::Serialize;
    use winreg::RegKey;
    use winreg::enums::{HKEY_CURRENT_USER, KEY_WRITE};

    use crate::cli::error::{self, CliError};

    pub const BRIDGE_EXE: &str = "dwso-bridge.exe";
    const HOST_NAME: &str = "com.dwso.bridge";
    const MANIFEST_FILE: &str = "com.dwso.bridge.json";
    /// The key below HKCU that Chrome reads to find the host manifest.
    const REGISTRY_KEY: &str = r"Software\Google\Chrome\NativeMessagingHosts\com.dwso.bridge";

    /// Where the host manifest and its registry entry live. Tests build their
    /// own, so they never touch the real registration.
    pub struct Target {
        /// Key path below HKCU whose default value is the manifest path.
        pub registry_key: String,
        /// Directory that holds the manifest file.
        pub manifest_dir: PathBuf,
    }

    impl Target {
        /// `%LOCALAPPDATA%\dwso` and the key Chrome reads. A test binary never
        /// gets this: it would change the user's browser registration.
        pub fn system() -> Result<Self, CliError> {
            if cfg!(test) {
                return Err(anyhow!("refusing to use the real registration in a test").into());
            }
            let base = dirs::data_local_dir().context("could not resolve %LOCALAPPDATA%")?;
            Ok(Self {
                registry_key: REGISTRY_KEY.to_string(),
                manifest_dir: base.join("dwso"),
            })
        }

        fn manifest_path(&self) -> PathBuf {
            self.manifest_dir.join(MANIFEST_FILE)
        }
    }

    #[derive(Serialize)]
    struct HostManifest<'a> {
        name: &'a str,
        description: &'a str,
        path: String,
        #[serde(rename = "type")]
        kind: &'a str,
        allowed_origins: &'a [String],
    }

    /// Writes the manifest and the registry value; returns the text to print.
    pub fn install(
        target: &Target,
        extension_ids: &[String],
        bridge: &Path,
    ) -> Result<String, CliError> {
        // Without an ID the host would accept messages from any extension,
        // which defeats the point of Native Messaging over a localhost
        // endpoint. A blank ID is as bad as a missing one.
        let origins: Vec<String> = extension_ids
            .iter()
            .map(|id| id.trim())
            .filter(|id| !id.is_empty())
            .map(|id| format!("chrome-extension://{id}/"))
            .collect();
        if origins.is_empty() || origins.len() != extension_ids.len() {
            return Err(CliError::invalid_input(
                "At least one --extension-id is required, and none may be blank.\n\
                 Load the unpacked extension first, copy the ID from chrome://extensions, then re-run.",
            ));
        }

        // Chrome needs an absolute path in the manifest.
        let bridge = std::path::absolute(bridge)
            .with_context(|| format!("make {} absolute", bridge.display()))?;
        if !bridge.exists() {
            return Err(CliError::new(
                error::ERROR,
                format!(
                    "{BRIDGE_EXE} not found at {}\nBuild it first: cargo build --release -p dwso-bridge",
                    bridge.display()
                ),
            ));
        }

        let manifest = HostManifest {
            name: HOST_NAME,
            description: "dwso URL bridge",
            path: bridge.to_string_lossy().into_owned(),
            kind: "stdio",
            allowed_origins: &origins,
        };
        std::fs::create_dir_all(&target.manifest_dir)
            .with_context(|| format!("create {}", target.manifest_dir.display()))?;
        let manifest_path = target.manifest_path();
        std::fs::write(
            &manifest_path,
            serde_json::to_string_pretty(&manifest).context("serialize host manifest")?,
        )
        .with_context(|| format!("write {}", manifest_path.display()))?;

        let (key, _) = RegKey::predef(HKEY_CURRENT_USER)
            .create_subkey_with_flags(&target.registry_key, KEY_WRITE)
            .with_context(|| format!("create registry key HKCU\\{}", target.registry_key))?;
        // As an OsStr so a path that is not valid Unicode is stored exactly.
        key.set_value("", &manifest_path.as_os_str())
            .context("set registry default value")?;

        let mut out = String::from("Installed Chrome Native Messaging host:\n");
        let _ = writeln!(out, "  manifest:  {}", manifest_path.display());
        let _ = writeln!(out, "  bridge:    {}", bridge.display());
        let _ = writeln!(out, "  registry:  HKCU\\{}", target.registry_key);
        for origin in &origins {
            let _ = writeln!(out, "  origin:    {origin}");
        }
        Ok(out)
    }

    /// Removes the registry key and the manifest; a part that is already gone
    /// is reported, not an error.
    pub fn uninstall(target: &Target) -> Result<String, CliError> {
        let mut out = String::new();
        match RegKey::predef(HKEY_CURRENT_USER).delete_subkey_all(&target.registry_key) {
            Ok(()) => {
                let _ = writeln!(out, "Deleted registry key HKCU\\{}", target.registry_key);
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                let _ = writeln!(
                    out,
                    "Registry key already absent: HKCU\\{}",
                    target.registry_key
                );
            }
            Err(e) => return Err(anyhow!("failed to delete registry key: {e}").into()),
        }

        let manifest_path = target.manifest_path();
        match std::fs::remove_file(&manifest_path) {
            Ok(()) => {
                let _ = writeln!(out, "Deleted manifest {}", manifest_path.display());
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                let _ = writeln!(out, "Manifest already absent: {}", manifest_path.display());
            }
            Err(e) => {
                return Err(anyhow!("failed to delete {}: {e}", manifest_path.display()).into());
            }
        }
        Ok(out)
    }

    /// Describes the manifest and the registry value.
    pub fn status(target: &Target) -> String {
        let mut out = String::new();
        let manifest_path = target.manifest_path();
        let _ = writeln!(out, "Manifest path: {}", manifest_path.display());
        match std::fs::read_to_string(&manifest_path) {
            Ok(contents) => {
                let _ = writeln!(out, "Manifest contents:\n{contents}");
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                out.push_str("  (not installed)\n");
            }
            Err(e) => {
                let _ = writeln!(out, "  (failed to read: {e})");
            }
        }

        match RegKey::predef(HKEY_CURRENT_USER).open_subkey(&target.registry_key) {
            Ok(key) => match key.get_value::<String, _>("") {
                Ok(value) => {
                    let _ = writeln!(out, "Registry HKCU\\{} = {value}", target.registry_key);
                }
                Err(e) => {
                    let _ = writeln!(out, "Registry key exists but has no default value: {e}");
                }
            },
            Err(_) => {
                let _ = writeln!(
                    out,
                    "Registry HKCU\\{} = (not installed)",
                    target.registry_key
                );
            }
        }
        out
    }

    #[cfg(test)]
    mod tests {
        use super::*;
        use tempfile::TempDir;

        /// A throwaway key and manifest directory; the key is deleted on drop,
        /// also when the test fails.
        struct TestTarget {
            dir: TempDir,
            target: Target,
        }

        impl TestTarget {
            fn new() -> Self {
                let dir = TempDir::new().unwrap();
                let target = Target {
                    registry_key: format!(r"Software\dwso-test-{}", uuid::Uuid::new_v4()),
                    manifest_dir: dir.path().join("manifest"),
                };
                Self { dir, target }
            }

            /// A stand-in for dwso-bridge.exe.
            fn bridge(&self) -> PathBuf {
                let path = self.dir.path().join(BRIDGE_EXE);
                std::fs::write(&path, b"").unwrap();
                path
            }
        }

        impl Drop for TestTarget {
            fn drop(&mut self) {
                let _ =
                    RegKey::predef(HKEY_CURRENT_USER).delete_subkey_all(&self.target.registry_key);
            }
        }

        #[test]
        fn install_status_uninstall_round_trip() {
            assert!(REGISTRY_KEY.ends_with(&format!(r"NativeMessagingHosts\{HOST_NAME}")));
            let t = TestTarget::new();
            let bridge = t.bridge();
            let ids = ["abc".to_string(), " def ".to_string()];

            let text = install(&t.target, &ids, &bridge).unwrap();
            assert!(
                text.contains("origin:    chrome-extension://def/"),
                "{text}"
            );
            let manifest_path = t.target.manifest_path();
            let manifest: serde_json::Value =
                serde_json::from_str(&std::fs::read_to_string(&manifest_path).unwrap()).unwrap();
            assert_eq!(manifest["name"], HOST_NAME);
            assert_eq!(manifest["type"], "stdio");
            assert_eq!(manifest["path"], bridge.to_string_lossy().as_ref());
            assert_eq!(
                manifest["allowed_origins"],
                serde_json::json!(["chrome-extension://abc/", "chrome-extension://def/"])
            );

            let text = status(&t.target);
            assert!(text.contains("Manifest contents:"), "{text}");
            assert!(
                text.contains(&format!(
                    "Registry HKCU\\{} = {}",
                    t.target.registry_key,
                    manifest_path.display()
                )),
                "{text}"
            );

            let text = uninstall(&t.target).unwrap();
            assert!(text.contains("Deleted registry key"), "{text}");
            assert!(text.contains("Deleted manifest"), "{text}");
            assert!(!manifest_path.exists());
            // A second run reports what is already gone and still succeeds.
            let text = uninstall(&t.target).unwrap();
            assert!(text.contains("Registry key already absent"), "{text}");
            assert!(text.contains("Manifest already absent"), "{text}");
            let text = status(&t.target);
            assert!(text.contains("(not installed)"), "{text}");
            assert!(text.contains("= (not installed)"), "{text}");
        }

        #[test]
        fn install_refuses_without_writing_anything() {
            let t = TestTarget::new();
            let missing = t.dir.path().join("missing.exe");
            let cases: [(&[&str], PathBuf, i32); 4] = [
                (&[], t.bridge(), error::INVALID_INPUT),
                (&["abc", " "], t.bridge(), error::INVALID_INPUT),
                (&[""], t.bridge(), error::INVALID_INPUT),
                (&["abc"], missing, error::ERROR),
            ];
            for (ids, bridge, code) in cases {
                let ids: Vec<String> = ids.iter().map(|s| s.to_string()).collect();
                let err = install(&t.target, &ids, &bridge).unwrap_err();
                assert_eq!(err.code, code, "{ids:?}: {}", err.message);
            }
            assert!(!t.target.manifest_dir.exists());
            assert!(
                RegKey::predef(HKEY_CURRENT_USER)
                    .open_subkey(&t.target.registry_key)
                    .is_err()
            );
        }
    }
}
