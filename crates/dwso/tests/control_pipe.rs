#![cfg(windows)]
//! Control pipe transport over real named pipes: bind, serve, probe, framing.
//!
//! Every pipe name is unique (`TestEnv`), so a parallel run or a host running
//! on this machine cannot collide with these tests. Every wait is bounded by
//! `TEST_TIMEOUT`, so a server bug fails a test instead of hanging it.

mod common;

use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Duration;

use common::TestEnv;
use dwso::ipc::client::{self, DaemonProbe};
use dwso::ipc::owner;
use dwso::ipc::protocol::{
    ControlErrorCode, ControlRequest, ControlResponse, MAX_REQUEST_BYTES, PROTOCOL_VERSION,
};
use dwso::ipc::server::{self, BindError, ControlHandler};
use futures_util::FutureExt;
use futures_util::future::BoxFuture;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::net::windows::named_pipe::{ClientOptions, NamedPipeClient, ServerOptions};
use tokio::sync::Notify;

const TEST_TIMEOUT: Duration = Duration::from_secs(5);
/// ERROR_PIPE_BUSY
const PIPE_BUSY: i32 = 231;

/// Fires `notify_one` on the wrapped `Notify` when dropped, so a test can tell
/// when a pending future was actually cancelled, not just that the connection
/// loop moved on.
struct NotifyOnDrop<'a>(&'a Notify);

impl Drop for NotifyOnDrop<'_> {
    fn drop(&mut self) {
        self.0.notify_one();
    }
}

/// Transport-only handler: no `AppState` or `DownloadManager` behind it.
struct TestHandler {
    after_response_started: Notify,
    after_response_finished: Notify,
    after_response_count: AtomicUsize,
    /// `after_response` waits for this before it finishes, so a test can read
    /// the reply while the hook is still pending.
    release_after_response: Notify,
    /// Notified once the `Wait` arm starts running, so a test can disconnect
    /// only after the server entered the pending future.
    wait_started: Notify,
    /// Notified when the `Wait` arm's future is dropped (cancelled).
    wait_dropped: Notify,
}

impl TestHandler {
    fn new() -> Arc<Self> {
        Arc::new(Self {
            after_response_started: Notify::new(),
            after_response_finished: Notify::new(),
            after_response_count: AtomicUsize::new(0),
            release_after_response: Notify::new(),
            wait_started: Notify::new(),
            wait_dropped: Notify::new(),
        })
    }
}

impl ControlHandler for TestHandler {
    fn handle(&self, req: ControlRequest) -> BoxFuture<'_, ControlResponse> {
        async move {
            match req {
                ControlRequest::Ping => ControlResponse::Pong {
                    protocol: PROTOCOL_VERSION,
                    pid: std::process::id(),
                    version: "test".to_string(),
                },
                ControlRequest::Shutdown => ControlResponse::Ok {
                    message: "bye".to_string(),
                },
                ControlRequest::Wait { .. } => {
                    self.wait_started.notify_one();
                    let _guard = NotifyOnDrop(&self.wait_dropped);
                    // Never resolves on its own; only cancellation (dropping
                    // this future) ends it, which is what the test exercises.
                    std::future::pending::<()>().await;
                    unreachable!("wait future must be cancelled, not resolved");
                }
                _ => ControlResponse::Error {
                    code: ControlErrorCode::Unsupported,
                    message: "not handled by the test handler".to_string(),
                },
            }
        }
        .boxed()
    }

    fn after_response(&self, req: &ControlRequest, _resp: &ControlResponse) -> BoxFuture<'_, ()> {
        let hold = matches!(req, ControlRequest::Shutdown);
        async move {
            self.after_response_started.notify_one();
            // Only `Shutdown` is released by the test; `Ping` hooks in other
            // tests are never waited on, so they must not block the server.
            if hold {
                self.release_after_response.notified().await;
            }
            self.after_response_count.fetch_add(1, Ordering::SeqCst);
            self.after_response_finished.notify_one();
        }
        .boxed()
    }
}

