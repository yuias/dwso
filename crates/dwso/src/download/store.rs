//! `queue.json`: the persisted download queue of every folder.
//!
//! The file is `{"version":1,"tasks":[...]}`. A file that cannot be loaded is
//! never overwritten: after a failed [`load`], [`save`] refuses to write that
//! file until a later load succeeds.

use super::task::DownloadTask;
use crate::paths::ConfigDir;
use crate::util::atomic_write::write_atomic;
use anyhow::{Context, Result, bail};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::PathBuf;
use std::sync::Mutex;

/// The `queue.json` format version written by [`save`]. It exists so a later
/// format change can be migrated instead of guessed.
const VERSION: u32 = 1;

#[derive(Serialize)]
struct FileRef<'a> {
    version: u32,
    tasks: &'a [DownloadTask],
}

#[derive(Deserialize)]
struct File {
    version: u32,
    tasks: Vec<DownloadTask>,
}

/// Queue files whose last load failed. The mutex also serializes every load
/// and save in the process: all folders share one `queue.json`, and on
/// Windows the final rename can fail while a reader has the file open.
static FAILED_LOADS: Mutex<BTreeSet<PathBuf>> = Mutex::new(BTreeSet::new());

/// Decodes the `queue.json` format. `source` names the data in error messages.
/// Data that is not that format, or whose version is not 1, is an error.
pub fn decode(data: &str, source: &str) -> Result<Vec<DownloadTask>> {
    let file: File = serde_json::from_str(data).with_context(|| format!("parse {source}"))?;
    if file.version != VERSION {
        bail!(
            "{source} has version {}; this build supports version {VERSION}",
            file.version
        );
    }
    Ok(file.tasks)
}

/// Encodes `tasks` in the `queue.json` format.
pub fn encode(tasks: &[DownloadTask]) -> Result<String> {
    serde_json::to_string_pretty(&FileRef {
        version: VERSION,
        tasks,
    })
    .context("encode queue")
}

/// Reads `queue.json`. A missing file gives no tasks. A file that cannot be
/// read or parsed, or whose version is not 1, is an error, and [`save`]
/// refuses to replace it until a load succeeds.
pub fn load(dir: &ConfigDir) -> Result<Vec<DownloadTask>> {
    let path = dir.queue_file();
    // The set stays consistent even if a holder panicked, so poisoning carries
    // no information here.
    let mut failed = FAILED_LOADS.lock().unwrap_or_else(|e| e.into_inner());
    let result = match std::fs::read_to_string(&path) {
        Ok(data) => decode(&data, &path.display().to_string()),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Vec::new()),
        Err(e) => Err(anyhow::Error::new(e).context(format!("read {}", path.display()))),
    };
    if result.is_ok() {
        failed.remove(&path);
    } else {
        failed.insert(path);
    }
    result
}

