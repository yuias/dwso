//! The download manager against local HTTP servers and script responders.

mod common;

use common::*;
use dwso::app::config::{Config, Folder};
use dwso::app::referrer::{Referrer, ReferrerPolicy};
use dwso::download::manager::{DownloadEvent, DownloadManager, RunState, StartOutcome};
use dwso::download::store;
use dwso::download::task::{DownloadStatus, DownloadTask};
use dwso::script::error::ScriptError;
use dwso::script::executor::ScriptRequest;
use std::path::Path;
use std::sync::{Arc, Mutex, mpsc};
use std::time::{Duration, Instant};
use tokio::sync::RwLock;
use uuid::Uuid;
use wiremock::matchers::{header, header_exists, method, path};
use wiremock::{Mock, MockServer, ResponseTemplate};

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

/// Starts `id` and waits until it completes or fails.
async fn run_to_end(
    manager: &DownloadManager,
    id: Uuid,
    script: Option<mpsc::Sender<ScriptRequest>>,
    config: Arc<RwLock<Config>>,
) -> DownloadEvent {
    let mut events = manager.subscribe();
    let outcome = manager
        .start_download(id, script, config)
        .await
        .expect("start must succeed");
    assert_eq!(outcome, StartOutcome::Started);
    wait_for_event(&mut events, "Completed or Failed", |e| {
        matches!(
            e,
            DownloadEvent::Completed { task_id } | DownloadEvent::Failed { task_id, .. }
                if *task_id == id
        )
    })
    .await
}

fn expect_completed(event: DownloadEvent) {
    assert!(
        matches!(event, DownloadEvent::Completed { .. }),
        "download did not complete: {event:?}"
    );
}

/// The error text of a `Failed` event.
fn expect_failed(event: DownloadEvent) -> String {
    match event {
        DownloadEvent::Failed { error, .. } => error,
        other => panic!("expected the download to fail, got {other:?}"),
    }
}

async fn received(server: &MockServer) -> Vec<wiremock::Request> {
    server
        .received_requests()
        .await
        .expect("request recording is enabled")
}

fn header_of(request: &wiremock::Request, name: &str) -> Option<String> {
    request
        .headers
        .get(name)
        .and_then(|v| v.to_str().ok())
        .map(str::to_owned)
}

fn is_verb(request: &wiremock::Request, verb: &str) -> bool {
    request.method.as_str() == verb
}

fn file_names_in(dir: &Path) -> Vec<String> {
    let mut names: Vec<String> = std::fs::read_dir(dir)
        .expect("read directory")
        .map(|e| {
            e.expect("directory entry")
                .file_name()
                .to_string_lossy()
                .into_owned()
        })
        .collect();
    names.sort();
    names
}

fn with_headers(mut template: ResponseTemplate, headers: &[(&str, &str)]) -> ResponseTemplate {
    for (name, value) in headers {
        template = template.append_header(*name, *value);
    }
    template
}

/// HEAD and GET for `file_path` answering with `content` and `extra` headers.
async fn mount_file(server: &MockServer, file_path: &str, content: &[u8], extra: &[(&str, &str)]) {
    let length = content.len().to_string();
    let head = with_headers(
        ResponseTemplate::new(200)
            .append_header("Content-Length", length.as_str())
            .append_header("Accept-Ranges", "bytes"),
        extra,
    );
    let get = with_headers(
        ResponseTemplate::new(200)
            .set_body_bytes(content.to_vec())
            .append_header("Content-Length", length.as_str())
            .append_header("Accept-Ranges", "bytes"),
        extra,
    );
    Mock::given(method("HEAD"))
        .and(path(file_path))
        .respond_with(head)
        .mount(server)
        .await;
    Mock::given(method("GET"))
        .and(path(file_path))
        .respond_with(get)
        .mount(server)
        .await;
}

fn custom_referrer(text: &str) -> Referrer {
    Referrer {
        policy: ReferrerPolicy::Custom,
        custom: text.to_string(),
    }
}

// ---------------------------------------------------------------------------
// Pause and completion
// ---------------------------------------------------------------------------

#[tokio::test]
async fn manager_pause_sets_status() {
    // The GET answers long after the test ends, so the download is still in
    // flight when it is paused.
    let server = setup_slow_mock_server(generate_test_content(1024), Duration::from_secs(30)).await;
    let env = TestEnv::new();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let task = DownloadTask::new(format!("{}/file.zip", server.uri()), env.downloads());
    let id = task.id;
    manager.add_download(task).await;

    let mut events = manager.subscribe();
    let config = shared(Config::default());
    assert_eq!(
        manager.start_download(id, None, config).await.unwrap(),
        StartOutcome::Started
    );
    assert!(manager.is_running(id).await);

    manager
        .pause_download(id)
        .await
        .expect("pause must succeed");
    wait_for_event(
        &mut events,
        "Paused",
        |e| matches!(e, DownloadEvent::Paused { task_id } if *task_id == id),
    )
    .await;

    let task = manager
        .get_by_id(id)
        .await
        .expect("paused task stays queued");
    assert_eq!(task.status, DownloadStatus::Paused);
    assert_eq!(manager.run_state(id).await, RunState::Idle);
    assert_eq!(manager.get_active_count().await, 0);
}

