//! Wire types of the control pipe and the pipe-name derivation.
//!
//! Each message is one JSON object per line whose `type` field names the
//! variant. Every list field accepts `null` and absence on decode. This module
//! is pure and cross-platform: only the pipe transport is Windows-only.

use std::path::Path;

use serde::{Deserialize, Serialize};
use uuid::Uuid;

use crate::download::task::{DownloadStatus, DownloadTask};
use crate::paths::ConfigDir;

pub const PROTOCOL_VERSION: u32 = 1;
pub const PIPE_PREFIX: &str = r"\\.\pipe\dwso-";
/// Overrides the derived pipe name so tests and scripts can pin it.
pub const PIPE_ENV: &str = "DWSO_PIPE";
/// Largest request line a server accepts, excluding the newline; the server
/// closes the connection when it is exceeded.
pub const MAX_REQUEST_BYTES: usize = 64 * 1024;

/// FNV-1a, 64-bit variant (offset basis `0xcbf29ce484222325`, prime
/// `0x100000001b3`).
fn fnv1a64(data: &str) -> u64 {
    let mut hash: u64 = 0xcbf29ce484222325;
    for byte in data.as_bytes() {
        hash ^= u64::from(*byte);
        hash = hash.wrapping_mul(0x100000001b3);
    }
    hash
}

/// 16 lowercase hex characters of FNV-1a 64 over the config directory made
/// absolute, lowercased, with trailing `\` and `/` removed. The same directory
/// maps to the same key however it is spelled.
pub fn config_dir_key(config_dir: &Path) -> String {
    let absolute = std::path::absolute(config_dir).unwrap_or_else(|_| config_dir.to_path_buf());
    let normalized = absolute.to_string_lossy().to_lowercase();
    let normalized = normalized.trim_end_matches(['\\', '/']);
    format!("{:016x}", fnv1a64(normalized))
}

/// The control pipe name for a config directory. A non-empty `env_override`
/// (the value of [`PIPE_ENV`]) wins, but only if it passes
/// [`validate_pipe_name`]; an invalid override is an error rather than a
/// silent fallback, so a typo cannot make a client talk to the wrong host.
pub fn pipe_name(dir: &ConfigDir, env_override: Option<&str>) -> Result<String, String> {
    match env_override {
        Some(name) if !name.is_empty() => {
            validate_pipe_name(name).map_err(|e| format!("{PIPE_ENV}: {e}"))?;
            Ok(name.to_string())
        }
        _ => Ok(format!("{PIPE_PREFIX}{}", config_dir_key(dir.path()))),
    }
}

/// `\\.\pipe\` (ASCII case-insensitive) followed by a non-empty name without
/// `\`, at most 256 UTF-16 units in total (`CreateNamedPipe`'s limit). The
/// forward-slash form that Git Bash can produce is rejected too.
pub fn validate_pipe_name(name: &str) -> Result<(), String> {
    const NAMESPACE: &str = r"\\.\pipe\";
    let bytes = name.as_bytes();
    if bytes.len() < NAMESPACE.len()
        || !bytes[..NAMESPACE.len()].eq_ignore_ascii_case(NAMESPACE.as_bytes())
    {
        return Err(format!(
            r"must start with \\.\pipe\ (case-insensitive), got {name:?}"
        ));
    }
    // The prefix matched byte for byte against an all-ASCII constant, so the
    // slice starts on a char boundary.
    let rest = &name[NAMESPACE.len()..];
    if rest.is_empty() {
        return Err("pipe name is empty after the prefix".to_string());
    }
    if rest.contains('\\') {
        return Err(format!(
            r"pipe name must not contain \ after the prefix, got {name:?}"
        ));
    }
    let units = name.encode_utf16().count();
    if units > 256 {
        return Err(format!(
            "pipe name is {units} UTF-16 units long, exceeds the limit of 256"
        ));
    }
    Ok(())
}

/// One HTTP header on the wire.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Header {
    pub name: String,
    pub value: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize, Default)]
pub struct HeaderEdit {
    /// Sets or replaces the Referer header.
    #[serde(default)]
    pub referrer: Option<String>,
    #[serde(default)]
    pub clear_referrer: bool,
    #[serde(default)]
    pub set_headers: Vec<Header>,
    /// Header names, matched case-insensitively.
    #[serde(default)]
    pub remove_headers: Vec<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "op", rename_all = "snake_case")]
