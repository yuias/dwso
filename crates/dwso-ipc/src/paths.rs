//! Config directory resolution.
//!
//! `resolve` is called once per process, in `main`; everything else receives
//! the resulting [`ConfigDir`]. Inside a test binary the result is confined to
//! the temp directory, so a test can never read or write a real configuration.

use anyhow::{Context, Result, bail};
use std::ffi::OsString;
use std::path::{Component, Path, PathBuf};

/// Environment variable that selects the config directory.
pub const ENV_CONFIG_DIR: &str = "DWSO_CONFIG_DIR";

/// An absolute config directory and the files inside it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ConfigDir(PathBuf);

impl ConfigDir {
    pub fn path(&self) -> &Path {
        &self.0
    }

    pub fn config_file(&self) -> PathBuf {
        self.0.join("config.toml")
    }

    pub fn queue_file(&self) -> PathBuf {
        self.0.join("queue.json")
    }

    pub fn logs_dir(&self) -> PathBuf {
        self.0.join("logs")
    }

    pub fn locales_dir(&self) -> PathBuf {
        self.0.join("locales")
    }

    /// Joins a relative path to the config directory; an absolute path is
    /// returned unchanged.
    pub fn resolve_relative(&self, p: &Path) -> PathBuf {
        if p.is_absolute() {
            p.to_path_buf()
        } else {
            self.0.join(p)
        }
    }
}

/// The inputs of [`resolve`]. They are injected so tests never touch the
/// process environment.
#[derive(Debug, Default)]
pub struct Lookup<'a> {
    /// `--config DIR`.
    pub cli_override: Option<&'a Path>,
    /// Value of `DWSO_CONFIG_DIR`.
    pub env_config_dir: Option<OsString>,
    /// Path of the running executable.
    pub exe: Option<PathBuf>,
    /// The user's home directory.
    pub home: Option<PathBuf>,
    /// The platform user config directory (`%APPDATA%` on Windows).
    pub user_config: Option<PathBuf>,
}

impl Lookup<'_> {
    pub fn from_process(cli_override: Option<&Path>) -> Lookup<'_> {
        Lookup {
            cli_override,
            env_config_dir: std::env::var_os(ENV_CONFIG_DIR),
            exe: std::env::current_exe().ok(),
            home: dirs::home_dir(),
            user_config: dirs::config_dir(),
        }
    }
}

/// Finds the config directory and creates it. Search order:
///
/// 1. `--config DIR`, created if missing
/// 2. `DWSO_CONFIG_DIR`, if the directory exists
/// 3. `<exe_dir>/config`, if it exists (portable install)
/// 4. `~/.config/dwso`, if it exists (on every platform; on Windows
///    `%USERPROFILE%\.config\dwso`)
/// 5. `<user config dir>/dwso`, if it exists
///
/// When none exists, `~/.config/dwso` is created.
///
/// In a test binary, steps 3 to 5 are replaced by
/// `<temp>/dwso-test-config-<pid>`, and any result outside the temp directory
/// is an error.
pub fn resolve(lookup: &Lookup) -> Result<ConfigDir> {
    resolve_in(lookup, is_test_binary())
}

fn resolve_in(lookup: &Lookup, test_binary: bool) -> Result<ConfigDir> {
    let dir = pick(lookup, test_binary)?;
    if test_binary && !dir.starts_with(std::env::temp_dir()) {
        bail!(
            "refusing to use config directory {} inside a test binary: it is outside the temp directory",
            dir.display()
        );
    }
    // Created only after the test check, so a refused directory never appears.
    std::fs::create_dir_all(&dir)
        .with_context(|| format!("create config directory {}", dir.display()))?;
    Ok(ConfigDir(dir))
}

