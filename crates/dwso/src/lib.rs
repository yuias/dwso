//! dwso: a classic-style download manager.

pub mod app;
pub mod cli;
pub mod download;
pub mod file;
#[cfg(windows)]
pub mod gui;
pub mod host;
pub mod ipc;
pub use dwso_ipc::paths;
pub mod script;
pub mod tui;
pub mod ui;
pub mod util;