/// Writes `tasks` to `queue.json` atomically: a crash leaves either the old or
/// the new content. Fails without writing when the last [`load`] of this file
/// failed.
pub fn save(dir: &ConfigDir, tasks: &[DownloadTask]) -> Result<()> {
    let path = dir.queue_file();
    let data = encode(tasks)?;
    let failed = FAILED_LOADS.lock().unwrap_or_else(|e| e.into_inner());
    if failed.contains(&path) {
        bail!(
            "{} failed to load; refusing to overwrite it, fix or remove it first",
            path.display()
        );
    }
    std::fs::create_dir_all(dir.path()).context("create config directory")?;
    write_atomic(&path, data.as_bytes())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::paths::{Lookup, resolve};
    use crate::util::atomic_write::AFTER_TEMP_WRITE;
    use pretty_assertions::assert_eq;
    use serde_json::Value;
    use tempfile::TempDir;

    fn env() -> (TempDir, ConfigDir) {
        let tmp = TempDir::new().unwrap();
        let dir = resolve(&Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        })
        .unwrap();
        (tmp, dir)
    }

    fn tasks(n: usize) -> Vec<DownloadTask> {
        (0..n)
            .map(|_| {
                let mut t = DownloadTask::new(
                    "https://example.com/file.txt".to_string(),
                    PathBuf::from("downloads"),
                );
                t.folder_id = "folder-a".to_string();
                t
            })
            .collect()
    }

    fn temp_files(dir: &ConfigDir) -> Vec<String> {
        std::fs::read_dir(dir.path())
            .unwrap()
            .map(|e| e.unwrap().file_name().to_string_lossy().into_owned())
            .filter(|name| name.ends_with(".tmp"))
            .collect()
    }

    fn ids(tasks: &[DownloadTask]) -> Vec<uuid::Uuid> {
        tasks.iter().map(|t| t.id).collect()
    }

    #[test]
    fn missing_file_gives_no_tasks() {
        let (_tmp, dir) = env();
        assert!(load(&dir).unwrap().is_empty());
    }

    #[test]
    fn save_then_load_round_trips_in_order() {
        let (_tmp, dir) = env();
        let want = tasks(3);
        save(&dir, &want).unwrap();

        let raw: Value =
            serde_json::from_str(&std::fs::read_to_string(dir.queue_file()).unwrap()).unwrap();
        let mut keys: Vec<_> = raw.as_object().unwrap().keys().cloned().collect();
        keys.sort();
        assert_eq!(keys, ["tasks", "version"]);
        assert_eq!(raw["version"], 1);

        let got = load(&dir).unwrap();
        assert_eq!(ids(&got), ids(&want));
        assert_eq!(got[0].folder_id, "folder-a");
        assert!(temp_files(&dir).is_empty());
    }

    #[test]
    fn saving_no_tasks_writes_an_empty_array() {
        let (_tmp, dir) = env();
        save(&dir, &[]).unwrap();
        let text = std::fs::read_to_string(dir.queue_file()).unwrap();
        assert!(text.contains(r#""tasks": []"#), "{text}");
        assert!(load(&dir).unwrap().is_empty());
    }

    #[test]
    fn save_creates_a_missing_config_directory() {
        let (tmp, _) = env();
        let sub = tmp.path().join("gone");
        let dir = resolve(&Lookup {
            cli_override: Some(&sub),
            ..Lookup::default()
        })
        .unwrap();
        std::fs::remove_dir_all(&sub).unwrap();
        save(&dir, &tasks(1)).unwrap();
        assert_eq!(load(&dir).unwrap().len(), 1);
    }

    #[test]
    fn corrupt_and_unsupported_files_are_errors() {
        for (name, content, expect) in [
            ("corrupt", r#"{"version":1,"tasks":["#, "parse"),
            ("future version", r#"{"version":2,"tasks":[]}"#, "version 2"),
            ("missing version", r#"{"tasks":[]}"#, "parse"),
        ] {
            let (_tmp, dir) = env();
            std::fs::write(dir.queue_file(), content).unwrap();
            let err = format!("{:#}", load(&dir).unwrap_err());
            assert!(err.contains(expect), "{name}: {err}");
        }
    }

    #[test]
    fn save_is_refused_after_a_failed_load_until_a_load_succeeds() {
        let (_tmp, dir) = env();
        let broken = r#"{"version":2,"tasks":[]}"#;
        std::fs::write(dir.queue_file(), broken).unwrap();
        assert!(load(&dir).is_err());

        let err = save(&dir, &tasks(1)).unwrap_err().to_string();
        assert!(err.contains("refusing to overwrite"), "{err}");
        assert_eq!(std::fs::read_to_string(dir.queue_file()).unwrap(), broken);
        assert!(temp_files(&dir).is_empty());

        std::fs::write(dir.queue_file(), r#"{"version":1,"tasks":[]}"#).unwrap();
        load(&dir).unwrap();
        save(&dir, &tasks(1)).unwrap();
        assert_eq!(load(&dir).unwrap().len(), 1);
    }

    #[test]
    fn a_failed_load_of_one_directory_does_not_block_another() {
        let (_a, broken_dir) = env();
        let (_b, other_dir) = env();
        std::fs::write(broken_dir.queue_file(), "not json").unwrap();
        assert!(load(&broken_dir).is_err());
        save(&other_dir, &tasks(1)).unwrap();
    }

    #[test]
    fn concurrent_saves_leave_valid_json_and_no_temp_files() {
        let (_tmp, dir) = env();
        std::thread::scope(|scope| {
            let handles: Vec<_> = (0..20)
                .map(|_| scope.spawn(|| save(&dir, &tasks(5))))
                .collect();
            for handle in handles {
                handle.join().expect("save thread panicked").unwrap();
            }
        });
        assert_eq!(load(&dir).unwrap().len(), 5);
        assert!(temp_files(&dir).is_empty(), "{:?}", temp_files(&dir));
    }

    #[test]
    fn concurrent_saves_and_loads_all_succeed() {
        let (_tmp, dir) = env();
        save(&dir, &tasks(2)).unwrap();
        std::thread::scope(|scope| {
            let handles: Vec<_> = (0..10)
                .flat_map(|_| {
                    [
                        scope.spawn(|| save(&dir, &tasks(2)).map(|_| ())),
                        scope.spawn(|| load(&dir).map(|_| ())),
                    ]
                })
                .collect();
            for handle in handles {
                handle.join().expect("thread panicked").unwrap();
            }
        });
    }

    #[test]
    fn interrupted_save_keeps_the_previous_file() {
        let (_tmp, dir) = env();
        let previous = tasks(2);
        save(&dir, &previous).unwrap();

        // A panic after the temp write stands in for a crash before the rename.
        AFTER_TEMP_WRITE.with(|hook| *hook.borrow_mut() = Some(Box::new(|| panic!("crash"))));
        let crashed = std::panic::catch_unwind(|| save(&dir, &tasks(7)));
        AFTER_TEMP_WRITE.with(|hook| *hook.borrow_mut() = None);
        assert!(crashed.is_err(), "save did not reach the simulated crash");

        assert_eq!(ids(&load(&dir).unwrap()), ids(&previous));
        // The temp file a real crash leaves behind does not disturb later saves.
        assert_eq!(temp_files(&dir).len(), 1);
        save(&dir, &tasks(3)).unwrap();
        assert_eq!(load(&dir).unwrap().len(), 3);
    }
}