#[tokio::test]
async fn manager_completion_updates_task() {
    let content = generate_test_content(1024);
    let server = setup_mock_file_server("/file.zip", content.clone()).await;
    let env = TestEnv::new();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let task = DownloadTask::new(format!("{}/file.zip", server.uri()), env.downloads());
    let id = task.id;
    manager.add_download(task).await;

    expect_completed(run_to_end(&manager, id, None, shared(Config::default())).await);

    let done = manager.get_history_item(id).await.expect("history entry");
    assert_eq!(done.status, DownloadStatus::Completed);
    assert!(done.completed_at.is_some());
    assert_eq!(done.downloaded, 1024);
    assert_eq!(done.size, Some(1024));

    // A completed task leaves the queue, and the saved queue no longer lists
    // it even though no other save happened since.
    assert!(manager.get_by_id(id).await.is_none());
    let saved = store::load(&env.config).expect("queue file");
    assert!(saved.iter().all(|t| t.id != id));

    let logged = std::fs::read_dir(env.config.logs_dir())
        .expect("logs dir")
        .map(|e| e.expect("entry").path())
        .filter(|p| {
            p.file_name()
                .is_some_and(|n| n.to_string_lossy().starts_with("completed-"))
        })
        .any(|p| {
            std::fs::read_to_string(p)
                .expect("completion log")
                .contains(&id.to_string())
        });
    assert!(logged, "the completion log lists the task");
}

// ---------------------------------------------------------------------------
// beforeRequest
// ---------------------------------------------------------------------------

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn before_request_changes_url_headers_and_user_agent() {
    let content = generate_test_content(300);
    let server = MockServer::start().await;
    let length = content.len().to_string();
    // Only a request carrying the hook's header and user agent matches.
    Mock::given(method("HEAD"))
        .and(path("/new.bin"))
        .and(header("x-added", "yes"))
        .and(header("user-agent", "hook-agent"))
        .respond_with(
            ResponseTemplate::new(200)
                .append_header("Content-Length", length.as_str())
                .append_header("Accept-Ranges", "bytes"),
        )
        .mount(&server)
        .await;
    Mock::given(method("GET"))
        .and(path("/new.bin"))
        .and(header("x-added", "yes"))
        .and(header("user-agent", "hook-agent"))
        .respond_with(ResponseTemplate::new(200).set_body_bytes(content.clone()))
        .mount(&server)
        .await;

    let env = TestEnv::new();
    let downloads = env.downloads();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let mut task = DownloadTask::new(format!("{}/old.bin", server.uri()), downloads.clone());
    task.headers.insert("X-Original".into(), "kept".into());
    let id = task.id;
    manager.add_download(task).await;

    let new_url = format!("{}/new.bin", server.uri());
    let status_during_hook = Arc::new(Mutex::new(Vec::new()));
    let runtime = tokio::runtime::Handle::current();
    let script = {
        let manager = manager.clone();
        let status_during_hook = status_during_hook.clone();
        spawn_script_responder(move |request| match request {
            ScriptRequest::BeforeRequest {
                mut ctx, response, ..
            } => {
                let task = runtime.block_on(manager.get_by_id(id)).expect("task");
                status_during_hook.lock().unwrap().push(task.status);
                ctx.url = new_url.clone();
                ctx.headers.insert("X-Added".into(), "yes".into());
                ctx.user_agent = Some("hook-agent".into());
                let _ = response.send((ctx, Ok(())));
            }
            other => pass_through(other),
        })
    };

    expect_completed(run_to_end(&manager, id, Some(script), shared(Config::default())).await);

    assert_eq!(
        *status_during_hook.lock().unwrap(),
        vec![DownloadStatus::Pending],
        "the hook runs before the task becomes Downloading"
    );
    let requests = received(&server).await;
    assert!(!requests.is_empty());
    for request in &requests {
        assert_eq!(request.url.path(), "/new.bin");
        assert_eq!(header_of(request, "x-original").as_deref(), Some("kept"));
    }
    let names = file_names_in(&downloads);
    assert_eq!(names.len(), 1);
    assert_eq!(std::fs::read(downloads.join(&names[0])).unwrap(), content);
}

#[tokio::test]
async fn before_request_error_is_not_fatal() {
    let content = generate_test_content(300);
    let server = MockServer::start().await;
    mount_file(&server, "/plain.bin", &content, &[]).await;
    let env = TestEnv::new();
    let downloads = env.downloads();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let task = DownloadTask::new(format!("{}/plain.bin", server.uri()), downloads.clone());
    let id = task.id;
    manager.add_download(task).await;

    let script = spawn_script_responder(|request| match request {
        ScriptRequest::BeforeRequest {
            mut ctx, response, ..
        } => {
            // A failed hook must not keep its partial edits.
            ctx.url = "http://127.0.0.1:1/ignored".into();
            let _ = response.send((ctx, Err(ScriptError::InternalError("boom".into()))));
        }
        other => pass_through(other),
    });

    expect_completed(run_to_end(&manager, id, Some(script), shared(Config::default())).await);

    assert_eq!(std::fs::read(downloads.join("plain.bin")).unwrap(), content);
}