/// Binds `env.pipe` and serves it with a fresh handler.
async fn start_server(env: &TestEnv) -> (Arc<TestHandler>, tokio::task::JoinHandle<()>) {
    let bound = server::bind(&env.pipe).await.expect("bind");
    let handler = TestHandler::new();
    let serve = server::serve(bound, handler.clone());
    (handler, serve)
}

async fn open_client(pipe_name: &str) -> NamedPipeClient {
    tokio::time::timeout(TEST_TIMEOUT, async {
        loop {
            match ClientOptions::new().open(pipe_name) {
                Ok(c) => break c,
                Err(e) if e.raw_os_error() == Some(PIPE_BUSY) => {
                    tokio::time::sleep(Duration::from_millis(20)).await;
                }
                Err(e) => panic!("failed to open {pipe_name}: {e}"),
            }
        }
    })
    .await
    .expect("open timed out")
}

async fn read_response<R: tokio::io::AsyncBufRead + Unpin>(reader: &mut R) -> ControlResponse {
    let mut buf = String::new();
    tokio::time::timeout(TEST_TIMEOUT, reader.read_line(&mut buf))
        .await
        .expect("reply timed out")
        .expect("read reply");
    serde_json::from_str(buf.trim()).unwrap_or_else(|e| panic!("reply {buf:?} is not JSON: {e}"))
}

#[tokio::test]
async fn ping_and_probe() {
    let env = TestEnv::new();
    let (_handler, _serve) = start_server(&env).await;

    let (reader, mut writer) = tokio::io::split(open_client(&env.pipe).await);
    let mut reader = BufReader::new(reader);
    writer.write_all(b"{\"type\":\"ping\"}\n").await.unwrap();
    match read_response(&mut reader).await {
        ControlResponse::Pong { protocol, pid, .. } => {
            assert_eq!(protocol, PROTOCOL_VERSION);
            assert_eq!(pid, std::process::id());
        }
        other => panic!("expected pong, got {other:?}"),
    }

    let running = tokio::time::timeout(TEST_TIMEOUT, client::probe(&env.pipe))
        .await
        .expect("probe timed out");
    assert_eq!(
        running,
        DaemonProbe::Running {
            pid: std::process::id(),
            protocol: PROTOCOL_VERSION
        }
    );

    let unused = TestEnv::new();
    let not_running = tokio::time::timeout(TEST_TIMEOUT, client::probe(&unused.pipe))
        .await
        .expect("probe timed out");
    assert_eq!(not_running, DaemonProbe::NotRunning);
}

#[tokio::test]
async fn send_round_trips_a_request() {
    let env = TestEnv::new();
    let (_handler, _serve) = start_server(&env).await;

    let reply = client::send(&env.pipe, &ControlRequest::Ping, Some(TEST_TIMEOUT))
        .await
        .expect("send");
    assert!(matches!(reply, ControlResponse::Pong { .. }));

    let reply = client::send(&env.pipe, &ControlRequest::Status, Some(TEST_TIMEOUT))
        .await
        .expect("send");
    assert!(matches!(
        reply,
        ControlResponse::Error {
            code: ControlErrorCode::Unsupported,
            ..
        }
    ));
}

#[tokio::test]
async fn second_bind_reports_already_running_with_pid() {
    let env = TestEnv::new();
    let (_handler, _serve) = start_server(&env).await;

    let err = tokio::time::timeout(TEST_TIMEOUT, server::bind(&env.pipe))
        .await
        .expect("second bind timed out")
        .expect_err("second bind should fail while the first is serving");
    match err {
        BindError::AlreadyRunning { pid: Some(pid) } => assert_eq!(pid, std::process::id()),
        other => panic!("expected AlreadyRunning with a pid, got {other:?}"),
    }
}

