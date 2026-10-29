//! Client side of the control pipe: `probe`, used by `bind` itself to tell a
//! live host apart from a stale pipe name and by CLI routing to decide remote
//! vs. standalone, and `send`, used by CLI routing to carry out a routed
//! request. `send` runs the same owner check as `probe`: right after opening
//! the pipe and before its first write, returning an error on an untrusted
//! owner so the caller exits 5. An open that fails with access denied (os
//! error 5) gets its own message, because both an elevation mismatch and
//! another user's pipe fail there (default DACLs), before the owner check
//! ever runs.
//!
//! The pipe exists only on Windows; elsewhere `probe` reports `NotRunning`
//! and `send` fails.

/// The error of `send` when the pipe does not exist, i.e. no host serves this
/// name. A caller tells it apart from other failures with `Error::is`.
#[derive(Debug, thiserror::Error)]
#[error("failed to open control pipe: {0}")]
pub struct PipeNotFound(#[source] pub std::io::Error);

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum DaemonProbe {
    Running { pid: u32, protocol: u32 },
    NotRunning,
    Unreachable(String),
}

#[cfg(windows)]
pub use imp::{probe, send};

#[cfg(windows)]
mod imp {
    use std::time::{Duration, Instant};

    use tokio::io::{AsyncBufReadExt, AsyncReadExt, AsyncWriteExt, BufReader};
    use tokio::net::windows::named_pipe::{ClientOptions, NamedPipeClient};

    use super::{DaemonProbe, PipeNotFound};
    use crate::ipc::owner;
    use crate::ipc::protocol::{
        ControlRequest, ControlResponse, PROTOCOL_VERSION, validate_pipe_name,
    };

    /// `ERROR_PIPE_BUSY`: every instance is currently connected to another client.
    const ERROR_PIPE_BUSY: i32 = 231;
    /// Windows `ERROR_ACCESS_DENIED`.
    pub(super) const ERROR_ACCESS_DENIED: i32 = 5;
    /// How long a client retries a busy pipe before giving up.
    const PIPE_BUSY_RETRY_BUDGET: Duration = Duration::from_secs(2);
    const PIPE_BUSY_RETRY_INTERVAL: Duration = Duration::from_millis(50);
    /// Bounds the ping/pong round trip once connected.
    const PING_TIMEOUT: Duration = Duration::from_secs(2);
    /// A `Pong` reply is tiny; this only guards against a misbehaving peer.
    const MAX_PROBE_RESPONSE_BYTES: u64 = 64 * 1024;
    /// Caps a single `send` response line; larger than the probe cap because a
    /// `Tasks` response can carry many tasks.
    const MAX_SEND_RESPONSE_BYTES: u64 = 16 * 1024 * 1024;

    /// Maps an access-denied open to a message naming both likely causes: the
    /// default pipe DACL gives other users read-only access, and an elevated
    /// server's DACL denies a non-elevated caller. Other open errors are
    /// reported as-is by the caller.
    pub(super) fn open_access_denied_message(e: &std::io::Error) -> Option<String> {
        (e.raw_os_error() == Some(ERROR_ACCESS_DENIED)).then(|| {
            "access denied opening the control pipe (it is held by another user, or the host is running elevated while this command is not)"
                .to_string()
        })
    }

    /// Tells an actively serving host from an absent or unresponsive one by
    /// opening the pipe and requiring a valid `Ping`/`Pong` round trip; a pipe
    /// name that exists but never answers is `Unreachable`, not `Running`.
    pub async fn probe(pipe_name: &str) -> DaemonProbe {
        if let Err(reason) = validate_pipe_name(pipe_name) {
            return DaemonProbe::Unreachable(format!("invalid pipe name: {reason}"));
        }
        let deadline = Instant::now() + PIPE_BUSY_RETRY_BUDGET;
        let client = loop {
            match ClientOptions::new().open(pipe_name) {
                Ok(c) => break c,
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                    return DaemonProbe::NotRunning;
                }
                Err(e) if e.raw_os_error() == Some(ERROR_PIPE_BUSY) => {
                    if Instant::now() >= deadline {
                        return DaemonProbe::Unreachable("pipe busy".to_string());
                    }
                    tokio::time::sleep(PIPE_BUSY_RETRY_INTERVAL).await;
                }
                Err(e) => {
                    return DaemonProbe::Unreachable(
                        open_access_denied_message(&e)
                            .unwrap_or_else(|| format!("failed to open pipe: {e}")),
                    );
                }
            }
        };

        if let Err(msg) = owner::check_server_owner(&client, pipe_name) {
            return DaemonProbe::Unreachable(msg);
        }

        match tokio::time::timeout(PING_TIMEOUT, ping(client)).await {
            Ok(Ok(ControlResponse::Pong { protocol, pid, .. })) => {
                if protocol != PROTOCOL_VERSION {
                    DaemonProbe::Unreachable(format!(
                        "protocol mismatch: host speaks {protocol}, client speaks {PROTOCOL_VERSION}"
                    ))
                } else {
                    DaemonProbe::Running { pid, protocol }
                }
            }
            Ok(Ok(other)) => {
                DaemonProbe::Unreachable(format!("unexpected reply to ping: {other:?}"))
            }
            Ok(Err(e)) => DaemonProbe::Unreachable(e.to_string()),
            Err(_) => DaemonProbe::Unreachable("ping timed out".to_string()),
        }
    }

    async fn ping(mut client: NamedPipeClient) -> std::io::Result<ControlResponse> {
        let mut line =
            serde_json::to_string(&ControlRequest::Ping).map_err(std::io::Error::other)?;
        line.push('\n');
        client.write_all(line.as_bytes()).await?;
        client.flush().await?;

        let mut reader = BufReader::new(client);
        let mut buf = Vec::new();
        let n = (&mut reader)
            .take(MAX_PROBE_RESPONSE_BYTES)
            .read_until(b'\n', &mut buf)
            .await?;
        if n == 0 {
            return Err(std::io::Error::new(
                std::io::ErrorKind::UnexpectedEof,
                "pipe closed before responding to ping",
            ));
        }
        serde_json::from_str(String::from_utf8_lossy(&buf).trim()).map_err(std::io::Error::other)
    }

    /// Opens a fresh connection, runs the owner check, sends one request line,
    /// and reads one response line. Every call opens its own connection: the
    /// accept loop always keeps a spare instance available, so holding a
    /// connection across CLI commands gains nothing, and this keeps the
    /// function stateless. `timeout = None` waits without a limit; routing
    /// decides how long to wait per request.
    pub async fn send(
        pipe_name: &str,
        req: &ControlRequest,
        timeout: Option<Duration>,
    ) -> anyhow::Result<ControlResponse> {
        let client = open_for_send(pipe_name).await?;

        if let Err(msg) = owner::check_server_owner(&client, pipe_name) {
            return Err(anyhow::anyhow!(msg));
        }

        let round_trip = send_request(client, req);
        match timeout {
            Some(d) => tokio::time::timeout(d, round_trip)
                .await
                .map_err(|_| anyhow::anyhow!("control pipe request timed out"))?,
            None => round_trip.await,
        }
    }

    async fn open_for_send(pipe_name: &str) -> anyhow::Result<NamedPipeClient> {
        if let Err(reason) = validate_pipe_name(pipe_name) {
            return Err(anyhow::anyhow!("invalid pipe name: {reason}"));
        }
        let deadline = Instant::now() + PIPE_BUSY_RETRY_BUDGET;
        loop {
            match ClientOptions::new().open(pipe_name) {
                Ok(c) => return Ok(c),
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                    return Err(PipeNotFound(e).into());
                }
                Err(e) if e.raw_os_error() == Some(ERROR_PIPE_BUSY) => {
                    if Instant::now() >= deadline {
                        return Err(anyhow::anyhow!("control pipe busy"));
                    }
                    tokio::time::sleep(PIPE_BUSY_RETRY_INTERVAL).await;
                }
                Err(e) => {
                    return Err(anyhow::anyhow!(
                        open_access_denied_message(&e)
                            .unwrap_or_else(|| format!("failed to open control pipe: {e}"))
                    ));
                }
            }
        }
    }

    async fn send_request(
        mut client: NamedPipeClient,
        req: &ControlRequest,
    ) -> anyhow::Result<ControlResponse> {
        let mut line = serde_json::to_string(req)?;
        line.push('\n');
        client.write_all(line.as_bytes()).await?;
        client.flush().await?;

        let mut reader = BufReader::new(client);
        let mut buf = Vec::new();
        let n = (&mut reader)
            .take(MAX_SEND_RESPONSE_BYTES)
            .read_until(b'\n', &mut buf)
            .await?;
        if n == 0 {
            return Err(anyhow::anyhow!("control pipe closed before responding"));
        }
        if !buf.ends_with(b"\n") {
            return if n as u64 == MAX_SEND_RESPONSE_BYTES {
                Err(anyhow::anyhow!("host response exceeds 16 MiB"))
            } else {
                Err(anyhow::anyhow!("control pipe closed mid-response"))
            };
        }
        let resp: ControlResponse = serde_json::from_str(String::from_utf8_lossy(&buf).trim())?;
        Ok(resp)
    }
}

/// No host can exist without named pipes, so there is nothing to probe.
#[cfg(not(windows))]
pub async fn probe(_pipe_name: &str) -> DaemonProbe {
    DaemonProbe::NotRunning
}

#[cfg(not(windows))]
pub async fn send(
    _pipe_name: &str,
    _req: &super::protocol::ControlRequest,
    _timeout: Option<std::time::Duration>,
) -> anyhow::Result<super::protocol::ControlResponse> {
    Err(anyhow::anyhow!("the control pipe requires Windows"))
}

#[cfg(all(test, windows))]
mod tests {
    use super::imp::{ERROR_ACCESS_DENIED, open_access_denied_message};

    #[test]
    fn open_access_denied_message_mentions_elevation() {
        let e = std::io::Error::from_raw_os_error(ERROR_ACCESS_DENIED);
        let msg = open_access_denied_message(&e).expect("os error 5 should map to a message");
        assert!(
            msg.contains("elevated"),
            "message should mention elevation: {msg}"
        );

        // Other open errors are reported by the caller as they are.
        let other = std::io::Error::from_raw_os_error(2); // ERROR_FILE_NOT_FOUND
        assert_eq!(open_access_denied_message(&other), None);
    }
}
