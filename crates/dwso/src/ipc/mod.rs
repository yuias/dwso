//! Control pipe shared by the CLI and whichever process hosts the engine.
//! The code lives in `dwso-ipc` so `dwso-bridge` can use it without the rest
//! of dwso.

pub use dwso_ipc::{client, owner, protocol, server};
