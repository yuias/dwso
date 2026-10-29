//! Chrome Native Messaging host that hands URLs from the browser extension to a
//! running dwso.
//!
//! Wire protocol on stdio (Chrome Native Messaging): a 4-byte little-endian
//! length followed by that many bytes of UTF-8 JSON. Each request is forwarded
//! to the control pipe of the default config directory and answered with one
//! frame. The host runs until stdin reaches EOF, so it works with both
//! `sendNativeMessage` (one shot) and `connectNative` (persistent port).
//!
//! Nothing but frames may be written to stdout; diagnostics go to stderr.

use std::io::{self, Read, Write};
use std::time::Duration;

use dwso::ipc::client::{self, PipeNotFound};
use dwso::ipc::protocol::{
    ControlRequest, ControlResponse, PIPE_ENV, pipe_name, validate_pipe_name,
};
use dwso::paths::{self, Lookup};
use serde::{Deserialize, Serialize};

/// Largest accepted request frame. Chrome limits what a host sends to the
/// browser to 1 MiB; the inbound side gets headroom.
const MAX_INBOUND: usize = 4 * 1024 * 1024;
/// Enables the `pipe` field of a request. The field comes from
/// extension-supplied JSON, so honouring it by default would let a compromised
/// extension aim requests at arbitrary local named pipes.
const ENV_ALLOW_PIPE_OVERRIDE: &str = "DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE";
/// Bounds the exchange with the host for one request.
const SEND_TIMEOUT: Duration = Duration::from_secs(30);

/// An inbound message. `pipe` is only honoured with [`ENV_ALLOW_PIPE_OVERRIDE`].
#[derive(Deserialize)]
struct Request {
    #[serde(default, rename = "type")]
    kind: String,
    url: Option<String>,
    pipe: Option<String>,
}

/// An outbound message.
#[derive(Debug, PartialEq, Serialize)]
struct Response {
    #[serde(rename = "type")]
    kind: &'static str,
    #[serde(skip_serializing_if = "String::is_empty")]
    message: String,
}

impl Response {
    fn ok(message: String) -> Self {
        Self {
            kind: "ok",
            message,
        }
    }

    fn pong() -> Self {
        Self {
            kind: "pong",
            message: String::new(),
        }
    }

    fn error(message: impl Into<String>) -> Self {
        Self {
            kind: "error",
            message: message.into(),
        }
    }
}

/// Turns requests into control-pipe exchanges. Both fields are plain values so
/// tests need not touch the process environment.
struct Bridge {
    /// The control pipe of the default config directory, or why it could not
    /// be determined.
    default_pipe: Result<String, String>,
    /// Whether a request's `pipe` field is honoured.
    allow_override: bool,
}

impl Bridge {
    fn from_process() -> Self {
        let default_pipe = paths::resolve(&Lookup::from_process(None))
            .map_err(|e| format!("{e:#}"))
            .and_then(|dir| pipe_name(&dir, std::env::var(PIPE_ENV).ok().as_deref()));
        Self {
            default_pipe,
            allow_override: std::env::var_os(ENV_ALLOW_PIPE_OVERRIDE).is_some(),
        }
    }

    /// Parses one payload, forwards it to the host, and translates the reply.
    async fn handle(&self, payload: &[u8]) -> Response {
        let req: Request = match serde_json::from_slice(payload) {
            Ok(req) => req,
            Err(e) => return Response::error(format!("invalid request: {e}")),
        };
        let (ctrl, url) = match (req.kind.as_str(), req.url) {
            ("add_url", Some(url)) => (
                ControlRequest::Add {
                    url: url.clone(),
                    folder: None,
                    referrer: None,
                    headers: Vec::new(),
                    immediate: false,
                    no_expand: false,
                },
                Some(url),
            ),
            ("add_url", None) => {
                return Response::error("invalid request: missing field `url`");
            }
            ("ping", _) => (ControlRequest::Ping, None),
            (other, _) => {
                return Response::error(format!("invalid request: unknown variant `{other}`"));
            }
        };

        let pipe = match self.resolve_pipe(req.pipe) {
            Ok(pipe) => pipe,
            Err(message) => return Response::error(message),
        };
        match client::send(&pipe, &ctrl, Some(SEND_TIMEOUT)).await {
            Ok(resp) => reply_to_response(resp, url.as_deref()),
            Err(e) if e.is::<PipeNotFound>() => Response::error("dwso is not running"),
            Err(e) => Response::error(format!("{e:#}")),
        }
    }

