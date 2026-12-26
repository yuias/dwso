//! Helpers shared by the integration tests.
// Every test binary compiles this module but uses only part of it.
#![allow(dead_code)]

use dwso::app::config::Config;
use dwso::download::manager::{DownloadEvent, DownloadManager, ManagerSettings};
use dwso::download::slots::Limits;
use dwso::paths::{ConfigDir, Lookup, resolve};
use dwso::script::executor::ScriptRequest;
use std::io::Read;
use std::path::PathBuf;
use std::process::{Command, Output, Stdio};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Arc, mpsc};
use std::time::{Duration, Instant};
use tempfile::TempDir;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::{RwLock, broadcast};
use tokio::task::JoinHandle;
use wiremock::matchers::{method, path};
use wiremock::{Mock, MockServer, ResponseTemplate};

/// How long a test waits for an engine event before it fails.
pub const WAIT: Duration = Duration::from_secs(15);

/// How long a spawned `dwso` may run in [`run`] before the test fails.
pub const SPAWN_TIMEOUT: Duration = Duration::from_secs(30);

/// A throwaway config directory and a unique control pipe name.
pub struct TestEnv {
    pub dir: TempDir,
    pub config: ConfigDir,
    pub pipe: String,
}

impl TestEnv {
    pub fn new() -> Self {
        let dir = TempDir::new().expect("create temp dir");
        let lookup = Lookup {
            cli_override: Some(dir.path()),
            ..Lookup::default()
        };
        let config = resolve(&lookup).expect("resolve test config dir");
        let pipe = format!(r"\\.\pipe\dwso-test-{}", uuid::Uuid::new_v4());
        Self { dir, config, pipe }
    }

    /// The built `dwso` binary, pointed at this env: `--config <dir>` and
    /// `DWSO_PIPE=<pipe>` are always set, so a spawned process can neither
    /// resolve the real config directory nor reach a real host's pipe. The
    /// test-binary guard in `paths::resolve` does not cover processes started
    /// from `CARGO_BIN_EXE_dwso`, so every spawning test goes through here.
    ///
    /// Plain `dwso` opens the window, so `DWSO_GUI_EXIT_AFTER_FRAMES` is set
    /// as well: a test that leaves out its mode argument gets a window that is
    /// never shown and ends after one frame. Other modes ignore the variable.
    pub fn command(&self) -> Command {
        let mut command = Command::new(env!("CARGO_BIN_EXE_dwso"));
        command
            .arg("--config")
            .arg(self.config.path())
            .env("DWSO_PIPE", &self.pipe)
            .env("DWSO_GUI_EXIT_AFTER_FRAMES", "1")
            .env_remove(dwso::paths::ENV_CONFIG_DIR);
        command
    }

    /// A download directory inside the temp dir, created on first use.
    pub fn downloads(&self) -> PathBuf {
        let path = self.dir.path().join("downloads");
        std::fs::create_dir_all(&path).expect("create downloads dir");
        path
    }

    /// A manager that keeps its queue and completion log in this env's config
    /// directory.
    pub fn manager(&self, settings: ManagerSettings) -> DownloadManager {
        DownloadManager::new(
            self.config.clone(),
            Arc::new(tokio::sync::Mutex::new(())),
            settings,
        )
        .expect("create download manager")
    }
}

/// Runs a command that is expected to exit on its own and collects its
/// output. A process still running after [`SPAWN_TIMEOUT`] is killed and fails
/// the test, so a hung binary cannot hang the suite.
pub fn run(mut command: Command) -> Output {
    command
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    let mut child = command.spawn().expect("spawn dwso");
    // Drained on their own threads so a chatty child never blocks on a full pipe.
    let mut stdout = child.stdout.take().expect("stdout pipe");
    let mut stderr = child.stderr.take().expect("stderr pipe");
    let out_reader = std::thread::spawn(move || {
        let mut buf = Vec::new();
        let _ = stdout.read_to_end(&mut buf);
        buf
    });
    let err_reader = std::thread::spawn(move || {
        let mut buf = Vec::new();
        let _ = stderr.read_to_end(&mut buf);
        buf
    });

    let deadline = Instant::now() + SPAWN_TIMEOUT;
    let status = loop {
        if let Some(status) = child.try_wait().expect("poll dwso") {
            break status;
        }
        if Instant::now() >= deadline {
            let _ = child.kill();
            let _ = child.wait();
            panic!("dwso did not exit within {SPAWN_TIMEOUT:?}");
        }
        std::thread::sleep(Duration::from_millis(20));
    };
    Output {
        status,
        stdout: out_reader.join().expect("stdout reader"),
        stderr: err_reader.join().expect("stderr reader"),
    }
}

