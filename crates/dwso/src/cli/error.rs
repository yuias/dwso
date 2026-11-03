//! Process exit codes, for scripting.

use crate::ipc::protocol::{ControlErrorCode, WaitOutcome};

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

/// A command that failed: `message` goes to stderr, `code` is the exit code.
#[derive(Debug)]
pub struct CliError {
    pub code: i32,
    pub message: String,
}

impl CliError {
    pub fn new(code: i32, message: impl Into<String>) -> Self {
        Self {
            code,
            message: message.into(),
        }
    }

    pub fn invalid_input(message: impl Into<String>) -> Self {
        Self::new(INVALID_INPUT, message)
    }
}

/// Anything unexpected (a failed save, an I/O error) is a plain failure.
impl From<anyhow::Error> for CliError {
    fn from(e: anyhow::Error) -> Self {
        Self::new(ERROR, format!("{e:#}"))
    }
}

/// The exit code of a host's error reply. A command gets the same code whether
/// a running host answered it or it ran standalone.
pub fn exit_code_for(code: ControlErrorCode) -> i32 {
    match code {
        ControlErrorCode::NotFound => NOT_FOUND,
        ControlErrorCode::InvalidInput => INVALID_INPUT,
        ControlErrorCode::Unsupported | ControlErrorCode::Internal => ERROR,
    }
}

/// The exit code of a finished `wait` (also `start --wait`).
pub fn exit_code_for_wait(outcome: WaitOutcome) -> i32 {
    match outcome {
        WaitOutcome::Completed => SUCCESS,
        WaitOutcome::Failed => TASK_FAILED,
        WaitOutcome::Paused => TASK_PAUSED,
        WaitOutcome::Removed => NOT_FOUND,
        WaitOutcome::Timeout => TIMEOUT,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn error_replies_and_wait_outcomes_map_to_documented_codes() {
        assert_eq!(exit_code_for(ControlErrorCode::NotFound), NOT_FOUND);
        assert_eq!(exit_code_for(ControlErrorCode::InvalidInput), INVALID_INPUT);
        assert_eq!(exit_code_for(ControlErrorCode::Unsupported), ERROR);
        assert_eq!(exit_code_for(ControlErrorCode::Internal), ERROR);
        for (outcome, code) in [
            (WaitOutcome::Completed, SUCCESS),
            (WaitOutcome::Failed, TASK_FAILED),
            (WaitOutcome::Paused, TASK_PAUSED),
            (WaitOutcome::Removed, NOT_FOUND),
            (WaitOutcome::Timeout, TIMEOUT),
        ] {
            assert_eq!(exit_code_for_wait(outcome), code, "{outcome:?}");
        }
    }
}
