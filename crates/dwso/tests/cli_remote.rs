//! Routing and the headless daemon, as a user runs them: the built binary
//! against a throwaway config directory and a unique control pipe.
//!
//! Every daemon is a child process that is killed when its guard drops, so a
//! failing test cannot leave one running.

mod common;

use common::{TestEnv, generate_test_content, run, setup_mock_file_server, setup_slow_mock_server};
use dwso::download::store;
use dwso::download::task::{DownloadStatus, DownloadTask};
use std::io::{BufRead, BufReader};
use std::process::{Child, ExitStatus, Output, Stdio};
use std::sync::mpsc::{self, RecvTimeoutError};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tokio::runtime::Runtime;
use uuid::Uuid;

const DEFAULT_FOLDER: &str = "default-folder";
/// How long a test waits for the daemon to reach a state it was asked to reach.
const WAIT: Duration = Duration::from_secs(20);

fn stdout(output: &Output) -> String {
    String::from_utf8_lossy(&output.stdout).into_owned()
}

fn stderr(output: &Output) -> String {
    String::from_utf8_lossy(&output.stderr).into_owned()
}

fn exit_code(output: &Output) -> i32 {
    output
        .status
        .code()
        .unwrap_or_else(|| panic!("no exit code: {}", stderr(output)))
}

/// Writes a `config.toml` with scripts off (no V8 start), no retries, and the
/// given folders, each `(key, name, auto_start)`, all saving into the env.
fn configure(env: &TestEnv, download_extra: &str, folders: &[(&str, &str, bool)]) {
    let downloads = env.downloads();
    let downloads = downloads.display();
    let mut config = format!(
        "[download]\n\
         default_directory = '{downloads}'\n\
         retry_count = 0\n\
         {download_extra}\n\n\
         [scripts]\n\
         enabled = false\n"
    );
    for (key, name, auto_start) in folders {
        config.push_str(&format!(
            "\n[folders.{key}]\n\
             name = \"{name}\"\n\
             save_path = '{downloads}'\n\
             auto_start_downloads = {auto_start}\n"
        ));
    }
    std::fs::write(env.config.config_file(), config).expect("write config");
}

fn configure_default(env: &TestEnv) {
    configure(env, "", &[(DEFAULT_FOLDER, "default", false)]);
}

fn dwso(env: &TestEnv, args: &[&str]) -> Output {
    let mut command = env.command();
    command.args(args);
    run(command)
}

fn pending_task(env: &TestEnv, url: &str, folder: &str) -> DownloadTask {
    let mut task = DownloadTask::new(url.to_string(), env.downloads());
    task.folder_id = folder.to_string();
    task
}

fn seed_queue(env: &TestEnv, tasks: &[DownloadTask]) {
    store::save(&env.config, tasks).expect("write queue.json");
}