#[tokio::test]
async fn bind_reports_already_running_for_non_responding_holder() {
    let env = TestEnv::new();
    // A raw instance that holds the name but is never served: nothing calls
    // `connect()` or reads from it, so a probe's ping can open the pipe but
    // never gets a reply. `bind` must treat this as AlreadyRunning with an
    // unknown pid, not free the name for its own first instance.
    let _holder = ServerOptions::new()
        .first_pipe_instance(true)
        .create(&env.pipe)
        .expect("create raw pipe instance");

    // Expected latency is the probe's 2 s ping timeout plus bind's 200 ms
    // retry delay; the bound only guards against a real hang.
    let err = tokio::time::timeout(Duration::from_secs(10), server::bind(&env.pipe))
        .await
        .expect("bind timed out")
        .expect_err("bind should fail while the raw instance holds the name");
    match err {
        BindError::AlreadyRunning { pid: None } => {}
        other => panic!("expected AlreadyRunning with no pid, got {other:?}"),
    }
}

#[tokio::test]
async fn bind_and_probe_reject_invalid_names() {
    let start = std::time::Instant::now();
    let err = tokio::time::timeout(TEST_TIMEOUT, server::bind("not-a-pipe-name"))
        .await
        .expect("bind timed out")
        .expect_err("bind should reject an invalid pipe name");
    assert!(
        start.elapsed() < Duration::from_secs(1),
        "bind should fail without probing or retrying"
    );
    assert!(matches!(err, BindError::InvalidName(_)), "got {err:?}");

    let result = tokio::time::timeout(TEST_TIMEOUT, client::probe("not-a-pipe-name"))
        .await
        .expect("probe timed out");
    match result {
        DaemonProbe::Unreachable(msg) => {
            assert!(
                msg.contains("invalid pipe name"),
                "unexpected message: {msg}"
            )
        }
        other => panic!("expected Unreachable, got {other:?}"),
    }

    let err = client::send("not-a-pipe-name", &ControlRequest::Ping, Some(TEST_TIMEOUT))
        .await
        .expect_err("send should reject an invalid pipe name");
    assert!(err.to_string().contains("invalid pipe name"), "got {err}");
}

#[tokio::test]
async fn invalid_json_gets_error_and_connection_stays_usable() {
    let env = TestEnv::new();
    let (_handler, _serve) = start_server(&env).await;

    let (reader, mut writer) = tokio::io::split(open_client(&env.pipe).await);
    let mut reader = BufReader::new(reader);

    writer.write_all(b"not json\n").await.unwrap();
    match read_response(&mut reader).await {
        ControlResponse::Error {
            code: ControlErrorCode::InvalidInput,
            ..
        } => {}
        other => panic!("expected Error(InvalidInput), got {other:?}"),
    }

    // The same connection still serves requests, including blank lines
    // between them.
    writer.write_all(b"\n{\"type\":\"ping\"}\n").await.unwrap();
    assert!(matches!(
        read_response(&mut reader).await,
        ControlResponse::Pong { .. }
    ));
    writer.write_all(b"{\"type\":\"ping\"}\n").await.unwrap();
    assert!(matches!(
        read_response(&mut reader).await,
        ControlResponse::Pong { .. }
    ));
}

#[tokio::test]
async fn after_response_runs_after_the_reply_is_written() {
    let env = TestEnv::new();
    let (handler, _serve) = start_server(&env).await;

    let (reader, mut writer) = tokio::io::split(open_client(&env.pipe).await);
    let mut reader = BufReader::new(reader);
    writer
        .write_all(b"{\"type\":\"shutdown\"}\n")
        .await
        .unwrap();

    // The hook is held back, so receiving the reply proves the server wrote
    // it before running (and finishing) the hook.
    assert!(matches!(
        read_response(&mut reader).await,
        ControlResponse::Ok { .. }
    ));
    tokio::time::timeout(TEST_TIMEOUT, handler.after_response_started.notified())
        .await
        .expect("after_response did not start");
    assert_eq!(handler.after_response_count.load(Ordering::SeqCst), 0);

    handler.release_after_response.notify_one();
    tokio::time::timeout(TEST_TIMEOUT, handler.after_response_finished.notified())
        .await
        .expect("after_response did not finish");
    assert_eq!(handler.after_response_count.load(Ordering::SeqCst), 1);
}

