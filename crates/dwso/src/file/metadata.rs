use anyhow::Result;
use chrono::DateTime;
use filetime::{FileTime, set_file_mtime};
use std::path::Path;

/// Set the file's modification time from a `Last-Modified` header value.
///
/// A missing or unparseable header leaves the file untouched; only a failure
/// to set the time on a valid header is an error.
pub fn apply_last_modified(path: &Path, last_modified: Option<&str>) -> Result<()> {
    if let Some(date_str) = last_modified {
        // HTTP dates (RFC 7231 IMF-fixdate) are a subset of RFC 2822.
        if let Ok(dt) = DateTime::parse_from_rfc2822(date_str) {
            let ft = FileTime::from_unix_time(dt.timestamp(), 0);
            set_file_mtime(path, ft)?;
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::{Duration, UNIX_EPOCH};

    fn mtime_secs(path: &Path) -> u64 {
        std::fs::metadata(path)
            .unwrap()
            .modified()
            .unwrap()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_secs()
    }

    #[test]
    fn applies_http_date_to_mtime() {
        let tmp = tempfile::tempdir().unwrap();
        let file = tmp.path().join("a.bin");
        std::fs::write(&file, "x").unwrap();

        apply_last_modified(&file, Some("Wed, 21 Oct 2015 07:28:00 GMT")).unwrap();

        assert_eq!(mtime_secs(&file), 1_445_412_480);
    }

    #[test]
    fn missing_or_invalid_header_leaves_mtime_unchanged() {
        let tmp = tempfile::tempdir().unwrap();
        let file = tmp.path().join("a.bin");
        std::fs::write(&file, "x").unwrap();
        let old = std::time::SystemTime::now() - Duration::from_secs(3600 * 24 * 30);
        std::fs::File::options()
            .write(true)
            .open(&file)
            .unwrap()
            .set_modified(old)
            .unwrap();
        let before = mtime_secs(&file);

        apply_last_modified(&file, None).unwrap();
        apply_last_modified(&file, Some("")).unwrap();
        apply_last_modified(&file, Some("not a date")).unwrap();
        // ISO 8601 is not an HTTP date.
        apply_last_modified(&file, Some("2015-10-21T07:28:00Z")).unwrap();

        assert_eq!(mtime_secs(&file), before);
    }

    #[test]
    fn valid_header_on_missing_file_is_an_error() {
        let tmp = tempfile::tempdir().unwrap();
        let missing = tmp.path().join("missing.bin");

        assert!(apply_last_modified(&missing, Some("Wed, 21 Oct 2015 07:28:00 GMT")).is_err());
    }
}
