//! The task commands as a user runs them: the built binary against a throwaway
//! config directory, without a running host.

mod common;

use common::{TestEnv, generate_test_content, run, setup_mock_file_server};
use dwso::download::store;
use dwso::download::task::{DownloadStatus, DownloadTask};
use std::process::Output;
use uuid::Uuid;
use wiremock::MockServer;

const DEFAULT_FOLDER: &str = "default-folder";
const OTHER_FOLDER: &str = "other-folder";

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

/// Writes a `config.toml` that keeps every download inside the env, never
/// starts V8, and gives up on a failed download at once. It has two folders with
/// fixed keys, so tasks can be seeded without knowing a generated key.
fn configure(env: &TestEnv) {
    let downloads = env.downloads();
    let downloads = downloads.display();
    let config = format!(
        "[download]\n\
         default_directory = '{downloads}'\n\
         retry_count = 0\n\n\
         [scripts]\n\
         enabled = false\n\n\
         [folders.{DEFAULT_FOLDER}]\n\
         name = \"default\"\n\
         save_path = '{downloads}'\n\n\
         [folders.{OTHER_FOLDER}]\n\
         name = \"other\"\n\
         save_path = '{downloads}'\n"
    );
    std::fs::write(env.config.config_file(), config).expect("write config");
}

fn dwso(env: &TestEnv, args: &[&str]) -> Output {
    let mut command = env.command();
    command.args(args);
    run(command)
}

fn queue(env: &TestEnv) -> Vec<DownloadTask> {
    store::load(&env.config).expect("load queue.json")
}

fn seed(env: &TestEnv, status: DownloadStatus, folder: &str) -> DownloadTask {
    let mut task = DownloadTask::new("https://example.com/a.bin".to_string(), env.downloads());
    task.folder_id = folder.to_string();
    task.status = status;
    task
}

fn seed_queue(env: &TestEnv, tasks: &[DownloadTask]) {
    store::save(&env.config, tasks).expect("write queue.json");
}