pub enum MoveOp {
    ToTop,
    ToBottom,
    Before { id: Uuid },
    Folder { folder: String },
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum ControlRequest {
    Ping,
    Status,
    Shutdown,
    Add {
        url: String,
        #[serde(default)]
        folder: Option<String>,
        #[serde(default)]
        referrer: Option<String>,
        #[serde(default)]
        headers: Vec<Header>,
        /// Starts the new tasks at once instead of leaving them queued.
        #[serde(default)]
        immediate: bool,
        /// Treats `[n-m]` in `url` literally instead of expanding it.
        #[serde(default)]
        no_expand: bool,
    },
    List {
        #[serde(default)]
        statuses: Vec<DownloadStatus>,
        #[serde(default)]
        folder: Option<String>,
    },
    Get {
        id: Uuid,
    },
    Start {
        id: Uuid,
    },
    Pause {
        id: Uuid,
    },
    Remove {
        id: Uuid,
    },
    StartAll {
        #[serde(default)]
        folder: Option<String>,
    },
    PauseAll {
        #[serde(default)]
        folder: Option<String>,
    },
    Modify {
        id: Uuid,
        edit: HeaderEdit,
    },
    Wait {
        id: Uuid,
        #[serde(default)]
        timeout_secs: Option<u64>,
    },
    ReloadScripts,
    SetScriptEnabled {
        name: String,
        enabled: bool,
    },
    Move {
        id: Uuid,
        op: MoveOp,
    },
    Priority {
        id: Uuid,
        priority: i32,
    },
    ConfigGet {
        key: String,
    },
    ConfigSet {
        key: String,
        value: String,
    },
}

impl ControlRequest {
    /// True if the request can change queue state; the host saves the queue
    /// after answering such a request.
    pub fn is_mutating(&self) -> bool {
        matches!(
            self,
            ControlRequest::Add { .. }
                | ControlRequest::Start { .. }
                | ControlRequest::Pause { .. }
                | ControlRequest::Remove { .. }
                | ControlRequest::StartAll { .. }
                | ControlRequest::PauseAll { .. }
                | ControlRequest::Modify { .. }
                | ControlRequest::Move { .. }
                | ControlRequest::Priority { .. }
        )
    }

