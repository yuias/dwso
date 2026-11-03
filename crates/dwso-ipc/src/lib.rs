//! Parts of dwso shared with `dwso-bridge`: the config directory, the control
//! pipe protocol with its client and server, and the task model the protocol
//! carries. Kept free of heavy dependencies so the bridge stays small.

pub mod client;
pub mod naming;
pub mod owner;
pub mod paths;
pub mod protocol;
pub mod server;
pub mod task;