// ---------------------------------------------------------------------------
// Where the request goes: redirects and the Referer header
// ---------------------------------------------------------------------------

#[tokio::test]
async fn info_is_fetched_from_the_task_url_on_every_attempt() {
    let content = generate_test_content(64);
    let server = MockServer::start().await;
    let target = format!("{}/target.bin", server.uri());
    for verb in ["HEAD", "GET"] {
        Mock::given(method(verb))
            .and(path("/start"))
            .respond_with(ResponseTemplate::new(302).append_header("Location", target.as_str()))
            .mount(&server)
            .await;
    }
    Mock::given(method("HEAD"))
        .and(path("/target.bin"))
        .respond_with(
            ResponseTemplate::new(200)
                .append_header("Content-Length", content.len().to_string().as_str())
                .append_header("Accept-Ranges", "bytes"),
        )
        .mount(&server)
        .await;
    // The first transfer fails, which forces a second attempt.
    Mock::given(method("GET"))
        .and(path("/target.bin"))
        .respond_with(ResponseTemplate::new(500))
        .up_to_n_times(1)
        .with_priority(1)
        .mount(&server)
        .await;
    Mock::given(method("GET"))
        .and(path("/target.bin"))
        .respond_with(ResponseTemplate::new(200).set_body_bytes(content.clone()))
        .mount(&server)
        .await;

    let env = TestEnv::new();
    let manager = env.manager(limits(3, 3, 1, 3, 0));
    let task = DownloadTask::new(format!("{}/start", server.uri()), env.downloads());
    let id = task.id;
    manager.add_download(task).await;

    expect_completed(run_to_end(&manager, id, None, shared(Config::default())).await);

    let seen: Vec<(String, String)> = received(&server)
        .await
        .iter()
        .map(|r| (r.method.to_string(), r.url.path().to_string()))
        .collect();
    let pair = |verb: &str, p: &str| (verb.to_string(), p.to_string());
    assert_eq!(
        seen,
        vec![
            pair("HEAD", "/start"),
            pair("HEAD", "/target.bin"),
            pair("GET", "/start"),
            pair("GET", "/target.bin"),
            // The retry resolves the original URL again instead of jumping to
            // the redirect target it found the first time.
            pair("HEAD", "/start"),
            pair("HEAD", "/target.bin"),
            pair("GET", "/start"),
            pair("GET", "/target.bin"),
        ]
    );
}

#[tokio::test]
async fn task_referer_header_wins_over_folder_and_app_policy() {
    /// Downloads one file and returns the Referer the server saw on its HEAD
    /// and GET requests.
    async fn referers(
        folder_referrer: Option<Referrer>,
        task_referer: Option<&str>,
    ) -> Vec<Option<String>> {
        let content = generate_test_content(32);
        let server = MockServer::start().await;
        mount_file(&server, "/r.bin", &content, &[]).await;
        let env = TestEnv::new();
        let downloads = env.downloads();

        let mut config = Config::default();
        config.download.referrer = custom_referrer("https://app.example/");
        config.folders.insert(
            "f1".into(),
            Folder {
                name: "f1".into(),
                save_path: downloads.clone(),
                referrer: folder_referrer,
                ..Folder::default()
            },
        );
        let mut task = DownloadTask::new(format!("{}/r.bin", server.uri()), downloads);
        task.folder_id = "f1".into();
        if let Some(value) = task_referer {
            // Lower case on purpose: the match ignores case.
            task.headers.insert("referer".into(), value.into());
        }
        let id = task.id;
        let manager = env.manager(limits(3, 3, 1, 0, 1));
        manager.add_download(task).await;

        expect_completed(run_to_end(&manager, id, None, shared(config)).await);

        let seen = received(&server).await;
        assert_eq!(seen.len(), 2, "one HEAD and one GET");
        seen.iter().map(|r| header_of(r, "referer")).collect()
    }

    let folder = Some(custom_referrer("https://folder.example/"));
    let both = |value: &str| vec![Some(value.to_string()), Some(value.to_string())];

    assert_eq!(
        referers(folder.clone(), Some("https://task.example/")).await,
        both("https://task.example/")
    );
    assert_eq!(
        referers(folder, None).await,
        both("https://folder.example/")
    );
    assert_eq!(referers(None, None).await, both("https://app.example/"));
}

// ---------------------------------------------------------------------------
// File name from a redirect
// ---------------------------------------------------------------------------

#[tokio::test]
async fn redirect_target_names_the_file_without_user_filename() {
    let content = generate_test_content(48);
    let server = MockServer::start().await;
    let target = format!("{}/files/real-name.bin?token=abc", server.uri());
    for verb in ["HEAD", "GET"] {
        Mock::given(method(verb))
            .and(path("/download"))
            .respond_with(ResponseTemplate::new(302).append_header("Location", target.as_str()))
            .mount(&server)
            .await;
    }
    mount_file(&server, "/files/real-name.bin", &content, &[]).await;

    let env = TestEnv::new();
    let downloads = env.downloads();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let task = DownloadTask::new(format!("{}/download", server.uri()), downloads.clone());
    let id = task.id;
    manager.add_download(task).await;

    expect_completed(run_to_end(&manager, id, None, shared(Config::default())).await);

    // The last path segment of the redirect target, without its query.
    assert_eq!(file_names_in(&downloads), vec!["real-name.bin".to_string()]);
}

