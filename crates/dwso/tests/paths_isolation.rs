//! In an integration test binary `cfg!(test)` is false inside the library, so
//! only the detection of cargo's build directory protects the real configuration.

mod common;

use common::TestEnv;
use dwso::paths::{Lookup, resolve};
use std::path::PathBuf;

fn fallback_dir() -> PathBuf {
    std::env::temp_dir().join(format!("dwso-test-config-{}", std::process::id()))
}

#[test]
fn test_env_resolves_inside_temp_dir() {
    let env = TestEnv::new();
    assert_eq!(env.config.path(), env.dir.path());
    assert!(env.config.path().starts_with(std::env::temp_dir()));
    assert!(env.pipe.starts_with(r"\\.\pipe\dwso-test-"));
}

#[test]
fn lookup_outside_temp_dir_is_refused_and_creates_nothing() {
    let outside = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .join("target")
        .join(format!("dwso-must-not-exist-{}", std::process::id()));
    let lookup = Lookup {
        cli_override: Some(&outside),
        ..Lookup::default()
    };
    assert!(resolve(&lookup).is_err());
    assert!(!outside.exists());
}

#[test]
fn empty_lookup_falls_back_under_temp_dir() {
    let dir = resolve(&Lookup::default()).expect("fallback");
    assert_eq!(dir.path(), fallback_dir());
    assert!(fallback_dir().is_dir());
}

#[test]
fn installed_locations_are_not_reached() {
    // These directories exist, yet the exe-dir, home and user steps must be
    // skipped in a test binary.
    let env = TestEnv::new();
    let home = env.dir.path().join("home");
    std::fs::create_dir_all(home.join(".config").join("dwso")).unwrap();
    std::fs::create_dir_all(env.dir.path().join("bin").join("config")).unwrap();
    let lookup = Lookup {
        exe: Some(env.dir.path().join("bin").join("dwso.exe")),
        home: Some(home),
        user_config: Some(env.dir.path().join("user")),
        ..Lookup::default()
    };
    assert_eq!(resolve(&lookup).unwrap().path(), fallback_dir());
}