fn pick(lookup: &Lookup, test_binary: bool) -> Result<PathBuf> {
    if let Some(dir) = lookup.cli_override {
        return absolute_clean(dir);
    }
    if let Some(dir) = lookup.env_config_dir.as_deref().filter(|d| !d.is_empty())
        && Path::new(dir).is_dir()
    {
        return absolute_clean(Path::new(dir));
    }
    // Placed before the exe and user directories so a test without an
    // override never reaches an installed or per-user configuration.
    if test_binary {
        let name = format!("dwso-test-config-{}", std::process::id());
        return absolute_clean(&std::env::temp_dir().join(name));
    }

    if let Some(exe_dir) = lookup.exe.as_deref().and_then(Path::parent) {
        let portable = exe_dir.join("config");
        if portable.is_dir() {
            return absolute_clean(&portable);
        }
    }
    // Preferred over the platform directory so Windows gets the same layout
    // as Linux.
    let home_config = lookup.home.as_ref().map(|h| h.join(".config").join("dwso"));
    if let Some(dir) = home_config.as_ref().filter(|d| d.is_dir()) {
        return absolute_clean(dir);
    }
    if let Some(dir) = lookup.user_config.as_ref().map(|b| b.join("dwso"))
        && dir.is_dir()
    {
        return absolute_clean(&dir);
    }
    match home_config {
        Some(dir) => absolute_clean(&dir),
        None => bail!("determine home directory: not available"),
    }
}

/// Makes `p` absolute and removes `.` and `..` components lexically, so the
/// test guard cannot be passed with `<temp>/../elsewhere`.
fn absolute_clean(p: &Path) -> Result<PathBuf> {
    let abs = std::path::absolute(p).with_context(|| format!("make {} absolute", p.display()))?;
    let mut out = PathBuf::new();
    for component in abs.components() {
        match component {
            Component::CurDir => {}
            Component::ParentDir => {
                out.pop();
            }
            c => out.push(c),
        }
    }
    Ok(out)
}

/// Unit tests set `cfg(test)`; integration-test and doctest binaries do not,
/// so they are recognised by the directory cargo builds them into.
fn is_test_binary() -> bool {
    cfg!(test) || std::env::current_exe().is_ok_and(|exe| is_cargo_intermediate(&exe))
}

/// Whether `exe` lies where cargo keeps intermediate build output, which a real
/// `dwso` never runs from: `target/<profile>/deps/`, or in newer cargo versions
/// `target/<profile>/build/<package>/<hash>/out/`. The hash is checked so that
/// a program installed below some other `build/` directory does not match.
fn is_cargo_intermediate(exe: &Path) -> bool {
    let ancestor = |level| {
        exe.ancestors()
            .nth(level)
            .and_then(Path::file_name)
            .and_then(|n| n.to_str())
    };
    let is_hash = |n: &str| n.len() == 16 && n.bytes().all(|b| b.is_ascii_hexdigit());
    ancestor(1) == Some("deps")
        || (ancestor(1) == Some("out")
            && ancestor(2).is_some_and(is_hash)
            && ancestor(4) == Some("build"))
}

#[cfg(test)]
mod tests {
    use super::*;
    use tempfile::TempDir;

    #[test]
    fn both_cargo_layouts_count_as_test_binaries_and_installed_programs_do_not() {
        for (exe, expected) in [
            ("target/debug/deps/paths_isolation-0a1b.exe", true),
            (
                "target/debug/build/dwso/0123456789abcdef/out/paths_isolation-0a1b.exe",
                true,
            ),
            ("target/debug/dwso.exe", false),
            ("target/release/dwso.exe", false),
            ("apps/dwso/dwso.exe", false),
            ("out/dwso.exe", false),
            ("build/windows/x64/out/dwso.exe", false),
        ] {
            assert_eq!(is_cargo_intermediate(Path::new(exe)), expected, "{exe}");
        }
    }

    fn fallback_dir() -> PathBuf {
        std::env::temp_dir().join(format!("dwso-test-config-{}", std::process::id()))
    }

    /// A directory that exists but lies outside `temp_dir()`.
    fn outside_temp() -> PathBuf {
        PathBuf::from(env!("CARGO_MANIFEST_DIR"))
    }

    #[test]
    fn override_is_created_when_missing() {
        let tmp = TempDir::new().unwrap();
        let wanted = tmp.path().join("new").join("cfg");
        let lookup = Lookup {
            cli_override: Some(&wanted),
            ..Lookup::default()
        };
        let dir = resolve_in(&lookup, false).unwrap();
        assert_eq!(dir.path(), wanted);
        assert!(wanted.is_dir());
    }