// ---------------------------------------------------------------------------
// authRequired
// ---------------------------------------------------------------------------

type SeenAuth = Arc<Mutex<Vec<(Option<String>, Option<String>, Option<String>)>>>;

const ALICE_BASIC: &str = "Basic YWxpY2U6czNjcmV0";
const OLD_BASIC: &str = "Basic b2xkOm9sZA==";

/// A server that answers 401 unless the request carries `accepted`.
async fn mount_basic_auth_server(content: &[u8], accepted: &str) -> MockServer {
    let server = MockServer::start().await;
    let length = content.len().to_string();
    let challenge =
        ResponseTemplate::new(401).append_header("WWW-Authenticate", "Basic realm=\"vault\"");
    Mock::given(method("HEAD"))
        .and(path("/vault.bin"))
        .and(header("authorization", accepted))
        .respond_with(
            ResponseTemplate::new(200)
                .append_header("Content-Length", length.as_str())
                .append_header("Accept-Ranges", "bytes"),
        )
        .with_priority(1)
        .mount(&server)
        .await;
    Mock::given(method("GET"))
        .and(path("/vault.bin"))
        .and(header("authorization", accepted))
        .respond_with(ResponseTemplate::new(200).set_body_bytes(content.to_vec()))
        .with_priority(1)
        .mount(&server)
        .await;
    for verb in ["HEAD", "GET"] {
        Mock::given(method(verb))
            .and(path("/vault.bin"))
            .respond_with(challenge.clone())
            .mount(&server)
            .await;
    }
    server
}

/// Runs a download against the 401 server. `credentials` is what the
/// authRequired hook supplies (`None`: it supplies nothing; `scripts` false:
/// no script sender at all). The task already carries an Authorization header.
async fn run_auth_case(
    server: &MockServer,
    credentials: Option<(&'static str, &'static str)>,
    scripts: bool,
) -> (DownloadEvent, SeenAuth) {
    let env = TestEnv::new();
    let manager = env.manager(limits(3, 3, 1, 1, 0));
    let mut task = DownloadTask::new(format!("{}/vault.bin", server.uri()), env.downloads());
    task.headers
        .insert("Authorization".into(), OLD_BASIC.into());
    let id = task.id;
    manager.add_download(task).await;

    let seen: SeenAuth = Arc::default();
    let script = scripts.then(|| {
        let seen = seen.clone();
        spawn_script_responder(move |request| match request {
            ScriptRequest::AuthRequired {
                mut ctx, response, ..
            } => {
                seen.lock().unwrap().push((
                    ctx.username.clone(),
                    ctx.password.clone(),
                    ctx.realm.clone(),
                ));
                if let Some((user, password)) = credentials {
                    ctx.username = Some(user.into());
                    ctx.password = Some(password.into());
                }
                let _ = response.send((ctx, Ok(())));
            }
            other => pass_through(other),
        })
    });
    let event = run_to_end(&manager, id, script, shared(Config::default())).await;
    (event, seen)
}

#[tokio::test]
async fn auth_required_script_credentials_become_basic_authorization() {
    let content = generate_test_content(128);
    let server = mount_basic_auth_server(&content, ALICE_BASIC).await;

    let (event, seen) = run_auth_case(&server, Some(("alice", "s3cret")), true).await;

    expect_completed(event);
    // The task's own credentials are never handed to the script.
    assert_eq!(
        *seen.lock().unwrap(),
        vec![(None, None, Some("vault".to_string()))]
    );
    let requests = received(&server).await;
    let auth_of = |verb: &str| -> Vec<Option<String>> {
        requests
            .iter()
            .filter(|r| is_verb(r, verb))
            .map(|r| header_of(r, "authorization"))
            .collect()
    };
    // The first HEAD is refused; the second one is the re-HEAD with the
    // script's credentials, and the GET carries them too.
    assert_eq!(
        auth_of("HEAD"),
        vec![Some(OLD_BASIC.to_string()), Some(ALICE_BASIC.to_string())]
    );
    assert_eq!(auth_of("GET"), vec![Some(ALICE_BASIC.to_string())]);
}

#[tokio::test]
async fn auth_required_rejected_credentials_fail_the_download() {
    // The server accepts somebody else, so the script's credentials fail too.
    let server = mount_basic_auth_server(&[0u8; 8], "Basic bm9ib2R5Om5vYm9keQ==").await;

    let (event, _) = run_auth_case(&server, Some(("alice", "s3cret")), true).await;

    assert!(expect_failed(event).contains("Authentication failed"));
    let heads = received(&server)
        .await
        .iter()
        .filter(|r| is_verb(r, "HEAD"))
        .count();
    assert_eq!(heads, 2, "one HEAD before and one after the credentials");
}

