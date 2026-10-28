//! Process exit codes, for scripting.

pub const SUCCESS: i32 = 0;
pub const ERROR: i32 = 1;
pub const NOT_FOUND: i32 = 2;
pub const INVALID_INPUT: i32 = 3;
/// A second `--headless`, or a command refused while a host runs.
pub const ALREADY_RUNNING: i32 = 4;
/// A host is required but absent, or the probe or protocol failed.
pub const HOST_UNREACHABLE: i32 = 5;
/// `wait`: the final status is error.
pub const TASK_FAILED: i32 = 6;
/// `wait`: paused by a user or a command.
pub const TASK_PAUSED: i32 = 7;
/// `wait --timeout` elapsed, or a daemon stop did not finish.
pub const TIMEOUT: i32 = 8;
/// Usage errors (unknown flag, missing argument, conflicting flags) share the
/// code with "not found", which is also clap's own exit code for them.
pub const USAGE: i32 = NOT_FOUND;