    /// The pipe a request goes to: the requested one if the override is
    /// enabled, the default one otherwise.
    fn resolve_pipe(&self, requested: Option<String>) -> Result<String, String> {
        if let Some(requested) = requested {
            if self.allow_override {
                validate_pipe_name(&requested)
                    .map_err(|e| format!("invalid pipe override: {e}"))?;
                return Ok(requested);
            }
            eprintln!(
                "dwso-bridge: ignoring 'pipe' override (allowed only with {ENV_ALLOW_PIPE_OVERRIDE} set)"
            );
        }
        self.default_pipe.clone()
    }
}

/// Translates a host reply. `url` is the URL of an `add_url` request, which an
/// `added` reply is answered with instead of the host's (possibly expanded)
/// URLs.
fn reply_to_response(resp: ControlResponse, url: Option<&str>) -> Response {
    match (resp, url) {
        (ControlResponse::Pong { .. }, _) => Response::pong(),
        (ControlResponse::Ok { message }, _) => Response::ok(message),
        (ControlResponse::Error { message, .. }, _) => Response::error(message),
        (ControlResponse::Added { added, skipped }, Some(url)) => {
            if !added.is_empty() {
                Response::ok(format!("URL queued: {url}"))
            } else if let Some(skipped) = skipped.first() {
                Response::error(format!("URL not queued: {}", skipped.reason))
            } else {
                Response::error("URL not queued")
            }
        }
        (other, _) => {
            let kind = match other {
                ControlResponse::Pong { .. } => "pong",
                ControlResponse::Status { .. } => "status",
                ControlResponse::Ok { .. } => "ok",
                ControlResponse::Added { .. } => "added",
                ControlResponse::Tasks { .. } => "tasks",
                ControlResponse::Task { .. } => "task",
                ControlResponse::Waited { .. } => "waited",
                ControlResponse::Value { .. } => "value",
                ControlResponse::Error { .. } => "error",
            };
            Response::error(format!("unexpected reply from dwso: {kind}"))
        }
    }
}

/// Answers frames from `input` on `output` until `input` reaches EOF between
/// frames. A frame that cannot be read gets one error response (best effort)
/// and ends the loop with its error.
///
/// The reads block the runtime thread; nothing else runs on it between two
/// requests, so waiting for Chrome's next frame costs nothing.
async fn serve(input: &mut impl Read, output: &mut impl Write, bridge: &Bridge) -> io::Result<()> {
    loop {
        let payload = match read_frame(input) {
            Ok(Some(payload)) => payload,
            Ok(None) => return Ok(()),
            Err(e) => {
                let _ = write_frame(output, &Response::error(format!("bridge: read error: {e}")));
                return Err(e);
            }
        };
        write_frame(output, &bridge.handle(&payload).await)?;
    }
}

/// Reads one frame. `None` means the stream ended before the first byte of a
/// frame; a stream that ends inside a frame is `UnexpectedEof`.
fn read_frame(input: &mut impl Read) -> io::Result<Option<Vec<u8>>> {
    let mut head = [0u8; 4];
    match input.read_exact(&mut head[..1]) {
        Ok(()) => {}
        Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => return Ok(None),
        Err(e) => return Err(e),
    }
    input.read_exact(&mut head[1..])?;
    let len = u32::from_le_bytes(head) as usize;
    if len > MAX_INBOUND {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            format!("inbound message too large: {len} bytes"),
        ));
    }
    let mut payload = vec![0u8; len];
    input.read_exact(&mut payload)?;
    Ok(Some(payload))
}

/// Writes `response` as one frame, in one write so a failure cannot split the
/// length from the payload.
fn write_frame(output: &mut impl Write, response: &Response) -> io::Result<()> {
    let payload = serde_json::to_vec(response).map_err(io::Error::other)?;
    let len = u32::try_from(payload.len())
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidData, "payload too large"))?;
    let mut frame = Vec::with_capacity(4 + payload.len());
    frame.extend_from_slice(&len.to_le_bytes());
    frame.extend_from_slice(&payload);
    output.write_all(&frame)?;
    output.flush()
}

