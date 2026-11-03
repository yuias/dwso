use crate::app::config::Config;
use crate::script::error::{ScriptError, ScriptResult};
use std::collections::HashMap;
use std::io;
use std::path::{Path, PathBuf};

/// Finds the script files of one directory: top-level `*.js` entries, sorted by
/// file name.
///
/// The directory is a trust boundary, so symlinks are skipped (a link cannot
/// pull in a `.js` file from outside it) and so are subdirectories.
/// `file_type()` does not follow symlinks.
fn js_files(dir: &Path) -> io::Result<Vec<PathBuf>> {
    let mut scripts: Vec<PathBuf> = Vec::new();

    for entry in std::fs::read_dir(dir)? {
        let entry = match entry {
            Ok(e) => e,
            Err(e) => {
                tracing::warn!("Failed to read directory entry: {}", e);
                continue;
            }
        };

        match entry.file_type() {
            Ok(ft) if ft.is_symlink() => {
                tracing::warn!("Skipping symlinked script entry: {:?}", entry.path());
                continue;
            }
            Ok(ft) if ft.is_dir() => continue,
            Ok(_) => {}
            Err(e) => {
                tracing::warn!("Failed to stat directory entry: {}", e);
                continue;
            }
        }

        let path = entry.path();
        if path.extension().is_some_and(|ext| ext == "js") {
            scripts.push(path);
        }
    }

    scripts.sort_by(|a, b| a.file_name().cmp(&b.file_name()));
    Ok(scripts)
}

/// Lists the scripts of a configured directory, in load order.
pub struct ScriptLoader {
    directory: PathBuf,
}

impl ScriptLoader {
    pub fn new(directory: impl Into<PathBuf>) -> Self {
        Self {
            directory: directory.into(),
        }
    }

    /// All script files in file-name order. A missing directory is created
    /// (so the user has a place to put scripts) and yields an empty list.
    pub fn list_scripts(&self) -> ScriptResult<Vec<PathBuf>> {
        let dir = &self.directory;

        if !dir.exists() {
            tracing::warn!("Script directory does not exist: {:?}, creating it", dir);
            std::fs::create_dir_all(dir)
                .map_err(|_| ScriptError::InvalidScriptDirectory(dir.clone()))?;
            return Ok(Vec::new());
        }

        if !dir.is_dir() {
            return Err(ScriptError::InvalidScriptDirectory(dir.clone()));
        }

        let scripts =
            js_files(dir).map_err(|_| ScriptError::InvalidScriptDirectory(dir.clone()))?;
        tracing::debug!("Found {} script files in {:?}", scripts.len(), dir);
        Ok(scripts)
    }

    pub fn directory(&self) -> &Path {
        &self.directory
    }
}

/// Script file names of a directory, sorted, for the settings screens. Unlike
/// [`ScriptLoader::list_scripts`] it never creates the directory and returns an
/// empty list on any error.
pub fn scan_script_files(dir: &Path) -> Vec<String> {
    js_files(dir)
        .unwrap_or_default()
        .iter()
        .filter_map(|path| path.file_name()?.to_str().map(str::to_string))
        .collect()
}

/// The per-file enable map for a task in `folder_id`: `[scripts.files]`, with
/// the folder's `script_files` overriding it name by name. A file in neither
/// map is enabled.
pub fn effective_script_files(config: &Config, folder_id: &str) -> HashMap<String, bool> {
    let mut files: HashMap<String, bool> = config
        .scripts
        .files
        .iter()
        .map(|(name, enabled)| (name.clone(), *enabled))
        .collect();

    if let Some(folder_files) = config
        .folders
        .get(folder_id)
        .and_then(|folder| folder.script_files.as_ref())
    {
        files.extend(
            folder_files
                .iter()
                .map(|(name, enabled)| (name.clone(), *enabled)),
        );
    }

    files
}