/// Status of a task as the daemon reports it through `list --json`.
fn listed_status(env: &TestEnv, id: Uuid) -> Option<String> {
    let output = dwso(env, &["list", "--json"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let tasks: Vec<serde_json::Value> = serde_json::from_str(&stdout(&output)).expect("list JSON");
    tasks
        .iter()
        .find(|t| t["id"] == id.to_string())
        .and_then(|t| t["status"].as_str().map(str::to_string))
}

/// A running `dwso --headless`, killed when dropped.
struct Daemon {
    child: Child,
    lines: mpsc::Receiver<String>,
    stderr: Arc<Mutex<String>>,
}

impl Daemon {
    /// Starts the daemon and returns once it printed its banner, which it does
    /// after the pipe is served and the first auto-start sweep ran. Fails if
    /// the process exits first (its output closes) or the banner is late.
    fn start(env: &TestEnv) -> Self {
        let mut command = env.command();
        command
            .arg("--headless")
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());
        let mut child = command.spawn().expect("spawn dwso --headless");

        // Both streams are read until they close so the child never blocks on
        // a full pipe.
        let stdout = child.stdout.take().expect("stdout pipe");
        let (tx, lines) = mpsc::channel();
        std::thread::spawn(move || {
            for line in BufReader::new(stdout).lines().map_while(Result::ok) {
                let _ = tx.send(line);
            }
        });
        let err = Arc::new(Mutex::new(String::new()));
        let err_sink = err.clone();
        let stderr = child.stderr.take().expect("stderr pipe");
        std::thread::spawn(move || {
            for line in BufReader::new(stderr).lines().map_while(Result::ok) {
                let mut sink = err_sink.lock().expect("stderr sink");
                sink.push_str(&line);
                sink.push('\n');
            }
        });

        let mut daemon = Self {
            child,
            lines,
            stderr: err,
        };
        let deadline = Instant::now() + WAIT;
        loop {
            let left = deadline.saturating_duration_since(Instant::now());
            match daemon.lines.recv_timeout(left) {
                Ok(line) if line.starts_with("dwso daemon running") => break,
                Ok(_) => {}
                Err(RecvTimeoutError::Disconnected) => {
                    // Output closes when the process exits.
                    let status = daemon.child.wait().expect("reap daemon");
                    panic!("daemon exited early ({status}): {}", daemon.stderr());
                }
                Err(RecvTimeoutError::Timeout) => {
                    panic!("daemon printed no banner: {}", daemon.stderr())
                }
            }
        }
        daemon
    }

    fn pid(&self) -> u32 {
        self.child.id()
    }

    fn stderr(&self) -> String {
        self.stderr.lock().expect("stderr sink").clone()
    }

    /// Polls `condition` until it holds. Fails at once if the daemon exited,
    /// since nothing can make the condition true then, and after [`WAIT`].
    fn wait_for(&mut self, what: &str, mut condition: impl FnMut() -> bool) {
        let deadline = Instant::now() + WAIT;
        loop {
            if condition() {
                return;
            }
            if let Some(status) = self.child.try_wait().expect("poll daemon") {
                panic!(
                    "daemon exited ({status}) while waiting for {what}: {}",
                    self.stderr()
                );
            }
            assert!(Instant::now() < deadline, "timed out waiting for {what}");
            std::thread::sleep(Duration::from_millis(50));
        }
    }

    /// The exit status of a daemon that was asked to stop.
    fn wait_exit(&mut self) -> ExitStatus {
        let deadline = Instant::now() + WAIT;
        loop {
            if let Some(status) = self.child.try_wait().expect("poll daemon") {
                return status;
            }
            assert!(
                Instant::now() < deadline,
                "daemon did not exit after it was asked to stop"
            );
            std::thread::sleep(Duration::from_millis(50));
        }
    }
}

impl Drop for Daemon {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

#[test]
fn routed_commands_reach_the_daemon_and_the_queue_is_saved_after_the_reply() {
    let env = TestEnv::new();
    configure_default(&env);
    let mut daemon = Daemon::start(&env);

    let output = dwso(&env, &["add", "-q", "https://example.com/a.bin"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let id: Uuid = stdout(&output).trim().parse().expect("task id");
    let output = dwso(
        &env,
        &[
            "add",
            "-q",
            "--header",
            "Cookie: sid=SECRET",
            "https://example.com/b.bin",
        ],
    );
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let secret_id = stdout(&output).trim().to_string();
    let output = dwso(&env, &["add", "--json", "https://example.com/c[1-2].bin"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let json: serde_json::Value = serde_json::from_str(&stdout(&output)).expect("add JSON");
    assert_eq!(json["added"].as_array().map(Vec::len), Some(2));
    let output = dwso(&env, &["add", "https://example.com/c[5-1].bin"]);
    assert_eq!(exit_code(&output), 3, "{}", stderr(&output));

    // The daemon answers from memory; the file follows the reply.
    let output = dwso(&env, &["list"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(
        stdout(&output).contains(&id.to_string()),
        "{}",
        stdout(&output)
    );
    daemon.wait_for("queue.json to hold the added tasks", || {
        store::load(&env.config).is_ok_and(|tasks| tasks.len() == 4)
    });

    let output = dwso(&env, &["status", &secret_id, "--json"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(!stdout(&output).contains("SECRET"), "{}", stdout(&output));
    let output = dwso(&env, &["status", &secret_id, "--json", "--show-secrets"]);
    assert!(stdout(&output).contains("SECRET"), "{}", stdout(&output));

    let id_text = id.to_string();
    for args in [
        &["priority", &id_text, "--set", "7"][..],
        &["move", &id_text, "--to-top"],
        &["modify", &id_text, "--header", "X-Plain: 1"],
        &["pause", &id_text],
        &["config", "set", "download.max_concurrent", "5"],
    ] {
        let output = dwso(&env, args);
        assert_eq!(exit_code(&output), 0, "{args:?}: {}", stderr(&output));
    }
    // `config get` is read-only and reads the file, which the daemon wrote
    // before it replied.
    let output = dwso(&env, &["config", "get", "download.max_concurrent"]);
    assert_eq!(stdout(&output).trim(), "5", "{}", stderr(&output));
    let output = dwso(&env, &["status", &id_text]);
    assert!(
        stdout(&output).contains("Status: Paused"),
        "{}",
        stdout(&output)
    );

    let output = dwso(&env, &["remove", &id_text]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    // Errors keep the code the standalone command would give.
    let output = dwso(&env, &["status", &id_text]);
    assert_eq!(exit_code(&output), 2, "{}", stderr(&output));
    let output = dwso(&env, &["status", "not-a-uuid"]);
    assert_eq!(exit_code(&output), 3, "{}", stderr(&output));

    let output = dwso(&env, &["daemon", "ping"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(
        stdout(&output).contains(&format!("pid {}", daemon.pid())),
        "{}",
        stdout(&output)
    );
    let output = dwso(&env, &["daemon", "status", "--json"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let status: serde_json::Value = serde_json::from_str(&stdout(&output)).expect("status JSON");
    assert_eq!(status["pid"], daemon.pid());
    assert_eq!(status["pipe_name"], env.pipe.as_str());
    assert_eq!(status["pending"], 3);
}

#[test]
fn commands_that_would_race_the_daemon_are_refused_with_exit_4() {
    let env = TestEnv::new();
    configure_default(&env);
    let seeded = pending_task(&env, "https://example.com/a.bin", DEFAULT_FOLDER);
    seed_queue(&env, std::slice::from_ref(&seeded));
    let daemon = Daemon::start(&env);
    let config_before = std::fs::read_to_string(env.config.config_file()).expect("read config");

    for args in [
        &["clear", "--status", "pending"][..],
        &["batch-add", "urls.txt"],
        &["folder", "create", "extra", "--path", "extra-dir"],
        &["import", "queue", "--input", "queue-export.json"],
        &["test", "reset-queue"],
    ] {
        let output = dwso(&env, args);
        assert_eq!(exit_code(&output), 4, "{args:?}: {}", stderr(&output));
        let err = stderr(&output);
        assert!(err.contains(&format!("pid {}", daemon.pid())), "{err}");
        assert!(err.contains("dwso daemon stop"), "{err}");
    }

    // Nothing was written behind the daemon's back.
    let output = dwso(&env, &["list", "--json"]);
    assert!(stdout(&output).contains(&seeded.id.to_string()));
    assert_eq!(
        std::fs::read_to_string(env.config.config_file()).expect("read config"),
        config_before
    );
    assert!(!env.dir.path().join("extra-dir").exists());
}

#[test]
fn a_second_headless_exits_4_before_loading_anything() {
    let env = TestEnv::new();
    // A config that does not parse is reported by every process that loads it,
    // so a second host that stays silent about it never loaded it.
    std::fs::write(env.config.config_file(), "[download]\nretry_count = = 1\n")
        .expect("write config");
    let daemon = Daemon::start(&env);
    assert!(
        daemon.stderr().contains("config.toml:2"),
        "{}",
        daemon.stderr()
    );

    let output = dwso(&env, &["--headless"]);

    assert_eq!(exit_code(&output), 4, "{}", stderr(&output));
    assert_eq!(
        stderr(&output).trim(),
        format!(
            "Error: dwso is already running (pid {}) for this config directory",
            daemon.pid()
        )
    );
    // The first daemon is untouched.
    let output = dwso(&env, &["daemon", "ping"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
}

#[test]
fn without_a_daemon_daemon_commands_exit_5_and_the_rest_run_standalone() {
    let env = TestEnv::new();
    configure_default(&env);

    for args in [
        &["daemon", "ping"][..],
        &["daemon", "status"],
        &["daemon", "stop"],
    ] {
        let output = dwso(&env, args);
        assert_eq!(exit_code(&output), 5, "{args:?}: {}", stderr(&output));
        assert!(
            stderr(&output).contains("dwso is not running"),
            "{}",
            stderr(&output)
        );
    }

    let output = dwso(&env, &["add", "-q", "https://example.com/a.bin"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let output = dwso(&env, &["list"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(stdout(&output).contains("a.bin"), "{}", stdout(&output));
    let output = dwso(&env, &["clear", "--status", "completed"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));

    // A pipe override that is not a pipe name is an error, never a fallback to
    // another name; commands that never touch the pipe do not care.
    for (args, code) in [
        (&["list"][..], 5),
        (&["--headless"], 1),
        (&["config", "show"], 0),
    ] {
        let mut command = env.command();
        command.args(args).env("DWSO_PIPE", "not-a-pipe-name");
        let output = run(command);
        assert_eq!(exit_code(&output), code, "{args:?}: {}", stderr(&output));
    }
}

#[test]
fn a_pending_task_in_an_auto_start_folder_starts_and_stop_saves_it_as_downloading() {
    let rt = Runtime::new().expect("runtime");
    // The GET answers long after the test is over, so the task stays active.
    let server = rt.block_on(setup_slow_mock_server(
        generate_test_content(1024),
        Duration::from_secs(120),
    ));
    let env = TestEnv::new();
    configure(&env, "", &[(DEFAULT_FOLDER, "default", true)]);
    let task = pending_task(&env, &format!("{}/slow.bin", server.uri()), DEFAULT_FOLDER);
    seed_queue(&env, std::slice::from_ref(&task));
    let mut daemon = Daemon::start(&env);

    // No command started it: the sweep at start-up did.
    daemon.wait_for("the sweep to start the task", || {
        listed_status(&env, task.id).as_deref() == Some("downloading")
    });

    let output = dwso(&env, &["daemon", "stop"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(
        stdout(&output).contains("dwso daemon stopped"),
        "{}",
        stdout(&output)
    );
    let status = daemon.wait_exit();
    assert_eq!(status.code(), Some(0), "{}", daemon.stderr());
    let saved = store::load(&env.config).expect("load queue.json");
    assert_eq!(saved.len(), 1);
    assert_eq!(saved[0].id, task.id);
    assert_eq!(saved[0].status, DownloadStatus::Downloading);

    // Stopped: the same commands now run standalone.
    let output = dwso(&env, &["daemon", "ping"]);
    assert_eq!(exit_code(&output), 5, "{}", stderr(&output));
}

#[test]
fn interrupted_downloads_resume_only_in_auto_start_folders() {
    let rt = Runtime::new().expect("runtime");
    let content = generate_test_content(4096);
    let server = rt.block_on(setup_mock_file_server("/resume.bin", content.clone()));
    let env = TestEnv::new();
    configure(
        &env,
        "",
        &[
            ("auto-folder", "auto", true),
            ("manual-folder", "manual", false),
        ],
    );
    let url = format!("{}/resume.bin", server.uri());
    let mut resumed = pending_task(&env, &url, "auto-folder");
    resumed.status = DownloadStatus::Downloading;
    let mut left = pending_task(&env, &format!("{}/left.bin", server.uri()), "manual-folder");
    left.status = DownloadStatus::Downloading;
    seed_queue(&env, &[resumed.clone(), left.clone()]);
    let _daemon = Daemon::start(&env);

    let output = dwso(&env, &["wait", &resumed.id.to_string(), "--timeout", "20"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert_eq!(
        std::fs::read(env.downloads().join("resume.bin")).expect("downloaded file"),
        content
    );
    assert_eq!(
        listed_status(&env, left.id).as_deref(),
        Some("paused"),
        "a task in a manual folder must wait for a user"
    );
}

#[test]
fn a_removed_task_frees_its_slot_and_the_waiting_download_of_another_folder_starts() {
    let rt = Runtime::new().expect("runtime");
    let slow = rt.block_on(setup_slow_mock_server(
        generate_test_content(1024),
        Duration::from_secs(120),
    ));
    let content = generate_test_content(2048);
    let fast = rt.block_on(setup_mock_file_server("/next.bin", content.clone()));
    let env = TestEnv::new();
    // One folder with running downloads at a time: the second folder's download
    // waits in the line until the first one is gone.
    configure(
        &env,
        "parallel_folder_count = 1",
        &[("a-folder", "a", true), ("b-folder", "b", true)],
    );
    let running = pending_task(&env, &format!("{}/slow.bin", slow.uri()), "a-folder");
    let waiting = pending_task(&env, &format!("{}/next.bin", fast.uri()), "b-folder");
    seed_queue(&env, &[running.clone(), waiting.clone()]);
    let mut daemon = Daemon::start(&env);
    daemon.wait_for("the first folder to start", || {
        listed_status(&env, running.id).as_deref() == Some("downloading")
    });
    // A waiting download has the status downloading too, but no slot yet.
    daemon.wait_for("the second folder's download to enter the line", || {
        listed_status(&env, waiting.id).as_deref() == Some("downloading")
    });
    assert!(!env.downloads().join("next.bin").exists());

    // Far inside the 30 s sweep interval: only the freed slot can start it.
    let output = dwso(&env, &["remove", &running.id.to_string()]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let output = dwso(&env, &["wait", &waiting.id.to_string(), "--timeout", "20"]);

    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert_eq!(
        std::fs::read(env.downloads().join("next.bin")).expect("downloaded file"),
        content
    );
}

#[test]
fn a_queue_that_failed_to_load_makes_the_daemon_refuse_changes_and_keep_the_file() {
    let env = TestEnv::new();
    configure_default(&env);
    let broken = "{\"version\": 2, \"tasks\": []}";
    std::fs::write(env.config.queue_file(), broken).expect("write queue");
    let mut daemon = Daemon::start(&env);
    assert!(
        daemon.stderr().contains("queue.json"),
        "{}",
        daemon.stderr()
    );

    let output = dwso(&env, &["add", "https://example.com/a.bin"]);
    assert_eq!(exit_code(&output), 1, "{}", stderr(&output));
    assert!(
        stderr(&output).contains("queue.json could not be loaded; fix it first"),
        "{}",
        stderr(&output)
    );
    // Reads still work.
    let output = dwso(&env, &["list"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));

    let output = dwso(&env, &["daemon", "stop"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert_eq!(daemon.wait_exit().code(), Some(0), "{}", daemon.stderr());
    assert_eq!(
        std::fs::read_to_string(env.config.queue_file()).expect("read queue"),
        broken
    );
}