    /// True if the request's only effect is its reply, so the host may drop
    /// it when the client disconnects.
    pub fn cancel_on_disconnect(&self) -> bool {
        matches!(self, ControlRequest::Wait { .. })
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case")]
pub enum ControlResponse {
    Pong {
        protocol: u32,
        pid: u32,
        version: String,
    },
    Status {
        status: DaemonStatus,
    },
    Ok {
        message: String,
    },
    Added {
        #[serde(default)]
        added: Vec<AddedTask>,
        #[serde(default)]
        skipped: Vec<SkippedUrl>,
    },
    Tasks {
        #[serde(default)]
        tasks: Vec<DownloadTask>,
    },
    Task {
        task: DownloadTask,
        in_history: bool,
    },
    Waited {
        outcome: WaitOutcome,
        #[serde(default)]
        task: Option<DownloadTask>,
    },
    Value {
        value: String,
    },
    Error {
        code: ControlErrorCode,
        message: String,
    },
}

/// One task created by an `add` request.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct AddedTask {
    pub id: Uuid,
    pub url: String,
    pub folder_id: String,
    pub started: bool,
    #[serde(default)]
    pub start_error: Option<String>,
}

/// A URL an `add` request did not queue.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SkippedUrl {
    pub url: String,
    /// `invalid_url` or `duplicate`.
    pub reason: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct DaemonStatus {
    pub pid: u32,
    pub version: String,
    pub protocol: u32,
    pub uptime_secs: u64,
    pub pipe_name: String,
    pub config_dir: String,
    pub scripts_active: bool,
    pub pending: usize,
    pub downloading: usize,
    pub paused: usize,
    pub error: usize,
    pub history: usize,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum WaitOutcome {
    Completed,
    Failed,
    Paused,
    Removed,
    Timeout,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ControlErrorCode {
    NotFound,
    InvalidInput,
    Unsupported,
    Internal,
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::paths::{Lookup, resolve};

    #[test]
    fn absent_fields_take_their_defaults() {
        let id = "11111111-2222-3333-4444-555555555555";
        let add: ControlRequest =
            serde_json::from_str(r#"{"type":"add","url":"https://example.com/file"}"#).unwrap();
        assert_eq!(
            add,
            ControlRequest::Add {
                url: "https://example.com/file".into(),
                folder: None,
                referrer: None,
                headers: vec![],
                immediate: false,
                no_expand: false,
            }
        );
        let list: ControlRequest = serde_json::from_str(r#"{"type":"list"}"#).unwrap();
        assert_eq!(
            list,
            ControlRequest::List {
                statuses: vec![],
                folder: None
            }
        );
        let modify: ControlRequest =
            serde_json::from_str(&format!(r#"{{"type":"modify","id":"{id}","edit":{{}}}}"#))
                .unwrap();
        assert!(
            matches!(modify, ControlRequest::Modify { edit, .. } if edit == HeaderEdit::default())
        );
        let added: ControlResponse = serde_json::from_str(r#"{"type":"added"}"#).unwrap();
        assert_eq!(
            added,
            ControlResponse::Added {
                added: vec![],
                skipped: vec![]
            }
        );
        // Unknown fields are ignored.
        let ping: ControlRequest =
            serde_json::from_str(r#"{"type":"ping","extra":[1,2]}"#).unwrap();
        assert_eq!(ping, ControlRequest::Ping);
    }

    #[test]
    fn request_wire_format() {
        let id = Uuid::nil();
        let cases = [
            (ControlRequest::Ping, r#"{"type":"ping"}"#),
            (
                ControlRequest::Add {
                    url: "u".into(),
                    folder: None,
                    referrer: None,
                    headers: vec![Header {
                        name: "X-Test".into(),
                        value: "1".into(),
                    }],
                    immediate: false,
                    no_expand: false,
                },
                r#"{"type":"add","url":"u","folder":null,"referrer":null,"headers":[{"name":"X-Test","value":"1"}],"immediate":false,"no_expand":false}"#,
            ),
            (
                ControlRequest::Move {
                    id,
                    op: MoveOp::Folder { folder: "f".into() },
                },
                r#"{"type":"move","id":"00000000-0000-0000-0000-000000000000","op":{"op":"folder","folder":"f"}}"#,
            ),
            (
                ControlRequest::Move {
                    id,
                    op: MoveOp::ToTop,
                },
                r#"{"type":"move","id":"00000000-0000-0000-0000-000000000000","op":{"op":"to_top"}}"#,
            ),
            (
                ControlRequest::Priority { id, priority: -5 },
                r#"{"type":"priority","id":"00000000-0000-0000-0000-000000000000","priority":-5}"#,
            ),
        ];
        for (req, want) in cases {
            let json = serde_json::to_string(&req).unwrap();
            assert_eq!(json, want);
            assert_eq!(serde_json::from_str::<ControlRequest>(&json).unwrap(), req);
        }
    }

    #[test]
    fn response_wire_format() {
        let cases = [
            (
                ControlResponse::Pong {
                    protocol: PROTOCOL_VERSION,
                    pid: 7,
                    version: "v".into(),
                },
                r#"{"type":"pong","protocol":1,"pid":7,"version":"v"}"#,
            ),
            (
                ControlResponse::Waited {
                    outcome: WaitOutcome::Timeout,
                    task: None,
                },
                r#"{"type":"waited","outcome":"timeout","task":null}"#,
            ),
            (
                ControlResponse::Error {
                    code: ControlErrorCode::InvalidInput,
                    message: "m".into(),
                },
                r#"{"type":"error","code":"invalid_input","message":"m"}"#,
            ),
        ];
        for (resp, want) in cases {
            assert_eq!(serde_json::to_string(&resp).unwrap(), want);
        }
    }

    #[test]
    fn bad_input_is_rejected() {
        for line in [
            r#"{"type":"bogus"}"#,
            "{}",
            "not json",
            r#"{"type":"move","id":"00000000-0000-0000-0000-000000000000","op":{"op":"sideways"}}"#,
            r#"{"type":"get","id":"not-a-uuid"}"#,
        ] {
            assert!(
                serde_json::from_str::<ControlRequest>(line).is_err(),
                "{line}"
            );
        }
        for line in [r#"{"type":"bogus"}"#, "{}", "not json"] {
            assert!(
                serde_json::from_str::<ControlResponse>(line).is_err(),
                "{line}"
            );
        }
    }

    #[test]
    fn fnv1a64_matches_reference_vectors() {
        for (input, want) in [
            ("", 0xcbf29ce484222325),
            ("a", 0xaf63dc4c8601ec8c),
            ("foobar", 0x85944171f73967e8),
        ] {
            assert_eq!(fnv1a64(input), want, "{input:?}");
        }
    }

    fn config_dir(path: &Path) -> ConfigDir {
        resolve(&Lookup {
            cli_override: Some(path),
            ..Lookup::default()
        })
        .unwrap()
    }

    #[test]
    fn pipe_name_is_derived_per_config_dir() {
        let temp = tempfile::tempdir().unwrap();
        let a = config_dir(&temp.path().join("dir-a"));
        let b = config_dir(&temp.path().join("dir-b"));

        let name = pipe_name(&a, None).unwrap();
        assert_eq!(name, pipe_name(&a, None).unwrap());
        assert_ne!(name, pipe_name(&b, None).unwrap());
        // An empty override is no override.
        assert_eq!(name, pipe_name(&a, Some("")).unwrap());
        let key = name.strip_prefix(PIPE_PREFIX).expect("prefix");
        assert_eq!(key, config_dir_key(a.path()));
        assert!(
            key.len() == 16 && key.bytes().all(|c| matches!(c, b'0'..=b'9' | b'a'..=b'f')),
            "{key}"
        );
        assert!(validate_pipe_name(&name).is_ok());
    }

    #[test]
    fn config_dir_spellings_give_one_key() {
        let temp = tempfile::tempdir().unwrap();
        let dir = temp.path().to_string_lossy().into_owned();
        let want = config_dir_key(Path::new(&dir));
        let mut spellings = vec![
            dir.to_uppercase(),
            dir.to_lowercase(),
            format!("{dir}/"),
            format!("{dir}\\"),
            format!("{dir}/\\"),
        ];
        if cfg!(windows) {
            spellings.push(dir.replace('\\', "/"));
        }
        for spelling in spellings {
            assert_eq!(config_dir_key(Path::new(&spelling)), want, "{spelling}");
        }
        // A relative spelling resolves against the working directory.
        let relative = config_dir_key(Path::new("./some/config/dir"));
        assert_eq!(relative, config_dir_key(Path::new("./SOME/CONFIG/DIR")));
        assert_eq!(relative, config_dir_key(Path::new("./some/config/dir/")));
    }

    #[test]
    fn pipe_env_override_wins_only_when_valid() {
        let temp = tempfile::tempdir().unwrap();
        let dir = config_dir(temp.path());
        let pinned = r"\\.\pipe\dwso-pinned";
        assert_eq!(pipe_name(&dir, Some(pinned)).unwrap(), pinned);

        for bad in ["//./pipe/dwso-x", "foo", r"\\.\pipe\a\b"] {
            let err = pipe_name(&dir, Some(bad)).unwrap_err();
            assert!(err.starts_with("DWSO_PIPE: "), "{err}");
        }
    }

    #[test]
    fn validate_pipe_name_accepts_and_rejects() {
        let namespace = r"\\.\pipe\";
        let limit = 256 - namespace.len();
        for ok in [
            format!("{PIPE_PREFIX}0123456789abcdef"),
            r"\\.\PIPE\x".to_string(),
            format!("{namespace}{}", "a".repeat(limit)),
        ] {
            assert!(validate_pipe_name(&ok).is_ok(), "{ok}");
        }
        for bad in [
            String::new(),
            "foo".to_string(),
            namespace.to_string(),
            r"\\.\pipe\a\b".to_string(),
            // Git Bash can mangle a `\\.\pipe\...` argument into this form.
            "//./pipe/dwso-x".to_string(),
            format!("{namespace}{}", "a".repeat(300)),
            format!("{namespace}{}", "a".repeat(limit + 1)),
            // A surrogate pair counts as two UTF-16 units.
            format!("{namespace}{}\u{1F600}", "a".repeat(limit - 1)),
        ] {
            assert!(validate_pipe_name(&bad).is_err(), "{bad}");
        }
    }
}