#[tokio::test]
async fn owner_check_passes_for_same_user() {
    let env = TestEnv::new();
    let (_handler, _serve) = start_server(&env).await;

    let client = open_client(&env.pipe).await;
    // This process both created the pipe and opened this client handle, so
    // the pipe's owner SID is its own TokenUser SID and the check must pass.
    owner::check_server_owner(&client, &env.pipe)
        .expect("server owner check should pass for same user");
}

#[tokio::test]
async fn abandoned_wait_is_cancelled_on_client_disconnect() {
    let env = TestEnv::new();
    let (handler, _serve) = start_server(&env).await;

    let mut client = open_client(&env.pipe).await;
    let req = ControlRequest::Wait {
        id: uuid::Uuid::nil(),
        timeout_secs: None,
    };
    let mut line = serde_json::to_string(&req).unwrap();
    line.push('\n');
    client.write_all(line.as_bytes()).await.unwrap();
    client.flush().await.unwrap();

    tokio::time::timeout(TEST_TIMEOUT, handler.wait_started.notified())
        .await
        .expect("wait did not start in time");

    // Drop the client without reading a reply, as Ctrl+C does. The server
    // must observe EOF and cancel the pending wait instead of hanging on it.
    drop(client);

    tokio::time::timeout(TEST_TIMEOUT, handler.wait_dropped.notified())
        .await
        .expect("abandoned wait was not cancelled");

    // No reply was written, so no hook runs either.
    assert_eq!(handler.after_response_count.load(Ordering::SeqCst), 0);
}

#[tokio::test]
async fn oversized_line_closes_the_connection() {
    let env = TestEnv::new();
    let (_handler, _serve) = start_server(&env).await;

    let (mut reader, mut writer) = {
        let (r, w) = tokio::io::split(open_client(&env.pipe).await);
        (BufReader::new(r), w)
    };
    // 70 KiB of padding in one line. The server stops reading and closes, so
    // the write can fail or block until then; only the close matters.
    let line = format!(
        "{{\"type\":\"ping\",\"pad\":\"{}\"}}\n",
        "x".repeat(70 * 1024)
    );
    let writer_task = tokio::spawn(async move {
        let _ = writer.write_all(line.as_bytes()).await;
        let _ = writer.flush().await;
        writer
    });

    let mut buf = String::new();
    let read = tokio::time::timeout(TEST_TIMEOUT, reader.read_line(&mut buf))
        .await
        .expect("connection was not closed");
    assert!(
        !matches!(read, Ok(n) if n > 0),
        "the server answered an oversized line: {buf:?}"
    );
    writer_task.abort();

    // The server still serves new connections.
    let reply = client::send(&env.pipe, &ControlRequest::Ping, Some(TEST_TIMEOUT))
        .await
        .expect("send after an oversized line");
    assert!(matches!(reply, ControlResponse::Pong { .. }));
}

#[tokio::test]
async fn line_of_exactly_the_cap_is_served() {
    let env = TestEnv::new();
    let (_handler, _serve) = start_server(&env).await;

    let (reader, mut writer) = tokio::io::split(open_client(&env.pipe).await);
    let mut reader = BufReader::new(reader);
    let request = r#"{"type":"ping"}"#;
    let mut line = request.to_string();
    line.push_str(&" ".repeat(MAX_REQUEST_BYTES - request.len()));
    line.push('\n');
    let writer_task = tokio::spawn(async move {
        let _ = writer.write_all(line.as_bytes()).await;
        let _ = writer.flush().await;
        writer
    });

    assert!(matches!(
        read_response(&mut reader).await,
        ControlResponse::Pong { .. }
    ));
    drop(writer_task.await);
}