/// Settings with the given limits, retry count and base retry delay.
pub fn limits(
    max_concurrent: usize,
    per_folder: usize,
    parallel_folders: usize,
    max_retries: u32,
    retry_delay_secs: u64,
) -> ManagerSettings {
    ManagerSettings {
        limits: Limits {
            total: max_concurrent,
            per_folder,
            max_folders: Some(parallel_folders),
            ..Limits::default()
        },
        max_retries,
        retry_delay_secs,
        ..ManagerSettings::default()
    }
}

pub fn shared(config: Config) -> Arc<RwLock<Config>> {
    Arc::new(RwLock::new(config))
}

/// Deterministic file content of a given size.
pub fn generate_test_content(size: usize) -> Vec<u8> {
    (0..size).map(|i| (i % 251) as u8).collect()
}

/// Waits until `matches` accepts an event. Fails after [`WAIT`], so a stalled
/// download reports what it was waiting for instead of hanging the suite.
pub async fn wait_for_event(
    events: &mut broadcast::Receiver<DownloadEvent>,
    what: &str,
    mut matches: impl FnMut(&DownloadEvent) -> bool,
) -> DownloadEvent {
    let wait = async {
        loop {
            match events.recv().await {
                Ok(event) if matches(&event) => return event,
                Ok(_) | Err(broadcast::error::RecvError::Lagged(_)) => continue,
                Err(e) => panic!("event channel closed while waiting for {what}: {e}"),
            }
        }
    };
    tokio::time::timeout(WAIT, wait)
        .await
        .unwrap_or_else(|_| panic!("did not observe {what} within {WAIT:?}"))
}

/// Answers a request that expects a reply with the context it was given
/// unchanged. Fire-and-forget requests are dropped.
pub fn pass_through(request: ScriptRequest) {
    match request {
        ScriptRequest::BeforeRequest { ctx, response, .. } => {
            let _ = response.send((ctx, Ok(())));
        }
        ScriptRequest::HeadersReceived { response, .. } => {
            let _ = response.send(Ok(()));
        }
        ScriptRequest::Completed { ctx, response, .. } => {
            let _ = response.send((ctx, Ok(())));
        }
        ScriptRequest::AuthRequired { ctx, response, .. } => {
            let _ = response.send((ctx, Ok(())));
        }
        _ => {}
    }
}

/// Runs `handler` on its own thread for every request the engine sends. The
/// thread ends when the last sender is dropped. A panic in `handler` does not
/// fail the test, so a handler reports what it saw through a channel or a
/// shared `Vec` and the test asserts on that.
pub fn spawn_script_responder(
    mut handler: impl FnMut(ScriptRequest) + Send + 'static,
) -> mpsc::Sender<ScriptRequest> {
    let (tx, rx) = mpsc::channel();
    std::thread::spawn(move || {
        while let Ok(request) = rx.recv() {
            handler(request);
        }
    });
    tx
}

/// HEAD and GET for `file_path`, with a known length and range support.
pub async fn setup_mock_file_server(file_path: &str, content: Vec<u8>) -> MockServer {
    let server = MockServer::start().await;
    Mock::given(method("HEAD"))
        .and(path(file_path))
        .respond_with(
            ResponseTemplate::new(200)
                .append_header("Content-Length", content.len().to_string())
                .append_header("Accept-Ranges", "bytes"),
        )
        .mount(&server)
        .await;
    Mock::given(method("GET"))
        .and(path(file_path))
        .respond_with(
            ResponseTemplate::new(200)
                .set_body_bytes(content.clone())
                .append_header("Content-Length", content.len().to_string()),
        )
        .mount(&server)
        .await;
    server
}