    #[test]
    fn override_beats_env() {
        let tmp = TempDir::new().unwrap();
        let env_dir = tmp.path().join("env");
        std::fs::create_dir(&env_dir).unwrap();
        let wanted = tmp.path().join("flag");
        let lookup = Lookup {
            cli_override: Some(&wanted),
            env_config_dir: Some(env_dir.into_os_string()),
            ..Lookup::default()
        };
        assert_eq!(resolve_in(&lookup, false).unwrap().path(), wanted);
    }

    #[test]
    fn env_dir_is_used_only_when_it_exists() {
        let tmp = TempDir::new().unwrap();
        let home = tmp.path().join("home");
        let missing = tmp.path().join("missing");
        let lookup = Lookup {
            env_config_dir: Some(missing.clone().into_os_string()),
            home: Some(home.clone()),
            ..Lookup::default()
        };
        let dir = resolve_in(&lookup, false).unwrap();
        assert_eq!(dir.path(), home.join(".config").join("dwso"));
        assert!(!missing.exists());

        std::fs::create_dir(&missing).unwrap();
        let lookup = Lookup {
            env_config_dir: Some(missing.clone().into_os_string()),
            ..lookup
        };
        assert_eq!(resolve_in(&lookup, false).unwrap().path(), missing);
    }

    #[test]
    fn empty_env_value_is_ignored() {
        let tmp = TempDir::new().unwrap();
        let lookup = Lookup {
            env_config_dir: Some(OsString::new()),
            home: Some(tmp.path().to_path_buf()),
            ..Lookup::default()
        };
        let dir = resolve_in(&lookup, false).unwrap();
        assert_eq!(dir.path(), tmp.path().join(".config").join("dwso"));
    }

    #[test]
    fn portable_exe_dir_wins_over_home_and_user_dirs() {
        let tmp = TempDir::new().unwrap();
        let exe = tmp.path().join("bin").join("dwso.exe");
        let portable = tmp.path().join("bin").join("config");
        let home = tmp.path().join("home");
        let user = tmp.path().join("user");
        std::fs::create_dir_all(&portable).unwrap();
        std::fs::create_dir_all(home.join(".config").join("dwso")).unwrap();
        std::fs::create_dir_all(user.join("dwso")).unwrap();
        let lookup = Lookup {
            exe: Some(exe),
            home: Some(home),
            user_config: Some(user),
            ..Lookup::default()
        };
        assert_eq!(resolve_in(&lookup, false).unwrap().path(), portable);
    }

    #[test]
    fn home_dot_config_comes_before_the_platform_dir() {
        let tmp = TempDir::new().unwrap();
        let home = tmp.path().join("home");
        let user = tmp.path().join("user");
        std::fs::create_dir_all(home.join(".config").join("dwso")).unwrap();
        std::fs::create_dir_all(user.join("dwso")).unwrap();
        let lookup = Lookup {
            exe: Some(tmp.path().join("bin").join("dwso.exe")),
            home: Some(home.clone()),
            user_config: Some(user),
            ..Lookup::default()
        };
        let dir = resolve_in(&lookup, false).unwrap();
        assert_eq!(dir.path(), home.join(".config").join("dwso"));
    }

    #[test]
    fn platform_dir_is_used_when_home_has_none() {
        let tmp = TempDir::new().unwrap();
        let home = tmp.path().join("home");
        let user = tmp.path().join("user");
        std::fs::create_dir_all(user.join("dwso")).unwrap();
        let lookup = Lookup {
            home: Some(home.clone()),
            user_config: Some(user.clone()),
            ..Lookup::default()
        };
        assert_eq!(
            resolve_in(&lookup, false).unwrap().path(),
            user.join("dwso")
        );
        assert!(!home.exists());
    }

    #[test]
    fn home_dot_config_is_created_when_nothing_exists() {
        let tmp = TempDir::new().unwrap();
        let home = tmp.path().join("home");
        let lookup = Lookup {
            exe: Some(tmp.path().join("bin").join("dwso.exe")),
            home: Some(home.clone()),
            user_config: Some(tmp.path().join("user")),
            ..Lookup::default()
        };
        let dir = resolve_in(&lookup, false).unwrap();
        let expected = home.join(".config").join("dwso");
        assert_eq!(dir.path(), expected);
        assert!(expected.is_dir());
        assert!(!tmp.path().join("user").exists());
    }

