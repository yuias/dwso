//! Crash-safe file replacement.

use anyhow::Result;
use std::io::Write;
use std::path::Path;
use uuid::Uuid;

#[cfg(test)]
thread_local! {
    /// Runs after the temporary file is complete and before it replaces the
    /// target. A test sets it (on its own thread) to simulate a crash there.
    pub(crate) static AFTER_TEMP_WRITE: std::cell::RefCell<Option<Box<dyn Fn()>>> =
        const { std::cell::RefCell::new(None) };
}

/// Replaces `path` with `data` atomically: the data goes to a temporary file
/// in the same directory, which is synced and then renamed over `path`, so a
/// crash leaves either the old or the new content. The directory must exist.
/// A failed attempt removes its temporary file; a crash can leave one behind,
/// and it does not disturb later writes because each name is unique.
pub fn write_atomic(path: &Path, data: &[u8]) -> Result<()> {
    let mut name = path.file_name().unwrap_or_default().to_os_string();
    name.push(format!(".{}.tmp", Uuid::new_v4().simple()));
    let tmp = path.with_file_name(name);
    let result = (|| -> std::io::Result<()> {
        let mut file = std::fs::File::create(&tmp)?;
        file.write_all(data)?;
        file.sync_all()?;
        drop(file);
        #[cfg(test)]
        AFTER_TEMP_WRITE.with(|hook| {
            if let Some(hook) = &*hook.borrow() {
                hook();
            }
        });
        std::fs::rename(&tmp, path)
    })();
    if let Err(e) = result {
        let _ = std::fs::remove_file(&tmp);
        return Err(anyhow::Error::new(e).context(format!("write {}", path.display())));
    }
    Ok(())
}