/// Adds `url` and returns the id that `add -q` printed.
fn add_quiet(env: &TestEnv, url: &str) -> String {
    let output = dwso(env, &["add", "-q", url]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    stdout(&output).trim().to_string()
}

#[test]
fn add_writes_the_queue_and_prints_the_id_or_json() {
    let env = TestEnv::new();
    configure(&env);

    let id = add_quiet(&env, "https://example.com/a.bin");
    let id = Uuid::parse_str(&id).expect("quiet output is the task id");
    let tasks = queue(&env);
    assert_eq!(tasks.len(), 1);
    assert_eq!(tasks[0].id, id);
    assert_eq!(tasks[0].url, "https://example.com/a.bin");
    assert_eq!(tasks[0].status, DownloadStatus::Pending);

    let output = dwso(&env, &["add", "--json", "https://example.com/b.bin"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let json: serde_json::Value = serde_json::from_str(&stdout(&output)).expect("JSON output");
    let json_id = json["added"][0]["id"].as_str().expect("added id");
    assert!(queue(&env).iter().any(|t| t.id.to_string() == json_id));
    assert_eq!(json["skipped"].as_array().map(Vec::len), Some(0));

    let output = dwso(&env, &["list"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(
        stdout(&output).contains(&id.to_string()),
        "{}",
        stdout(&output)
    );
}

#[test]
fn add_expands_ranges_and_an_invalid_range_or_url_is_invalid_input() {
    let env = TestEnv::new();
    configure(&env);

    let output = dwso(&env, &["add", "-q", "https://example.com/f[1-3].zip"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert_eq!(stdout(&output).lines().count(), 3);
    assert_eq!(queue(&env).len(), 3);

    for url in ["https://example.com/f[5-1].zip", "not a url", ""] {
        let output = dwso(&env, &["add", url]);
        assert_eq!(exit_code(&output), 3, "{url:?}: {}", stderr(&output));
        assert!(
            stderr(&output).contains("Skipping invalid URL"),
            "{}",
            stderr(&output)
        );
    }
    assert_eq!(queue(&env).len(), 3);

    let output = dwso(
        &env,
        &["add", "--no-expand", "https://example.com/f[5-1].zip"],
    );
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert_eq!(queue(&env).len(), 4);

    let output = dwso(&env, &["add", "--immediate", "https://example.com/x"]);
    assert_eq!(exit_code(&output), 3, "{}", stderr(&output));
    let output = dwso(
        &env,
        &["add", "--folder", "no-such-folder", "https://example.com/x"],
    );
    assert_eq!(exit_code(&output), 3, "{}", stderr(&output));
    let output = dwso(
        &env,
        &["add", "--header", "no colon", "https://example.com/x"],
    );
    assert_eq!(exit_code(&output), 3, "{}", stderr(&output));
    assert_eq!(queue(&env).len(), 4);
}

#[test]
fn status_redacts_credentials_unless_asked_not_to() {
    let env = TestEnv::new();
    configure(&env);
    let output = dwso(
        &env,
        &[
            "add",
            "-q",
            "--header",
            "Cookie: sid=SECRET",
            "--header",
            "X-Plain: visible",
            "--referrer",
            "https://example.org/ref",
            "https://example.com/a.bin",
        ],
    );
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let id = stdout(&output).trim().to_string();

    let output = dwso(&env, &["status", "--json", &id]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let text = stdout(&output);
    assert!(!text.contains("SECRET"), "{text}");
    assert!(
        text.contains("<redacted>") && text.contains("visible"),
        "{text}"
    );
    assert!(text.contains("https://example.org/ref"), "{text}");

    let output = dwso(&env, &["status", "--json", "--show-secrets", &id]);
    assert!(
        stdout(&output).contains("sid=SECRET"),
        "{}",
        stdout(&output)
    );

    // `list --json` masks the same way, and the queue file keeps the real value.
    let output = dwso(&env, &["list", "--json"]);
    assert!(!stdout(&output).contains("SECRET"), "{}", stdout(&output));
    assert_eq!(
        queue(&env)[0].headers.get("Cookie").map(String::as_str),
        Some("sid=SECRET")
    );

    let output = dwso(&env, &["status", &id]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(
        stdout(&output).contains(&format!("ID: {id}")),
        "{}",
        stdout(&output)
    );
}

#[test]
fn unknown_ids_exit_2_and_malformed_ids_exit_3() {
    let env = TestEnv::new();
    configure(&env);
    let unknown = Uuid::new_v4().to_string();
    for args in [
        vec!["status", &unknown],
        vec!["pause", &unknown],
        vec!["remove", &unknown],
        vec!["priority", &unknown, "--set", "5"],
        vec!["move", &unknown, "--to-top"],
        vec!["modify", &unknown, "--clear-referrer"],
        vec!["wait", &unknown],
    ] {
        let output = dwso(&env, &args);
        assert_eq!(exit_code(&output), 2, "{args:?}: {}", stderr(&output));
    }
    for args in [
        vec!["status", "nope"],
        vec!["pause", "nope"],
        vec!["remove", "nope"],
        vec!["wait", "nope"],
        vec!["start", "nope", "--wait"],
        vec!["move", &unknown, "--before", "nope"],
        vec!["list", "--status", "bogus"],
        vec!["list", "--folder", "no-such-folder"],
    ] {
        let output = dwso(&env, &args);
        assert_eq!(exit_code(&output), 3, "{args:?}: {}", stderr(&output));
    }
}

#[tokio::test(flavor = "multi_thread", worker_threads = 2)]
async fn start_wait_exits_0_on_success_and_6_on_a_404() {
    let content = generate_test_content(4096);
    let ok_server = setup_mock_file_server("/ok.bin", content.clone()).await;
    // A server without any mock answers 404 to everything.
    let missing_server = MockServer::start().await;
    let env = TestEnv::new();
    configure(&env);

    let ok_url = format!("{}/ok.bin", ok_server.uri());
    let missing_url = format!("{}/missing.bin", missing_server.uri());
    let ok_id = add_quiet(&env, &ok_url);
    let missing_id = add_quiet(&env, &missing_url);

    // The blocking spawn must not stall the runtime that serves the mocks.
    let (output, file, failed, tasks) = tokio::task::spawn_blocking(move || {
        let output = dwso(&env, &["start", "--wait", &ok_id]);
        let file = std::fs::read(env.downloads().join("ok.bin"));
        let failed = dwso(&env, &["start", "--wait", &missing_id]);
        (output, file, failed, queue(&env))
    })
    .await
    .expect("spawned commands");

    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(
        stdout(&output).contains("Download completed"),
        "{}",
        stdout(&output)
    );
    assert_eq!(file.expect("downloaded file"), content);

    assert_eq!(exit_code(&failed), 6, "{}", stderr(&failed));
    assert!(
        stdout(&failed).contains("Download failed"),
        "{}",
        stdout(&failed)
    );
    // The terminal status is saved, so a later `status` or `wait` sees it.
    let task = tasks
        .iter()
        .find(|t| t.url == missing_url)
        .expect("failed task stays in the queue");
    assert_eq!(task.status, DownloadStatus::Error);
}

#[test]
fn start_without_wait_and_start_all_exit_5_and_change_nothing() {
    let env = TestEnv::new();
    configure(&env);
    let task = seed(&env, DownloadStatus::Pending, DEFAULT_FOLDER);
    seed_queue(&env, std::slice::from_ref(&task));

    let output = dwso(&env, &["start", &task.id.to_string()]);
    assert_eq!(exit_code(&output), 5, "{}", stderr(&output));
    assert!(stderr(&output).contains("--wait"), "{}", stderr(&output));
    let output = dwso(&env, &["start-all"]);
    assert_eq!(exit_code(&output), 5, "{}", stderr(&output));

    let tasks = queue(&env);
    assert_eq!(tasks.len(), 1);
    assert_eq!(tasks[0].status, DownloadStatus::Pending);
}

#[test]
fn wait_reports_a_final_task_and_exits_5_for_a_pending_one() {
    let env = TestEnv::new();
    configure(&env);
    let pending = seed(&env, DownloadStatus::Pending, DEFAULT_FOLDER);
    let paused = seed(&env, DownloadStatus::Paused, DEFAULT_FOLDER);
    let failed = seed(&env, DownloadStatus::Error, DEFAULT_FOLDER);
    seed_queue(&env, &[pending.clone(), paused.clone(), failed.clone()]);

    let output = dwso(&env, &["wait", &pending.id.to_string()]);
    assert_eq!(exit_code(&output), 5, "{}", stderr(&output));
    let output = dwso(&env, &["wait", &paused.id.to_string()]);
    assert_eq!(exit_code(&output), 7, "{}", stderr(&output));
    assert!(
        stdout(&output).contains("Download paused"),
        "{}",
        stdout(&output)
    );
    let output = dwso(&env, &["wait", "--json", &failed.id.to_string()]);
    assert_eq!(exit_code(&output), 6, "{}", stderr(&output));
    let json: serde_json::Value = serde_json::from_str(&stdout(&output)).expect("JSON output");
    assert_eq!(json["outcome"], "failed");
}

#[test]
fn clear_removes_only_the_requested_statuses_and_folder() {
    let env = TestEnv::new();
    configure(&env);
    let done_default = seed(&env, DownloadStatus::Completed, DEFAULT_FOLDER);
    let done_other = seed(&env, DownloadStatus::Completed, OTHER_FOLDER);
    let failed = seed(&env, DownloadStatus::Error, DEFAULT_FOLDER);
    let pending = seed(&env, DownloadStatus::Pending, DEFAULT_FOLDER);
    seed_queue(
        &env,
        &[
            done_default.clone(),
            done_other.clone(),
            failed.clone(),
            pending.clone(),
        ],
    );

    let output = dwso(
        &env,
        &["clear", "--status", "completed", "--folder", "other"],
    );
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(
        stdout(&output).contains("Removed 1 download(s)"),
        "{}",
        stdout(&output)
    );
    assert_eq!(queue(&env).len(), 3);

    let output = dwso(&env, &["clear", "--status", "completed"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(
        stdout(&output).contains("Removed 1 download(s)"),
        "{}",
        stdout(&output)
    );
    let ids: Vec<Uuid> = queue(&env).iter().map(|t| t.id).collect();
    assert_eq!(ids.len(), 2);
    assert!(ids.contains(&failed.id) && ids.contains(&pending.id));

    for args in [
        vec!["clear", "--status", "bogus"],
        vec!["clear", "--status", " , "],
        vec!["clear", "--status", "error", "--folder", "no-such-folder"],
    ] {
        let output = dwso(&env, &args);
        assert_eq!(exit_code(&output), 3, "{args:?}: {}", stderr(&output));
    }
    assert_eq!(queue(&env).len(), 2);
}

#[test]
fn batch_add_queues_the_listed_urls() {
    let env = TestEnv::new();
    configure(&env);
    let file = env.dir.path().join("urls.txt");
    std::fs::write(
        &file,
        "# a comment\n\nhttps://example.com/a[1-2]\n  https://example.com/b  \nnot a url\n",
    )
    .expect("write url list");
    let file = file.to_string_lossy().into_owned();

    let output = dwso(&env, &["batch-add", &file]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(
        stdout(&output).contains("Added 3 download(s)"),
        "{}",
        stdout(&output)
    );
    assert!(
        stderr(&output).contains("Skipping invalid URL: not a url"),
        "{}",
        stderr(&output)
    );
    assert_eq!(queue(&env).len(), 3);

    let missing = env.dir.path().join("missing.txt");
    let output = dwso(&env, &["batch-add", &missing.to_string_lossy()]);
    assert_eq!(exit_code(&output), 1, "{}", stderr(&output));
    assert!(
        stderr(&output).contains("File not found"),
        "{}",
        stderr(&output)
    );
    let output = dwso(&env, &["batch-add", "--folder", "no-such-folder", &file]);
    assert_eq!(exit_code(&output), 3, "{}", stderr(&output));
}

#[test]
fn modify_priority_move_pause_and_remove_update_the_queue() {
    let env = TestEnv::new();
    configure(&env);
    let first = add_quiet(&env, "https://example.com/first.bin");
    let second = add_quiet(&env, "https://example.com/second.bin");

    let output = dwso(
        &env,
        &[
            "modify",
            &first,
            "--header",
            "Authorization: Bearer SECRET",
            "--header",
            "X-Drop: 1",
            "--remove-header",
            "x-drop",
            "--referrer",
            "https://example.org/r",
        ],
    );
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(!stdout(&output).contains("SECRET"), "{}", stdout(&output));
    assert!(
        stdout(&output).contains("Authorization: <redacted>"),
        "{}",
        stdout(&output)
    );
    let tasks = queue(&env);
    let edited = tasks.iter().find(|t| t.id.to_string() == first).unwrap();
    assert_eq!(
        edited.headers.get("Authorization").map(String::as_str),
        Some("Bearer SECRET")
    );
    assert!(!edited.headers.contains_key("X-Drop"));
    assert_eq!(
        edited.headers.get("Referer").map(String::as_str),
        Some("https://example.org/r")
    );

    let output = dwso(&env, &["priority", &second, "--set", "200"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let output = dwso(&env, &["move", &second, "--to-top"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let tasks = queue(&env);
    assert_eq!(tasks[0].id.to_string(), second);
    assert_eq!(tasks[0].priority, 200);

    let output = dwso(&env, &["move", &second, "--folder", "other"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let tasks = queue(&env);
    let moved = tasks.iter().find(|t| t.id.to_string() == second).unwrap();
    assert_eq!(moved.folder_id, OTHER_FOLDER);

    let output = dwso(&env, &["pause", &first]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let tasks = queue(&env);
    let paused = tasks.iter().find(|t| t.id.to_string() == first).unwrap();
    assert_eq!(paused.status, DownloadStatus::Paused);

    let output = dwso(&env, &["pause-all"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert!(
        stdout(&output).contains("Paused 0 download(s)"),
        "{}",
        stdout(&output)
    );

    let output = dwso(&env, &["remove", &first]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    let tasks = queue(&env);
    assert_eq!(tasks.len(), 1);
    assert_eq!(tasks[0].id.to_string(), second);
}

#[test]
fn a_broken_queue_is_never_overwritten_and_mutations_are_refused() {
    let env = TestEnv::new();
    configure(&env);
    let content = "{\"version\": 2, \"tasks\": []}";
    std::fs::write(env.config.queue_file(), content).expect("write queue.json");
    let id = Uuid::new_v4().to_string();

    for args in [
        vec!["add", "https://example.com/a.bin"],
        vec!["pause", &id],
        vec!["clear", "--status", "pending"],
    ] {
        let output = dwso(&env, &args);
        assert_eq!(exit_code(&output), 1, "{args:?}: {}", stderr(&output));
        assert!(
            stderr(&output).contains("queue.json must be fixed first"),
            "{}",
            stderr(&output)
        );
    }
    // Reading still works, on an empty queue.
    let output = dwso(&env, &["list"]);
    assert_eq!(exit_code(&output), 0, "{}", stderr(&output));
    assert_eq!(
        std::fs::read_to_string(env.config.queue_file()).expect("read queue.json"),
        content
    );
}