/// True when the folder explicitly sets `scripts_enabled = false`, which turns
/// off every hook for its tasks. The application-wide `[scripts] enabled` is
/// deliberately not consulted: it decides whether the engine is started at all.
pub fn folder_scripts_disabled(config: &Config, folder_id: &str) -> bool {
    config
        .folders
        .get(folder_id)
        .and_then(|folder| folder.scripts_enabled)
        == Some(false)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::Folder;
    use std::collections::BTreeMap;
    use tempfile::TempDir;

    fn names(paths: &[PathBuf]) -> Vec<&str> {
        paths
            .iter()
            .map(|p| p.file_name().unwrap().to_str().unwrap())
            .collect()
    }

    #[test]
    fn list_scripts_keeps_only_js_files_sorted_by_name() {
        let dir = TempDir::new().unwrap();
        for name in [
            "c_third.js",
            "a_first.js",
            "readme.txt",
            "config.json",
            "noext",
            "b_second.js",
        ] {
            std::fs::write(dir.path().join(name), "// test").unwrap();
        }

        let scripts = ScriptLoader::new(dir.path()).list_scripts().unwrap();

        assert_eq!(names(&scripts), ["a_first.js", "b_second.js", "c_third.js"]);
    }

    #[test]
    fn list_scripts_skips_subdirectories() {
        let dir = TempDir::new().unwrap();
        std::fs::write(dir.path().join("script.js"), "// test").unwrap();
        std::fs::create_dir(dir.path().join("subdir")).unwrap();
        std::fs::write(dir.path().join("subdir").join("nested.js"), "// nested").unwrap();
        // A directory named like a script is not a script either.
        std::fs::create_dir(dir.path().join("dir.js")).unwrap();

        let scripts = ScriptLoader::new(dir.path()).list_scripts().unwrap();

        assert_eq!(names(&scripts), ["script.js"]);
    }

    #[test]
    fn list_scripts_skips_symlinks() {
        let dir = TempDir::new().unwrap();
        let outside = TempDir::new().unwrap();
        let target = outside.path().join("outside.js");
        std::fs::write(&target, "// outside").unwrap();
        std::fs::write(dir.path().join("real.js"), "// real").unwrap();

        #[cfg(unix)]
        let linked = std::os::unix::fs::symlink(&target, dir.path().join("link.js"));
        #[cfg(windows)]
        let linked = std::os::windows::fs::symlink_file(&target, dir.path().join("link.js"));
        if let Err(e) = linked {
            // Creating symlinks needs a privilege on Windows (developer mode or
            // elevation); without it there is nothing to test.
            eprintln!("skipping: cannot create a symlink here: {e}");
            return;
        }

        let scripts = ScriptLoader::new(dir.path()).list_scripts().unwrap();

        assert_eq!(names(&scripts), ["real.js"]);
    }

    #[test]
    fn missing_directory_is_created_and_empty() {
        let tmp = TempDir::new().unwrap();
        let dir = tmp.path().join("scripts");

        let loader = ScriptLoader::new(&dir);
        assert_eq!(loader.directory(), dir);
        assert!(loader.list_scripts().unwrap().is_empty());

        assert!(dir.is_dir());
        // An existing empty directory gives the same answer.
        assert!(loader.list_scripts().unwrap().is_empty());
    }

    #[test]
    fn a_file_in_place_of_the_directory_is_invalid() {
        let tmp = TempDir::new().unwrap();
        let file = tmp.path().join("scripts");
        std::fs::write(&file, "").unwrap();

        assert!(matches!(
            ScriptLoader::new(&file).list_scripts(),
            Err(ScriptError::InvalidScriptDirectory(_))
        ));
    }

    #[test]
    fn scan_lists_only_js_names_sorted_and_never_creates() {
        let tmp = TempDir::new().unwrap();
        for name in ["b.js", "a.js", "notes.txt", "c.json", "noext"] {
            std::fs::write(tmp.path().join(name), "").unwrap();
        }
        std::fs::create_dir(tmp.path().join("sub")).unwrap();

        assert_eq!(scan_script_files(tmp.path()), ["a.js", "b.js"]);

        let missing = tmp.path().join("missing");
        assert!(scan_script_files(&missing).is_empty());
        assert!(!missing.exists());
    }

    fn config_with_folder(folder: Folder) -> Config {
        let mut config = Config::default();
        config.scripts.files.insert("s1.js".into(), true);
        config.scripts.files.insert("s2.js".into(), true);
        config.scripts.files.insert("s3.js".into(), false);
        config.folders.insert("f".into(), folder);
        config
    }

    #[test]
    fn effective_files_let_the_folder_override_the_application_map() {
        let folder = Folder {
            script_files: Some(BTreeMap::from([
                ("s1.js".to_string(), false),
                ("s3.js".to_string(), true),
                ("only_folder.js".to_string(), false),
            ])),
            ..Folder::default()
        };
        let config = config_with_folder(folder);

        let expected = HashMap::from([
            ("s1.js".to_string(), false),
            ("s2.js".to_string(), true),
            ("s3.js".to_string(), true),
            ("only_folder.js".to_string(), false),
        ]);
        assert_eq!(effective_script_files(&config, "f"), expected);

        // A folder without an override, an unknown folder, and an empty config.
        let app_only = HashMap::from([
            ("s1.js".to_string(), true),
            ("s2.js".to_string(), true),
            ("s3.js".to_string(), false),
        ]);
        let config = config_with_folder(Folder::default());
        assert_eq!(effective_script_files(&config, "f"), app_only);
        assert_eq!(effective_script_files(&config, "unknown"), app_only);
        assert!(effective_script_files(&Config::default(), "f").is_empty());
    }

    #[test]
    fn folder_scripts_disabled_reads_only_an_explicit_false() {
        let mut config = Config::default();
        for (id, flag) in [("unset", None), ("on", Some(true)), ("off", Some(false))] {
            let folder = Folder {
                scripts_enabled: flag,
                ..Folder::default()
            };
            config.folders.insert(id.to_string(), folder);
        }

        assert!(!folder_scripts_disabled(&config, "unset"));
        assert!(!folder_scripts_disabled(&config, "on"));
        assert!(folder_scripts_disabled(&config, "off"));
        assert!(!folder_scripts_disabled(&config, "missing"));

        // The application flag does not decide it.
        config.scripts.enabled = false;
        assert!(!folder_scripts_disabled(&config, "on"));
    }
}