    #[test]
    fn nothing_found_and_no_home_is_an_error() {
        assert!(resolve_in(&Lookup::default(), false).is_err());
    }

    #[test]
    fn test_binary_falls_back_under_temp_dir() {
        let tmp = TempDir::new().unwrap();
        let home = tmp.path().join("home");
        let user = tmp.path().join("user");
        let portable = tmp.path().join("bin").join("config");
        std::fs::create_dir_all(home.join(".config").join("dwso")).unwrap();
        std::fs::create_dir_all(user.join("dwso")).unwrap();
        std::fs::create_dir_all(&portable).unwrap();
        let lookup = Lookup {
            exe: Some(tmp.path().join("bin").join("dwso.exe")),
            home: Some(home),
            user_config: Some(user),
            ..Lookup::default()
        };
        // `resolve` itself runs under `cfg!(test)` here.
        let dir = resolve(&lookup).unwrap();
        assert_eq!(dir.path(), fallback_dir());
        assert!(fallback_dir().is_dir());
        assert_eq!(resolve(&Lookup::default()).unwrap().path(), fallback_dir());
    }

    #[test]
    fn test_binary_still_honours_override_and_env_inside_temp() {
        let tmp = TempDir::new().unwrap();
        let flag = tmp.path().join("flag");
        let lookup = Lookup {
            cli_override: Some(&flag),
            ..Lookup::default()
        };
        assert_eq!(resolve(&lookup).unwrap().path(), flag);

        let env_dir = tmp.path().join("env");
        std::fs::create_dir(&env_dir).unwrap();
        let lookup = Lookup {
            env_config_dir: Some(env_dir.clone().into_os_string()),
            ..Lookup::default()
        };
        assert_eq!(resolve(&lookup).unwrap().path(), env_dir);
    }

    #[test]
    fn test_binary_refuses_override_outside_temp_and_creates_nothing() {
        let wanted = outside_temp()
            .join("target")
            .join(format!("dwso-must-not-exist-{}", std::process::id()));
        let lookup = Lookup {
            cli_override: Some(&wanted),
            ..Lookup::default()
        };
        let err = resolve(&lookup).unwrap_err().to_string();
        assert!(err.contains("outside the temp directory"), "{err}");
        assert!(!wanted.exists());
    }

    #[test]
    fn test_binary_refuses_existing_env_dir_outside_temp() {
        let lookup = Lookup {
            env_config_dir: Some(outside_temp().into_os_string()),
            ..Lookup::default()
        };
        assert!(resolve(&lookup).is_err());
    }

    #[test]
    fn dot_dot_cannot_escape_the_temp_directory() {
        let wanted = std::env::temp_dir()
            .join("..")
            .join(format!("dwso-must-not-exist-{}", std::process::id()));
        let lookup = Lookup {
            cli_override: Some(&wanted),
            ..Lookup::default()
        };
        assert!(resolve(&lookup).is_err());
        assert!(!wanted.exists());
    }

    #[test]
    fn file_helpers_name_the_files_in_the_config_dir() {
        let tmp = TempDir::new().unwrap();
        let lookup = Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        };
        let dir = resolve(&lookup).unwrap();
        assert_eq!(dir.config_file(), tmp.path().join("config.toml"));
        assert_eq!(dir.queue_file(), tmp.path().join("queue.json"));
        assert_eq!(dir.logs_dir(), tmp.path().join("logs"));
        assert_eq!(dir.locales_dir(), tmp.path().join("locales"));
    }

    #[test]
    fn resolve_relative_joins_relative_and_keeps_absolute() {
        let tmp = TempDir::new().unwrap();
        let lookup = Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        };
        let dir = resolve(&lookup).unwrap();
        assert_eq!(
            dir.resolve_relative(Path::new("scripts")),
            tmp.path().join("scripts")
        );
        let abs = outside_temp();
        assert_eq!(dir.resolve_relative(&abs), abs);
    }
}
