//! Helpers shared by the integration tests.
// Every test binary compiles this module but uses only part of it.
#![allow(dead_code)]

use dwso::paths::{ConfigDir, Lookup, resolve};
use tempfile::TempDir;

/// A throwaway config directory and a unique control pipe name.
pub struct TestEnv {
    pub dir: TempDir,
    pub config: ConfigDir,
    pub pipe: String,
}

impl TestEnv {
    pub fn new() -> Self {
        let dir = TempDir::new().expect("create temp dir");
        let lookup = Lookup {
            cli_override: Some(dir.path()),
            ..Lookup::default()
        };
        let config = resolve(&lookup).expect("resolve test config dir");
        let pipe = format!(r"\\.\pipe\dwso-test-{}", uuid::Uuid::new_v4());
        Self { dir, config, pipe }
    }
}