#[tokio::test]
async fn auth_required_without_script_credentials_fails() {
    let server = mount_basic_auth_server(&[0u8; 8], ALICE_BASIC).await;

    let (event, seen) = run_auth_case(&server, None, true).await;

    assert!(expect_failed(event).contains("no credentials provided"));
    assert_eq!(seen.lock().unwrap().len(), 1);
}

#[tokio::test]
async fn auth_required_without_scripts_fails() {
    let server = mount_basic_auth_server(&[0u8; 8], ALICE_BASIC).await;

    let (event, _) = run_auth_case(&server, None, false).await;

    assert!(expect_failed(event).contains("scripting is disabled"));
}

// ---------------------------------------------------------------------------
// headersReceived
// ---------------------------------------------------------------------------

#[tokio::test]
async fn headers_received_hook_gets_the_response_and_cannot_change_it() {
    let content = generate_test_content(300);
    let server = MockServer::start().await;
    mount_file(
        &server,
        "/h.bin",
        &content,
        &[
            ("ETag", "\"hdr-v1\""),
            ("Content-Type", "application/x-test"),
        ],
    )
    .await;
    let env = TestEnv::new();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let url = format!("{}/h.bin", server.uri());
    let task = DownloadTask::new(url.clone(), env.downloads());
    let id = task.id;
    manager.add_download(task).await;

    let seen = Arc::new(Mutex::new(Vec::new()));
    let script = {
        let seen = seen.clone();
        spawn_script_responder(move |request| match request {
            ScriptRequest::HeadersReceived {
                mut ctx, response, ..
            } => {
                seen.lock().unwrap().push((
                    ctx.url.clone(),
                    ctx.status,
                    ctx.content_length,
                    ctx.etag.clone(),
                    ctx.content_type.clone(),
                ));
                // Edits to the copy have nowhere to go.
                ctx.etag = Some("tampered".into());
                ctx.content_length = Some(1);
                let _ = response.send(Ok(()));
            }
            other => pass_through(other),
        })
    };

    expect_completed(run_to_end(&manager, id, Some(script), shared(Config::default())).await);

    assert_eq!(
        *seen.lock().unwrap(),
        vec![(
            url,
            200,
            Some(300),
            Some("\"hdr-v1\"".to_string()),
            Some("application/x-test".to_string()),
        )]
    );
    let done = manager.get_history_item(id).await.expect("history entry");
    assert_eq!(done.etag.as_deref(), Some("\"hdr-v1\""));
    assert_eq!(done.size, Some(300));
    assert_eq!(done.downloaded, 300);
}

#[tokio::test]
async fn headers_received_hook_error_does_not_fail_the_download() {
    let content = generate_test_content(40);
    let server = MockServer::start().await;
    mount_file(&server, "/e.bin", &content, &[]).await;
    let env = TestEnv::new();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let task = DownloadTask::new(format!("{}/e.bin", server.uri()), env.downloads());
    let id = task.id;
    manager.add_download(task).await;

    let script = spawn_script_responder(|request| match request {
        ScriptRequest::HeadersReceived { response, .. } => {
            let _ = response.send(Err(ScriptError::InternalError("boom".into())));
        }
        other => pass_through(other),
    });

    expect_completed(run_to_end(&manager, id, Some(script), shared(Config::default())).await);
}

// ---------------------------------------------------------------------------
// Save directory
// ---------------------------------------------------------------------------

#[tokio::test]
async fn auto_date_directory_is_created_before_writing() {
    let content = generate_test_content(80);
    let server = MockServer::start().await;
    mount_file(&server, "/dated.bin", &content, &[]).await;
    let env = TestEnv::new();
    // Neither the base nor its parent exists yet.
    let base = env.dir.path().join("not-yet").join("base");
    let mut config = Config::default();
    config.folders.insert(
        "dated".into(),
        Folder {
            name: "dated".into(),
            save_path: base.clone(),
            auto_date_directory: true,
            ..Folder::default()
        },
    );
    let mut task = DownloadTask::new(format!("{}/dated.bin", server.uri()), base.clone());
    task.folder_id = "dated".into();
    let day = task
        .created_at
        .with_timezone(&chrono::Local)
        .format("%Y%m%d")
        .to_string();
    let id = task.id;
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    manager.add_download(task).await;

    expect_completed(run_to_end(&manager, id, None, shared(config)).await);

    assert_eq!(file_names_in(&base), vec![day.clone()]);
    assert_eq!(
        std::fs::read(base.join(&day).join("dated.bin")).unwrap(),
        content
    );
}

// ---------------------------------------------------------------------------
// Resuming: changed resource and If-Range
// ---------------------------------------------------------------------------

/// What a task remembers from the attempt that left a 4-byte partial file.
struct Previous {
    etag: Option<&'static str>,
    last_modified: Option<&'static str>,
    size: Option<u64>,
}

/// What the server holds when the resume runs.
struct Current {
    etag: Option<&'static str>,
    last_modified: Option<&'static str>,
    body: &'static [u8],
}

struct Resumed {
    file: Vec<u8>,
    range: Option<String>,
    if_range: Option<String>,
}

const PARTIAL: &[u8] = b"AAAA";
const OLD_DATE: &str = "Mon, 01 Jan 2024 00:00:00 GMT";
const NEW_DATE: &str = "Tue, 02 Jan 2024 00:00:00 GMT";