fn main() {
    let runtime = match tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()
    {
        Ok(runtime) => runtime,
        Err(e) => {
            eprintln!("dwso-bridge: start runtime: {e}");
            std::process::exit(1);
        }
    };
    let bridge = Bridge::from_process();
    let result = runtime.block_on(serve(
        &mut io::stdin().lock(),
        &mut io::stdout().lock(),
        &bridge,
    ));
    if let Err(e) = result {
        eprintln!("dwso-bridge: {e}");
        std::process::exit(1);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn frame(payload: &str) -> Vec<u8> {
        let mut out = (payload.len() as u32).to_le_bytes().to_vec();
        out.extend_from_slice(payload.as_bytes());
        out
    }

    /// The JSON payloads of the frames in `out`.
    fn replies(out: &[u8]) -> Vec<String> {
        let mut input = out;
        std::iter::from_fn(|| read_frame(&mut input).expect("reply frame"))
            .map(|payload| String::from_utf8(payload).expect("utf-8 reply"))
            .collect()
    }

    fn bridge(default_pipe: &str, allow_override: bool) -> Bridge {
        Bridge {
            default_pipe: Ok(default_pipe.to_string()),
            allow_override,
        }
    }

    fn unique_pipe() -> String {
        format!(r"\\.\pipe\dwso-test-{}", uuid::Uuid::new_v4())
    }

    #[test]
    fn frames_round_trip_and_eof_is_told_from_truncation() {
        let mut buf = Vec::new();
        write_frame(&mut buf, &Response::ok("héllo".to_string())).unwrap();
        assert_eq!(
            u32::from_le_bytes(buf[..4].try_into().unwrap()) as usize,
            buf.len() - 4
        );
        assert_eq!(replies(&buf), [r#"{"type":"ok","message":"héllo"}"#]);

        let mut buf = Vec::new();
        write_frame(&mut buf, &Response::pong()).unwrap();
        assert_eq!(replies(&buf), [r#"{"type":"pong"}"#]);

        // Clean EOF only before the first byte of a frame.
        assert!(read_frame(&mut &[][..]).unwrap().is_none());
        for truncated in [&[5u8, 0][..], &[10, 0, 0, 0, b'{', b'}'][..]] {
            let err = read_frame(&mut &truncated[..]).unwrap_err();
            assert_eq!(err.kind(), io::ErrorKind::UnexpectedEof, "{truncated:?}");
        }
    }

    #[tokio::test]
    async fn serve_answers_each_frame_until_eof_and_rejects_an_over_cap_frame() {
        // No host: a request that is parsed reaches the missing pipe.
        let bridge = bridge(&unique_pipe(), false);

        let mut input = frame(r#"{"type":"ping"}"#);
        input.extend(frame(r#"{"type":"add_url","url":"https://example.com/f"}"#));
        let mut out = Vec::new();
        serve(&mut input.as_slice(), &mut out, &bridge)
            .await
            .unwrap();
        assert_eq!(
            replies(&out),
            [r#"{"type":"error","message":"dwso is not running"}"#; 2]
        );

        let mut out = Vec::new();
        serve(&mut &[][..], &mut out, &bridge).await.unwrap();
        assert!(out.is_empty());

        // Only a length header: the bridge refuses before reading a payload.
        let over = ((MAX_INBOUND + 1) as u32).to_le_bytes();
        let mut out = Vec::new();
        let err = serve(&mut &over[..], &mut out, &bridge).await.unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::InvalidData);
        assert_eq!(
            replies(&out),
            [format!(
                r#"{{"type":"error","message":"bridge: read error: inbound message too large: {} bytes"}}"#,
                MAX_INBOUND + 1
            )]
        );
        // The cap itself is not "too large": the missing payload ends it instead.
        let at_cap = (MAX_INBOUND as u32).to_le_bytes();
        let err = read_frame(&mut &at_cap[..]).unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::UnexpectedEof);
    }

    #[tokio::test]
    async fn invalid_requests_never_reach_the_host() {
        let mut bridge = bridge(&unique_pipe(), false);
        for payload in [
            "",
            "not json",
            "{}",
            r#"{"type":"shutdown"}"#,
            r#"{"type":"add_url"}"#,
        ] {
            let got = bridge.handle(payload.as_bytes()).await;
            assert_eq!(got.kind, "error", "{payload:?}");
            assert!(
                got.message.starts_with("invalid request:"),
                "{payload:?}: {got:?}"
            );
        }
        // A default pipe that could not be determined is reported per request.
        bridge.default_pipe = Err("no config dir".to_string());
        assert_eq!(
            bridge.handle(br#"{"type":"ping"}"#).await,
            Response::error("no config dir")
        );
    }

    #[test]
    fn host_replies_map_to_the_wire_responses() {
        let skipped = |reason: &str| ControlResponse::Added {
            added: Vec::new(),
            skipped: vec![dwso::ipc::protocol::SkippedUrl {
                url: "https://example.com/f".to_string(),
                reason: reason.to_string(),
            }],
        };
        let cases = [
            (
                skipped("duplicate"),
                Response::error("URL not queued: duplicate"),
            ),
            (
                ControlResponse::Added {
                    added: Vec::new(),
                    skipped: Vec::new(),
                },
                Response::error("URL not queued"),
            ),
            (
                ControlResponse::Error {
                    code: dwso::ipc::protocol::ControlErrorCode::Internal,
                    message: "boom".to_string(),
                },
                Response::error("boom"),
            ),
            (
                ControlResponse::Value {
                    value: "x".to_string(),
                },
                Response::error("unexpected reply from dwso: value"),
            ),
        ];
        for (resp, want) in cases {
            assert_eq!(
                reply_to_response(resp.clone(), Some("https://example.com/f")),
                want,
                "{resp:?}"
            );
        }
        // An `added` reply to a ping is not a valid answer to it.
        assert_eq!(
            reply_to_response(skipped("duplicate"), None),
            Response::error("unexpected reply from dwso: added")
        );
    }

    #[cfg(windows)]
    mod with_host {
        use super::*;
        use dwso::ipc::protocol::{AddedTask, PROTOCOL_VERSION};
        use dwso::ipc::server::{self, ControlHandler};
        use futures_util::FutureExt;
        use futures_util::future::BoxFuture;
        use std::sync::{Arc, Mutex};

        /// Answers `ping` and `add` and records what it was sent.
        #[derive(Default)]
        struct Recorder(Mutex<Vec<ControlRequest>>);

        impl ControlHandler for Recorder {
            fn handle(&self, req: ControlRequest) -> BoxFuture<'_, ControlResponse> {
                self.0.lock().unwrap().push(req.clone());
                let resp = match req {
                    ControlRequest::Ping => ControlResponse::Pong {
                        protocol: PROTOCOL_VERSION,
                        pid: std::process::id(),
                        version: "test".to_string(),
                    },
                    ControlRequest::Add { url, .. } => ControlResponse::Added {
                        added: vec![AddedTask {
                            id: uuid::Uuid::new_v4(),
                            url,
                            folder_id: "default".to_string(),
                            started: false,
                            start_error: None,
                        }],
                        skipped: Vec::new(),
                    },
                    _ => unreachable!("the bridge sends only ping and add"),
                };
                async move { resp }.boxed()
            }

            fn after_response(&self, _: &ControlRequest, _: &ControlResponse) -> BoxFuture<'_, ()> {
                async {}.boxed()
            }
        }

        async fn start_host() -> (String, Arc<Recorder>) {
            let pipe = unique_pipe();
            let bound = server::bind(&pipe).await.expect("bind");
            let host = Arc::new(Recorder::default());
            // The serve task ends with the test's runtime.
            drop(server::serve(bound, host.clone()));
            (pipe, host)
        }

        #[tokio::test]
        async fn add_url_and_ping_are_forwarded_to_the_host() {
            let (pipe, host) = start_host().await;
            let bridge = bridge(&pipe, false);
            let url = "https://example.com/f[1-2]";

            let mut input = frame(&format!(r#"{{"type":"add_url","url":"{url}"}}"#));
            input.extend(frame(r#"{"type":"ping"}"#));
            let mut out = Vec::new();
            serve(&mut input.as_slice(), &mut out, &bridge)
                .await
                .unwrap();

            assert_eq!(
                replies(&out),
                [
                    format!(r#"{{"type":"ok","message":"URL queued: {url}"}}"#),
                    r#"{"type":"pong"}"#.to_string(),
                ]
            );
            let sent = host.0.lock().unwrap();
            assert_eq!(
                *sent,
                [
                    ControlRequest::Add {
                        url: url.to_string(),
                        folder: None,
                        referrer: None,
                        headers: Vec::new(),
                        immediate: false,
                        no_expand: false,
                    },
                    ControlRequest::Ping,
                ]
            );
        }

        #[tokio::test]
        async fn pipe_field_is_honoured_only_with_the_override_enabled() {
            let (live, host) = start_host().await;
            let ping = format!(r#"{{"type":"ping","pipe":{}}}"#, serde_json::json!(live));

            // Ignored: the request goes to the (absent) default pipe.
            let ignored = bridge(&unique_pipe(), false).handle(ping.as_bytes()).await;
            assert_eq!(ignored, Response::error("dwso is not running"));
            assert!(host.0.lock().unwrap().is_empty());

            let allowed = bridge(&unique_pipe(), true);
            assert_eq!(allowed.handle(ping.as_bytes()).await, Response::pong());
            let invalid = allowed
                .handle(br#"{"type":"ping","pipe":"\\\\.\\pipe\\a\\b"}"#)
                .await;
            assert_eq!(invalid.kind, "error");
            assert!(
                invalid.message.starts_with("invalid pipe override:"),
                "{invalid:?}"
            );
            assert_eq!(
                host.0.lock().unwrap().len(),
                1,
                "only the valid override arrived"
            );
        }
    }
}
