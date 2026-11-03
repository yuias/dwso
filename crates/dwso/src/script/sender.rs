//! Sending a request to the script executor and waiting for its answer from
//! async code.

use super::executor::ScriptRequest;
use std::sync::mpsc;

/// Sends the request built by `request_builder` and waits for the executor's
/// answer on the response channel it was given.
///
/// `R` is the type that request's response sender carries: `ScriptResult<()>`
/// for hooks that only report success, `(Context, ScriptResult<()>)` for hooks
/// that hand a modified context back. The wait blocks, so it runs on tokio's
/// blocking pool. Returns an error string when the executor is gone or drops
/// the request without answering.
pub async fn send_script_request<R>(
    sender: &mpsc::Sender<ScriptRequest>,
    request_builder: impl FnOnce(mpsc::Sender<R>) -> ScriptRequest + Send + 'static,
) -> Result<R, String>
where
    R: Send + 'static,
{
    let (response_tx, response_rx) = mpsc::channel();
    let sender = sender.clone();

    tokio::task::spawn_blocking(move || {
        sender
            .send(request_builder(response_tx))
            .map_err(|e| format!("Send error: {e:?}"))?;
        response_rx.recv().map_err(|e| format!("Recv error: {e:?}"))
    })
    .await
    .map_err(|e| format!("Blocking task error: {e}"))?
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::config::Scripts;
    use crate::paths::{ConfigDir, Lookup, resolve};
    use crate::script::error::ScriptResult;
    use crate::script::events::{BeforeRequestContext, HeadersReceivedContext};
    use crate::script::executor::spawn_executor;
    use std::collections::HashMap;
    use tempfile::TempDir;

    fn env_with_script(source: &str) -> (TempDir, ConfigDir, Scripts) {
        let tmp = TempDir::new().unwrap();
        let dir = resolve(&Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        })
        .unwrap();
        let scripts = Scripts::default();
        let scripts_dir = dir.resolve_relative(&scripts.directory);
        std::fs::create_dir_all(&scripts_dir).unwrap();
        std::fs::write(scripts_dir.join("a.js"), source).unwrap();
        (tmp, dir, scripts)
    }

    fn before_request(url: &str) -> BeforeRequestContext {
        BeforeRequestContext {
            url: url.to_string(),
            headers: HashMap::new(),
            user_agent: None,
            download_id: None,
        }
    }

    #[tokio::test(flavor = "multi_thread", worker_threads = 4)]
    async fn concurrent_before_request_calls_keep_their_own_mutation() {
        let (_tmp, dir, scripts) = env_with_script(
            "dwso.on('beforeRequest', function(e) { \
                 e.headers['X-Seen-Url'] = e.url; \
                 e.userAgent = 'ua-for-' + e.url; \
             });",
        );
        let tx = spawn_executor(&scripts, &dir).unwrap();

        let mut calls = Vec::new();
        for i in 0..100 {
            let tx = tx.clone();
            calls.push(tokio::spawn(async move {
                let url = format!("https://example.com/{i}");
                let ctx = before_request(&url);
                let (ctx, result) =
                    send_script_request(&tx, move |response| ScriptRequest::BeforeRequest {
                        ctx,
                        effective_script_files: HashMap::new(),
                        response,
                    })
                    .await
                    .unwrap();
                (url, ctx, result)
            }));
        }

        for call in calls {
            let (url, ctx, result) = call.await.unwrap();
            result.unwrap();
            assert_eq!(ctx.url, url);
            assert_eq!(ctx.headers.get("X-Seen-Url"), Some(&url));
            assert_eq!(ctx.user_agent, Some(format!("ua-for-{url}")));
        }
    }

    #[tokio::test]
    async fn answers_without_a_context_and_reports_a_gone_executor() {
        let (_tmp, dir, scripts) = env_with_script("");
        let tx = spawn_executor(&scripts, &dir).unwrap();

        let ctx = HeadersReceivedContext {
            url: "https://example.com".into(),
            status: 200,
            headers: HashMap::new(),
            content_length: None,
            etag: None,
            last_modified: None,
            content_type: None,
        };
        let answer: ScriptResult<()> =
            send_script_request(&tx, move |response| ScriptRequest::HeadersReceived {
                ctx,
                effective_script_files: HashMap::new(),
                response,
            })
            .await
            .unwrap();
        assert!(answer.is_ok());

        // A receiver that was dropped stands for an executor that has exited.
        let (closed_tx, closed_rx) = mpsc::channel::<ScriptRequest>();
        drop(closed_rx);
        let err =
            send_script_request::<()>(&closed_tx, |response| ScriptRequest::Flush { response })
                .await
                .unwrap_err();
        assert!(err.starts_with("Send error"), "{err}");
    }
}