/// Resumes a paused task whose partial file is `PARTIAL`. A ranged GET gets
/// the rest of `current.body` as 206; a plain GET gets all of it as 200.
async fn resume_attempt(previous: Previous, current: Current) -> Resumed {
    let server = MockServer::start().await;
    let mut validators = Vec::new();
    if let Some(etag) = current.etag {
        validators.push(("ETag", etag));
    }
    if let Some(last_modified) = current.last_modified {
        validators.push(("Last-Modified", last_modified));
    }
    Mock::given(method("HEAD"))
        .and(path("/part.bin"))
        .respond_with(with_headers(
            ResponseTemplate::new(200)
                .append_header("Content-Length", current.body.len().to_string().as_str())
                .append_header("Accept-Ranges", "bytes"),
            &validators,
        ))
        .mount(&server)
        .await;
    let rest = &current.body[PARTIAL.len()..];
    Mock::given(method("GET"))
        .and(path("/part.bin"))
        .and(header_exists("range"))
        .respond_with(with_headers(
            ResponseTemplate::new(206)
                .set_body_bytes(rest.to_vec())
                .append_header("Accept-Ranges", "bytes"),
            &validators,
        ))
        .with_priority(1)
        .mount(&server)
        .await;
    Mock::given(method("GET"))
        .and(path("/part.bin"))
        .respond_with(with_headers(
            ResponseTemplate::new(200)
                .set_body_bytes(current.body.to_vec())
                .append_header("Accept-Ranges", "bytes"),
            &validators,
        ))
        .mount(&server)
        .await;

    let env = TestEnv::new();
    let downloads = env.downloads();
    std::fs::write(downloads.join("part.bin"), PARTIAL).unwrap();
    let mut task = DownloadTask::new(format!("{}/part.bin", server.uri()), downloads.clone());
    task.status = DownloadStatus::Paused;
    task.resume_supported = true;
    task.etag = previous.etag.map(str::to_owned);
    task.last_modified = previous.last_modified.map(str::to_owned);
    task.size = previous.size;
    let id = task.id;
    let manager = env.manager(limits(3, 3, 1, 1, 0));
    manager.add_download(task).await;

    expect_completed(run_to_end(&manager, id, None, shared(Config::default())).await);

    let requests = received(&server).await;
    let get = requests
        .iter()
        .find(|r| is_verb(r, "GET"))
        .expect("a GET was sent");
    Resumed {
        file: std::fs::read(downloads.join("part.bin")).unwrap(),
        range: header_of(get, "range"),
        if_range: header_of(get, "if-range"),
    }
}

#[tokio::test]
async fn resume_without_etag_compares_size_and_last_modified() {
    let previous = || Previous {
        etag: None,
        last_modified: Some(OLD_DATE),
        size: Some(10),
    };

    // Unchanged: the partial file is extended.
    let resumed = resume_attempt(
        previous(),
        Current {
            etag: None,
            last_modified: Some(OLD_DATE),
            body: b"0123456789",
        },
    )
    .await;
    assert_eq!(resumed.range.as_deref(), Some("bytes=4-"));
    assert_eq!(resumed.file, b"AAAA456789");

    // A different size restarts into the same file.
    let resumed = resume_attempt(
        previous(),
        Current {
            etag: None,
            last_modified: Some(OLD_DATE),
            body: b"0123456789AB",
        },
    )
    .await;
    assert_eq!(resumed.range, None);
    assert_eq!(resumed.file, b"0123456789AB");

    // So does a different Last-Modified with the same size.
    let resumed = resume_attempt(
        previous(),
        Current {
            etag: None,
            last_modified: Some(NEW_DATE),
            body: b"0123456789",
        },
    )
    .await;
    assert_eq!(resumed.range, None);
    assert_eq!(resumed.file, b"0123456789");
}

#[tokio::test]
async fn if_range_uses_the_strong_etag_else_last_modified() {
    let body: &'static [u8] = b"0123456789";
    let current = |etag| Current {
        etag,
        last_modified: Some(OLD_DATE),
        body,
    };

    // A weak etag cannot be used for If-Range.
    let resumed = resume_attempt(
        Previous {
            etag: Some("W/\"v1\""),
            last_modified: Some(OLD_DATE),
            size: None,
        },
        current(Some("W/\"v1\"")),
    )
    .await;
    assert_eq!(resumed.range.as_deref(), Some("bytes=4-"));
    assert_eq!(resumed.if_range.as_deref(), Some(OLD_DATE));
    assert_eq!(resumed.file, b"AAAA456789");

    let resumed = resume_attempt(
        Previous {
            etag: Some("\"v1\""),
            last_modified: Some(OLD_DATE),
            size: None,
        },
        current(Some("\"v1\"")),
    )
    .await;
    assert_eq!(resumed.if_range.as_deref(), Some("\"v1\""));

    // A weak etag and no Last-Modified leave nothing to validate with.
    let resumed = resume_attempt(
        Previous {
            etag: Some("W/\"v1\""),
            last_modified: None,
            size: None,
        },
        Current {
            etag: Some("W/\"v1\""),
            last_modified: None,
            body,
        },
    )
    .await;
    assert_eq!(resumed.range.as_deref(), Some("bytes=4-"));
    assert_eq!(resumed.if_range, None);
}

