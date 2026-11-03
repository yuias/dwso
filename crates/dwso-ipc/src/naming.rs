const INVALID_CHARS: &[char] = &['<', '>', ':', '"', '/', '\\', '|', '?', '*'];
const RESERVED_NAMES: &[&str] = &[
    "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8",
    "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9",
];

/// Maximum filename length (single path component). 255 is the limit on NTFS,
/// ext4, APFS and most other modern filesystems.
const MAX_FILENAME_LEN: usize = 255;

pub fn sanitize_filename(name: &str) -> String {
    let mut result: String = name
        .chars()
        .map(|c| {
            if INVALID_CHARS.contains(&c) || c.is_control() {
                '_'
            } else {
                c
            }
        })
        .collect();

    // Remove trailing spaces and dots (Windows forbids them). Done *before*
    // the reserved-name check so names like "NUL " (which trims to "NUL") are
    // still caught and prefixed.
    result = result.trim_end_matches([' ', '.']).to_string();

    // Check for reserved device names on the trimmed base name
    let upper = result.to_uppercase();
    let base = upper.split('.').next().unwrap_or("");
    if RESERVED_NAMES.contains(&base) {
        result = format!("_{}", result);
    }

    if result.is_empty() {
        return "_".to_string();
    }

    // Cap the length to the filesystem component limit, preserving the
    // extension so the file type is retained.
    truncate_preserving_extension(&result)
}

/// Truncate a filename to `MAX_FILENAME_LEN` characters, keeping the extension
/// intact and shortening the stem.
fn truncate_preserving_extension(name: &str) -> String {
    if name.chars().count() <= MAX_FILENAME_LEN {
        return name.to_string();
    }

    let path = std::path::Path::new(name);
    let ext = path.extension().and_then(|e| e.to_str()).unwrap_or("");
    if ext.is_empty() {
        return name.chars().take(MAX_FILENAME_LEN).collect();
    }

    let stem = path.file_stem().and_then(|s| s.to_str()).unwrap_or("");
    // Reserve room for the '.' separator and the extension.
    let keep = MAX_FILENAME_LEN.saturating_sub(ext.chars().count() + 1);
    let truncated_stem: String = stem.chars().take(keep).collect();
    let candidate = format!("{}.{}", truncated_stem, ext);
    // Pathologically long extensions: hard-truncate as a last resort.
    candidate.chars().take(MAX_FILENAME_LEN).collect()
}

/// Adds Unix time in milliseconds to filename before the extension
/// (`AAA.jpg` -> `AAA[1768053096643].jpg`). The extension follows
/// `Path::extension`, so a leading-dot name such as `.bashrc` has none.
fn add_unix_millis_to_filename(filename: &str, unix_millis: i64) -> String {
    let path = std::path::Path::new(filename);

    if let Some(extension) = path.extension() {
        // Has extension: AAA.jpg -> AAA[timestamp].jpg
        let stem = path.file_stem().and_then(|s| s.to_str()).unwrap_or("");
        let ext = extension.to_str().unwrap_or("");
        format!("{}[{}].{}", stem, unix_millis, ext)
    } else {
        // No extension: AAA -> AAA[timestamp]
        format!("{}[{}]", filename, unix_millis)
    }
}

/// Ensures the filename is unique in the given directory by adding Unix time in
/// milliseconds if needed.
///
/// If a file with the same name exists, appends `[unix_time_millis]` before the
/// extension, and then `(n)` when that name is taken too.
pub fn ensure_unique_filename(base_path: &std::path::Path, filename: &str) -> String {
    // Fall back to 0 if the system clock is before the epoch (don't panic on a
    // misconfigured clock); the counter loop still guarantees a unique name.
    let unix_millis = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as i64)
        .unwrap_or(0);
    unique_filename_at(base_path, filename, unix_millis)
}