/// Like [`setup_mock_file_server`] for any path, but the GET answers only
/// after `delay`, so a download started against it stays active meanwhile.
pub async fn setup_slow_mock_server(content: Vec<u8>, delay: Duration) -> MockServer {
    let server = MockServer::start().await;
    Mock::given(method("HEAD"))
        .respond_with(
            ResponseTemplate::new(200)
                .append_header("Content-Length", content.len().to_string())
                .append_header("Accept-Ranges", "bytes"),
        )
        .mount(&server)
        .await;
    Mock::given(method("GET"))
        .respond_with(
            ResponseTemplate::new(200)
                .set_body_bytes(content.clone())
                .append_header("Content-Length", content.len().to_string())
                .set_delay(delay),
        )
        .mount(&server)
        .await;
    server
}

/// What a [`ChunkServer`] sends for every GET.
#[derive(Clone)]
pub struct ChunkPlan {
    pub chunks: usize,
    pub chunk_len: usize,
    /// Pause between two chunks.
    pub delay: Duration,
    /// Send `Content-Length`. Without it the body ends when the connection
    /// closes.
    pub advertise_length: bool,
    /// Close the connection after this many chunks although the full length
    /// was advertised.
    pub cut_after: Option<usize>,
}

/// A local HTTP server that sends its body in timed chunks, which wiremock
/// cannot do. Answers every path; HEAD gets the headers only.
pub struct ChunkServer {
    pub url: String,
    /// Most GETs that were in progress at the same time.
    pub peak_gets: Arc<AtomicUsize>,
    task: JoinHandle<()>,
}

impl Drop for ChunkServer {
    fn drop(&mut self) {
        self.task.abort();
    }
}

pub async fn start_chunk_server(plan: ChunkPlan) -> ChunkServer {
    let listener = TcpListener::bind("127.0.0.1:0")
        .await
        .expect("bind local port");
    let url = format!("http://{}", listener.local_addr().expect("local address"));
    let active = Arc::new(AtomicUsize::new(0));
    let peak_gets = Arc::new(AtomicUsize::new(0));
    let peak = peak_gets.clone();
    let task = tokio::spawn(async move {
        while let Ok((socket, _)) = listener.accept().await {
            tokio::spawn(serve_connection(
                socket,
                plan.clone(),
                active.clone(),
                peak.clone(),
            ));
        }
    });
    ChunkServer {
        url,
        peak_gets,
        task,
    }
}

async fn serve_connection(
    mut socket: TcpStream,
    plan: ChunkPlan,
    active: Arc<AtomicUsize>,
    peak: Arc<AtomicUsize>,
) {
    // A client that hangs up mid-transfer is expected, not an error.
    let _ = serve_request(&mut socket, &plan, &active, &peak).await;
}

async fn serve_request(
    socket: &mut TcpStream,
    plan: &ChunkPlan,
    active: &AtomicUsize,
    peak: &AtomicUsize,
) -> std::io::Result<()> {
    let mut request = Vec::new();
    let mut buf = [0u8; 1024];
    while !request.windows(4).any(|w| w == b"\r\n\r\n") {
        let n = socket.read(&mut buf).await?;
        if n == 0 {
            return Ok(());
        }
        request.extend_from_slice(&buf[..n]);
    }

    let mut head = String::from(
        "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nConnection: close\r\n",
    );
    if plan.advertise_length {
        head.push_str(&format!(
            "Content-Length: {}\r\n",
            plan.chunks * plan.chunk_len
        ));
    }
    head.push_str("\r\n");
    socket.write_all(head.as_bytes()).await?;
    if request.starts_with(b"HEAD") {
        return socket.shutdown().await;
    }

    peak.fetch_max(active.fetch_add(1, Ordering::SeqCst) + 1, Ordering::SeqCst);
    let sent = async {
        let chunk = vec![b'x'; plan.chunk_len];
        for i in 0..plan.chunks {
            if plan.cut_after == Some(i) {
                return Ok(());
            }
            socket.write_all(&chunk).await?;
            socket.flush().await?;
            if i + 1 < plan.chunks {
                tokio::time::sleep(plan.delay).await;
            }
        }
        socket.shutdown().await
    }
    .await;
    active.fetch_sub(1, Ordering::SeqCst);
    sent
}