// ---------------------------------------------------------------------------
// Progress
// ---------------------------------------------------------------------------

const MIB: usize = 1024 * 1024;

#[tokio::test]
async fn progress_events_and_hooks_are_throttled() {
    // The client reports progress roughly every MiB, i.e. every ~120 ms here,
    // which is more often than either consumer accepts an update.
    let server = start_chunk_server(ChunkPlan {
        chunks: 8,
        chunk_len: MIB,
        delay: Duration::from_millis(120),
        advertise_length: true,
        cut_after: None,
    })
    .await;
    let env = TestEnv::new();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let task = DownloadTask::new(format!("{}/big.bin", server.url), env.downloads());
    let id = task.id;
    manager.add_download(task).await;

    let hooks = Arc::new(Mutex::new(0usize));
    let script = {
        let hooks = hooks.clone();
        spawn_script_responder(move |request| match request {
            ScriptRequest::Progress { .. } => *hooks.lock().unwrap() += 1,
            other => pass_through(other),
        })
    };

    let mut events = manager.subscribe();
    let started = Instant::now();
    let outcome = manager
        .start_download(id, Some(script), shared(Config::default()))
        .await
        .expect("start must succeed");
    assert_eq!(outcome, StartOutcome::Started);
    let mut progress_events = 0usize;
    wait_for_event(&mut events, "Completed", |e| {
        match e {
            DownloadEvent::Progress { task_id, .. } if *task_id == id => progress_events += 1,
            DownloadEvent::Completed { task_id } if *task_id == id => return true,
            DownloadEvent::Failed { task_id, error } if *task_id == id => {
                panic!("download failed: {error}")
            }
            _ => {}
        }
        false
    })
    .await;
    let elapsed_ms = started.elapsed().as_millis() as usize;

    // At most one event per 200 ms (the first one may come right at 200 ms),
    // at least one over a transfer of well over 200 ms.
    assert!(progress_events >= 1, "no progress event at all");
    assert!(
        progress_events <= elapsed_ms / 200 + 1,
        "{progress_events} progress events in {elapsed_ms} ms"
    );

    // The hook sends are queued after the update, so give them time to land.
    let deadline = Instant::now() + WAIT;
    while *hooks.lock().unwrap() == 0 {
        assert!(Instant::now() < deadline, "no progress hook was sent");
        tokio::time::sleep(Duration::from_millis(20)).await;
    }
    let sent = *hooks.lock().unwrap();
    assert!(
        sent <= elapsed_ms / 500 + 1,
        "{sent} progress hooks in {elapsed_ms} ms"
    );
}

#[tokio::test]
async fn failed_transfer_keeps_the_last_progress_update() {
    // 1.5 MiB arrive (one progress report at 1 MiB), then the server hangs up
    // although 3 MiB were announced. The retry loop reads the task right after
    // the failure, so the pending progress update must be applied before.
    let server = start_chunk_server(ChunkPlan {
        chunks: 2,
        chunk_len: 3 * MIB / 2,
        delay: Duration::ZERO,
        advertise_length: true,
        cut_after: Some(1),
    })
    .await;
    let env = TestEnv::new();
    let manager = env.manager(limits(3, 3, 1, 1, 0));
    let task = DownloadTask::new(format!("{}/cut.bin", server.url), env.downloads());
    let id = task.id;
    manager.add_download(task).await;

    let error = expect_failed(run_to_end(&manager, id, None, shared(Config::default())).await);

    assert!(!error.is_empty());
    let task = manager
        .get_by_id(id)
        .await
        .expect("failed task stays queued");
    assert_eq!(task.status, DownloadStatus::Error);
    assert!(
        task.downloaded >= MIB as u64,
        "downloaded is {} after the transfer failed",
        task.downloaded
    );
}

// ---------------------------------------------------------------------------
// Completion
// ---------------------------------------------------------------------------

#[tokio::test]
async fn last_modified_is_applied_to_the_file() {
    let content = generate_test_content(50);
    let server = MockServer::start().await;
    mount_file(
        &server,
        "/stamped.bin",
        &content,
        &[("Last-Modified", "Wed, 21 Oct 2015 07:28:00 GMT")],
    )
    .await;
    let env = TestEnv::new();
    let downloads = env.downloads();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let task = DownloadTask::new(format!("{}/stamped.bin", server.uri()), downloads.clone());
    let id = task.id;
    manager.add_download(task).await;

    expect_completed(run_to_end(&manager, id, None, shared(Config::default())).await);

    let modified = std::fs::metadata(downloads.join("stamped.bin"))
        .unwrap()
        .modified()
        .unwrap();
    let secs = modified
        .duration_since(std::time::UNIX_EPOCH)
        .unwrap()
        .as_secs();
    assert_eq!(secs, 1_445_412_480);
}