/// `ensure_unique_filename` with the clock injected.
fn unique_filename_at(base_path: &std::path::Path, filename: &str, unix_millis: i64) -> String {
    if !base_path.join(filename).exists() {
        return filename.to_string();
    }

    let candidate = add_unix_millis_to_filename(filename, unix_millis);
    if !base_path.join(&candidate).exists() {
        return candidate;
    }

    // The timestamped name also exists (e.g. two downloads resolving in the
    // same millisecond). Append an incrementing counter until a free name is
    // found, bounded to avoid an unbounded loop.
    for counter in 1..=10_000 {
        let with_counter = add_counter_to_filename(&candidate, counter);
        if !base_path.join(&with_counter).exists() {
            return with_counter;
        }
    }

    candidate
}

/// Adds a `(counter)` suffix to a filename before its extension.
fn add_counter_to_filename(filename: &str, counter: u32) -> String {
    let path = std::path::Path::new(filename);
    if let Some(extension) = path.extension() {
        let stem = path.file_stem().and_then(|s| s.to_str()).unwrap_or("");
        let ext = extension.to_str().unwrap_or("");
        format!("{}({}).{}", stem, counter, ext)
    } else {
        format!("{}({})", filename, counter)
    }
}

#[cfg(test)]
mod filename_uniqueness_tests {
    use super::*;

    #[test]
    fn add_unix_millis_places_timestamp_before_the_extension() {
        let cases = [
            ("AAA.jpg", "AAA[1768053096643].jpg"),
            ("AAA", "AAA[1768053096643]"),
            ("file.tar.gz", "file.tar[1768053096643].gz"),
            ("pbsimg-AAA.jpg", "pbsimg-AAA[1768053096643].jpg"),
            // A leading dot is not an extension separator.
            (".bashrc", ".bashrc[1768053096643]"),
        ];
        for (input, expected) in cases {
            assert_eq!(
                add_unix_millis_to_filename(input, 1768053096643),
                expected,
                "input {input}"
            );
        }
    }

    #[test]
    fn add_counter_to_filename_cases() {
        assert_eq!(add_counter_to_filename("a[123].txt", 1), "a[123](1).txt");
        assert_eq!(add_counter_to_filename("noext", 2), "noext(2)");
        assert_eq!(
            add_counter_to_filename(".bashrc[123]", 3),
            ".bashrc[123](3)"
        );
    }

    #[test]
    fn ensure_unique_filename_no_collision() {
        let dir = tempfile::tempdir().unwrap();
        let result = ensure_unique_filename(dir.path(), "test.jpg");
        assert_eq!(result, "test.jpg");
    }

    #[test]
    fn ensure_unique_filename_collision_appends_timestamp() {
        let dir = tempfile::tempdir().unwrap();
        std::fs::write(dir.path().join("a.txt"), b"x").unwrap();

        let result = ensure_unique_filename(dir.path(), "a.txt");
        assert_ne!(result, "a.txt");
        assert!(
            result.starts_with("a[") && result.ends_with(".txt"),
            "got {result}"
        );
        // The resolved name must not already exist.
        assert!(!dir.path().join(&result).exists());
    }