/// Completes a download whose completed hook sets `rename` and `move_to`, and
/// returns the history entry.
async fn complete_with_hook(
    env: &TestEnv,
    user_filename: Option<&str>,
    rename: Option<&str>,
    move_to: Option<String>,
) -> DownloadTask {
    let content = generate_test_content(120);
    let server = MockServer::start().await;
    mount_file(&server, "/file.bin", &content, &[]).await;
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let mut task = DownloadTask::new(format!("{}/file.bin", server.uri()), env.downloads());
    task.user_filename = user_filename.map(str::to_owned);
    let id = task.id;
    manager.add_download(task).await;

    let rename = rename.map(str::to_owned);
    let script = spawn_script_responder(move |request| match request {
        ScriptRequest::Completed {
            mut ctx, response, ..
        } => {
            ctx.new_filename = rename.clone();
            ctx.move_to_path = move_to.clone();
            let _ = response.send((ctx, Ok(())));
        }
        other => pass_through(other),
    });
    expect_completed(run_to_end(&manager, id, Some(script), shared(Config::default())).await);
    manager.get_history_item(id).await.expect("history entry")
}

#[tokio::test]
async fn completed_hook_rename_and_move_are_applied() {
    let env = TestEnv::new();
    let moved = env.dir.path().join("moved");

    let done = complete_with_hook(
        &env,
        None,
        Some("renamed.bin"),
        Some(moved.to_string_lossy().into_owned()),
    )
    .await;

    assert_eq!(done.filename, "renamed.bin");
    assert_eq!(done.save_path, moved);
    assert_eq!(
        std::fs::read(moved.join("renamed.bin")).unwrap(),
        generate_test_content(120)
    );
    assert!(file_names_in(&env.downloads()).is_empty());
}

#[tokio::test]
async fn completed_hook_keeps_the_users_file_name_but_still_moves() {
    let env = TestEnv::new();

    let done = complete_with_hook(
        &env,
        Some("mine.bin"),
        Some("script.bin"),
        Some("elsewhere".to_string()),
    )
    .await;

    // A relative target is resolved against the download directory.
    let target = env.downloads().join("elsewhere");
    assert_eq!(done.filename, "mine.bin");
    assert_eq!(file_names_in(&target), vec!["mine.bin".to_string()]);
}

#[tokio::test]
async fn completed_hook_move_outside_the_directory_is_rejected() {
    let env = TestEnv::new();

    let done = complete_with_hook(&env, None, None, Some("../escaped".to_string())).await;

    assert_eq!(done.filename, "file.bin");
    assert_eq!(
        file_names_in(&env.downloads()),
        vec!["file.bin".to_string()]
    );
    assert!(!env.dir.path().join("escaped").exists());
}

#[tokio::test]
async fn size_is_taken_from_the_bytes_when_the_server_gives_none() {
    let server = start_chunk_server(ChunkPlan {
        chunks: 3,
        chunk_len: 1000,
        delay: Duration::from_millis(10),
        advertise_length: false,
        cut_after: None,
    })
    .await;
    let env = TestEnv::new();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let task = DownloadTask::new(format!("{}/unknown.bin", server.url), env.downloads());
    let id = task.id;
    manager.add_download(task).await;

    expect_completed(run_to_end(&manager, id, None, shared(Config::default())).await);

    let done = manager.get_history_item(id).await.expect("history entry");
    assert_eq!(done.downloaded, 3000);
    assert_eq!(done.size, Some(3000));
}

// ---------------------------------------------------------------------------
// Retry backoff
// ---------------------------------------------------------------------------

/// Starts a task against a refused port with `retry_count` failures already
/// recorded and returns the "Retrying in ..." log line of its next backoff.
async fn backoff_line(retry_delay_secs: u64, retry_count: u32) -> String {
    let env = TestEnv::new();
    let manager = env.manager(limits(3, 3, 1, 1000, retry_delay_secs));
    let mut task = DownloadTask::new("http://127.0.0.1:1/x".to_string(), env.downloads());
    task.retry_count = retry_count;
    let id = task.id;
    manager.add_download(task).await;

    let outcome = manager
        .start_download(id, None, shared(Config::default()))
        .await
        .expect("start must succeed");
    assert_eq!(outcome, StartOutcome::Started);
    let deadline = Instant::now() + WAIT;
    while manager.run_state(id).await != RunState::RetryBackoff {
        assert!(
            Instant::now() < deadline,
            "no retry backoff within {WAIT:?}"
        );
        tokio::time::sleep(Duration::from_millis(20)).await;
    }
    let task = manager.get_by_id(id).await.expect("task");
    let line = task
        .logs
        .iter()
        .rev()
        .find(|e| e.message.starts_with("Retrying in"))
        .expect("a retry log line")
        .message
        .clone();

    // Stop the (very long) sleep.
    manager
        .pause_download(id)
        .await
        .expect("pause must succeed");
    assert_eq!(manager.run_state(id).await, RunState::Idle);
    line
}

#[tokio::test]
async fn retry_backoff_exponent_is_capped_and_saturating() {
    // 70 earlier failures: an uncapped 2^70 would overflow.
    assert_eq!(backoff_line(1, 70).await, "Retrying in 65536 seconds...");
    assert_eq!(
        backoff_line(u64::MAX, 70).await,
        format!("Retrying in {} seconds...", u64::MAX)
    );
}