    #[test]
    fn unique_filename_falls_back_to_counter_when_timestamped_name_exists() {
        let dir = tempfile::tempdir().unwrap();
        let touch = |name: &str| std::fs::write(dir.path().join(name), b"x").unwrap();
        touch("a.txt");
        assert_eq!(unique_filename_at(dir.path(), "a.txt", 123), "a[123].txt");

        touch("a[123].txt");
        assert_eq!(
            unique_filename_at(dir.path(), "a.txt", 123),
            "a[123](1).txt"
        );

        touch("a[123](1).txt");
        assert_eq!(
            unique_filename_at(dir.path(), "a.txt", 123),
            "a[123](2).txt"
        );

        // Names without an extension, including dotfiles, get the same suffixes.
        touch(".bashrc");
        touch(".bashrc[123]");
        assert_eq!(
            unique_filename_at(dir.path(), ".bashrc", 123),
            ".bashrc[123](1)"
        );
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sanitize_replaces_invalid_and_control_chars() {
        let cases = [
            ("file<name>.txt", "file_name_.txt"),
            ("path/to/file.txt", "path_to_file.txt"),
            ("drive:\\Windows\\file.exe", "drive__Windows_file.exe"),
            ("mixed/path\\file", "mixed_path_file"),
            ("file\x00name.txt", "file_name.txt"),
            ("test\x1Ffile.zip", "test_file.zip"),
            ("data\nnewline.txt", "data_newline.txt"),
            ("test|file*.zip  ", "test_file_.zip"),
            ("path/NUL:file?.txt", "path_NUL_file_.txt"),
        ];
        for (input, expected) in cases {
            assert_eq!(sanitize_filename(input), expected, "input {input:?}");
        }
    }

    #[test]
    fn sanitize_keeps_unicode_and_names_without_extension() {
        let cases = [
            ("ファイル名.txt", "ファイル名.txt"),
            ("テスト🎉.zip", "テスト🎉.zip"),
            ("日本語ドキュメント.pdf", "日本語ドキュメント.pdf"),
            // A leading dot is part of the name, not an extension.
            (".bashrc", ".bashrc"),
            ("file.tar.gz", "file.tar.gz"),
        ];
        for (input, expected) in cases {
            assert_eq!(sanitize_filename(input), expected, "input {input:?}");
        }
    }

    #[test]
    fn sanitize_trims_trailing_dots_and_spaces() {
        let cases = [
            ("filename.txt...", "filename.txt"),
            ("filename   ", "filename"),
            ("test. . .", "test"),
            ("file .txt  ", "file .txt"),
        ];
        for (input, expected) in cases {
            assert_eq!(sanitize_filename(input), expected, "input {input:?}");
        }
    }

    #[test]
    fn sanitize_empty_result_becomes_underscore() {
        for input in ["", "   ", "..."] {
            assert_eq!(sanitize_filename(input), "_", "input {input:?}");
        }
    }

    #[test]
    fn sanitize_prefixes_reserved_device_names() {
        let cases = [
            ("CON.txt", "_CON.txt"),
            ("COM1", "_COM1"),
            ("com1", "_com1"),
            // Only the base name before the first dot is checked.
            ("CON.txt.aux", "_CON.txt.aux"),
            ("LPT1.COM1", "_LPT1.COM1"),
            ("normal.CON.txt", "normal.CON.txt"),
            // Trailing spaces and dots are trimmed first, then the name is caught.
            ("NUL ", "_NUL"),
            ("CON.", "_CON"),
            // Characters replaced with `_` no longer match the reserved name.
            ("CON<>file.txt...", "CON__file.txt"),
            // Longer names that merely start with a reserved word are fine.
            ("COM10", "COM10"),
            ("console.txt", "console.txt"),
        ];
        for (input, expected) in cases {
            assert_eq!(sanitize_filename(input), expected, "input {input:?}");
        }
    }

    #[test]
    fn sanitize_caps_length_at_255_code_points() {
        // Filenames over the 255-char component limit are truncated and the
        // extension is preserved.
        let long_name = format!("{}.jpg", "a".repeat(300));
        let sanitized = sanitize_filename(&long_name);
        assert!(sanitized.chars().count() <= 255);
        assert!(sanitized.ends_with(".jpg"));

        // No extension: still capped.
        let no_ext = "b".repeat(400);
        assert_eq!(sanitize_filename(&no_ext).chars().count(), 255);

        // Multibyte names are counted in code points, not bytes.
        let multibyte = format!("{}.txt", "あ".repeat(300));
        assert_eq!(
            sanitize_filename(&multibyte),
            format!("{}.txt", "あ".repeat(251))
        );
        let multibyte_no_ext = "🎉".repeat(300);
        assert_eq!(sanitize_filename(&multibyte_no_ext), "🎉".repeat(255));

        // A name that is exactly at the limit is untouched.
        let at_limit = format!("{}.txt", "c".repeat(251));
        assert_eq!(sanitize_filename(&at_limit), at_limit);

        // An extension that alone exceeds the limit is hard-truncated.
        let long_ext = format!("a.{}", "e".repeat(300));
        assert_eq!(sanitize_filename(&long_ext).chars().count(), 255);
    }
}
