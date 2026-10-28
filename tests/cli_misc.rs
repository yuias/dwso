//! The configuration, folder, script, report, and data commands as a user runs
//! them: the built binary against a throwaway config directory, without a
//! running host.

mod common;

use common::{TestEnv, run};
use dwso::download::completion_log::CompletedEntry;
use dwso::download::store;
use dwso::download::task::{DownloadStatus, DownloadTask};
use std::io::{BufRead, BufReader, Write};
use std::path::Path;
use std::process::{Child, Output, Stdio};
use std::sync::mpsc;
use std::time::{Duration, Instant};

const DEFAULT_FOLDER: &str = "default-folder";
const OTHER_FOLDER: &str = "other-folder";

/// How long a test waits for output of a spawned `dwso logs -f`.
const FOLLOW_WAIT: Duration = Duration::from_secs(20);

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

/// Writes a `config.toml` that keeps every path inside the env and never starts
/// V8 (scripts off), with two folders under fixed keys.
fn configure(env: &TestEnv) {
    configure_with(env, "");
}

fn configure_with(env: &TestEnv, extra: &str) {
    let downloads = env.downloads();
    let downloads = downloads.display();
    let config = format!(
        "[download]\n\
         default_directory = '{downloads}'\n\
         retry_count = 0\n\n\
         [scripts]\n\
         enabled = false\n\
         {extra}\n\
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

fn ok(env: &TestEnv, args: &[&str]) -> Output {
    let output = dwso(env, args);
    assert_eq!(exit_code(&output), 0, "{args:?}: {}", stderr(&output));
    output
}

fn json(output: &Output) -> serde_json::Value {
    serde_json::from_str(&stdout(output))
        .unwrap_or_else(|e| panic!("not JSON ({e}): {}", stdout(output)))
}

fn seed(env: &TestEnv, status: DownloadStatus, folder: &str, url: &str) -> DownloadTask {
    let mut task = DownloadTask::new(url.to_string(), env.downloads());
    task.folder_id = folder.to_string();
    task.status = status;
    task
}

fn folders(env: &TestEnv) -> Vec<serde_json::Value> {
    json(&ok(env, &["folder", "list", "--json"]))
        .as_array()
        .expect("folder list is an array")
        .clone()
}

fn default_folders(env: &TestEnv) -> Vec<serde_json::Value> {
    folders(env)
        .into_iter()
        .filter(|f| f["name"] == "default")
        .collect()
}

fn write_file(path: &Path, content: &str) {
    std::fs::write(path, content).expect("write file");
}

#[test]
fn config_set_then_get_and_show() {
    let env = TestEnv::new();
    configure(&env);

    let output = ok(&env, &["config", "set", "download.max_concurrent", "5"]);
    assert!(
        stdout(&output).contains("Configuration updated: download.max_concurrent = 5"),
        "{}",
        stdout(&output)
    );
    assert_eq!(
        stdout(&ok(&env, &["config", "get", "download.max_concurrent"])).trim(),
        "5"
    );
    assert!(
        std::fs::read_to_string(env.config.config_file())
            .expect("read config")
            .contains("max_concurrent = 5")
    );

    assert_eq!(exit_code(&dwso(&env, &["config", "get", "no.such.key"])), 3);
    assert_eq!(
        exit_code(&dwso(
            &env,
            &["config", "set", "download.max_concurrent", "x"]
        )),
        3
    );
    // The alias reads the same setting as the full name.
    assert_eq!(
        stdout(&ok(&env, &["config", "get", "download.retry_delay"])).trim(),
        "5"
    );

    let shown = json(&ok(&env, &["config", "show", "--json"]));
    assert_eq!(shown["download"]["max_concurrent"], 5);
    assert!(shown["folders"][DEFAULT_FOLDER].is_object());
    assert!(stdout(&ok(&env, &["config", "show"])).contains("max_concurrent = 5"));
}

#[test]
fn config_show_hides_the_hidden_script_factor_and_masks_default_headers() {
    let env = TestEnv::new();
    configure_with(&env, "heap_limit_factor = 3.0\n");
    let mut config = std::fs::read_to_string(env.config.config_file()).expect("read config");
    config.push_str(&format!(
        "\n[folders.{OTHER_FOLDER}.default_headers]\nCookie = \"sid=SECRET\"\nX-Plain = \"visible\"\n"
    ));
    write_file(&env.config.config_file(), &config);

    for args in [&["config", "show"][..], &["config", "show", "--json"]] {
        let text = stdout(&ok(&env, args));
        assert!(!text.contains("heap_limit_factor"), "{text}");
        assert!(!text.contains("SECRET"), "{text}");
        assert!(text.contains("visible"), "{text}");
    }
    // Not a dotted key either.
    assert_eq!(
        exit_code(&dwso(&env, &["config", "get", "scripts.heap_limit_factor"])),
        3
    );
    // A later `config set` keeps the hidden setting in the file.
    ok(&env, &["config", "set", "download.retry_count", "2"]);
    let file = std::fs::read_to_string(env.config.config_file()).expect("read config");
    assert!(file.contains("heap_limit_factor = 3.0"), "{file}");
}

#[test]
fn broken_config_refuses_changes_until_an_import_replaces_it() {
    let env = TestEnv::new();
    let broken = "[download]\nretry_count = = 1\n";
    write_file(&env.config.config_file(), broken);

    let output = dwso(&env, &["config", "set", "download.retry_count", "2"]);
    assert_eq!(exit_code(&output), 1);
    assert!(stderr(&output).contains("config.toml must be fixed first"));
    assert_eq!(
        std::fs::read_to_string(env.config.config_file()).expect("read config"),
        broken
    );
    // Reading still works, on defaults.
    assert_eq!(
        exit_code(&dwso(&env, &["config", "get", "download.retry_count"])),
        0
    );

    // Replacing the file on purpose works, and says that nothing was kept.
    let input = env.dir.path().join("in.toml");
    write_file(&input, "[download]\nretry_count = 8\n");
    let output = ok(
        &env,
        &["import", "config", "--input", &input.display().to_string()],
    );
    assert!(
        stdout(&output).contains("Default folder: replaced (the current config.toml did not load"),
        "{}",
        stdout(&output)
    );
    assert_eq!(
        stdout(&ok(&env, &["config", "get", "download.retry_count"])).trim(),
        "8"
    );
}

#[test]
fn folder_create_list_show_config_delete() {
    let env = TestEnv::new();
    configure(&env);
    let path = env.dir.path().join("videos");
    let path_arg = path.display().to_string();

    let output = ok(
        &env,
        &[
            "folder",
            "create",
            "Videos",
            "--path",
            &path_arg,
            "--auto-start",
        ],
    );
    assert!(stdout(&output).contains("Created folder: Videos"));
    assert!(path.is_dir(), "the save path is created");
    let created: Vec<_> = folders(&env)
        .into_iter()
        .filter(|f| f["name"] == "Videos")
        .collect();
    assert_eq!(created.len(), 1);
    assert_eq!(created[0]["auto_start_downloads"], true);
    let key = created[0]["id"].as_str().expect("folder id").to_string();

    // The same name again is invalid input; a missing folder is not found.
    assert_eq!(
        exit_code(&dwso(
            &env,
            &["folder", "create", "Videos", "--path", &path_arg]
        )),
        3
    );
    assert_eq!(exit_code(&dwso(&env, &["folder", "show", "nope"])), 2);

    ok(
        &env,
        &["folder", "config", "Videos", "--set", "max_concurrent=2"],
    );
    let shown = json(&ok(&env, &["folder", "show", "Videos", "--json"]));
    assert_eq!(shown["id"], key.as_str());
    assert_eq!(shown["max_concurrent"], 2);
    assert_eq!(
        exit_code(&dwso(
            &env,
            &["folder", "config", "Videos", "--set", "max_concurrent=99"]
        )),
        3
    );
    assert_eq!(
        exit_code(&dwso(
            &env,
            &["folder", "config", "Videos", "--set", "nonsense"]
        )),
        3
    );

    // The default folder cannot be deleted; others can, and their files stay.
    assert_eq!(exit_code(&dwso(&env, &["folder", "delete", "default"])), 3);
    ok(&env, &["folder", "delete", &key]);
    assert!(folders(&env).iter().all(|f| f["name"] != "Videos"));
    assert!(path.is_dir());
    assert_eq!(exit_code(&dwso(&env, &["folder", "delete", &key])), 2);
}

#[test]
fn export_queue_then_import_queue_restores_the_tasks_in_another_config_dir() {
    let source = TestEnv::new();
    configure(&source);
    let mut running = seed(
        &source,
        DownloadStatus::Downloading,
        DEFAULT_FOLDER,
        "https://example.com/a.bin",
    );
    running
        .headers
        .insert("Cookie".to_string(), "sid=SECRET".to_string());
    let done = seed(
        &source,
        DownloadStatus::Completed,
        OTHER_FOLDER,
        "https://example.com/b.bin",
    );
    store::save(&source.config, &[running.clone(), done.clone()]).expect("seed queue");

    let out_dir = tempfile::TempDir::new().expect("temp dir");
    let file = out_dir.path().join("queue-export.json");
    let file_arg = file.display().to_string();
    let output = ok(&source, &["export", "queue", "--output", &file_arg]);
    assert!(
        stdout(&output).contains("Exported 2 task(s)"),
        "{}",
        stdout(&output)
    );
    // Same shape queue.json has.
    let exported: serde_json::Value =
        serde_json::from_str(&std::fs::read_to_string(&file).expect("read export")).expect("JSON");
    assert_eq!(exported["version"], 1);
    assert_eq!(exported["tasks"].as_array().map(Vec::len), Some(2));

    let target = TestEnv::new();
    configure(&target);
    let output = ok(&target, &["import", "queue", "--input", &file_arg]);
    assert!(
        stdout(&output).contains("Imported 2 task(s)"),
        "{}",
        stdout(&output)
    );
    let restored = store::load(&target.config).expect("load imported queue");
    assert_eq!(restored.len(), 2);
    let restored_running = restored
        .iter()
        .find(|t| t.id == running.id)
        .expect("running task imported");
    // Nothing runs in the importing process, so the status is not Downloading.
    assert_eq!(restored_running.status, DownloadStatus::Paused);
    assert_eq!(restored_running.headers["Cookie"], "sid=SECRET");
    assert!(restored.iter().any(|t| t.id == done.id));

    // Importing again adds nothing.
    let output = ok(&target, &["import", "queue", "--input", &file_arg]);
    assert!(stdout(&output).contains("Imported 0 task(s)"));
    assert!(stderr(&output).contains("Skipped 2 task(s) already in the queue"));

    // A missing file is an error; a file that is not a queue is invalid input.
    let missing = out_dir.path().join("missing.json").display().to_string();
    assert_eq!(
        exit_code(&dwso(&target, &["import", "queue", "--input", &missing])),
        1
    );
    let bad = out_dir.path().join("bad.json");
    write_file(&bad, "{\"version\":1,\"tasks\":[{\"id\":\"nope\"}]}");
    assert_eq!(
        exit_code(&dwso(
            &target,
            &["import", "queue", "--input", &bad.display().to_string()]
        )),
        3
    );
    assert_eq!(store::load(&target.config).expect("load").len(), 2);
}

#[test]
fn export_and_import_config_round_trip_between_config_dirs() {
    let source = TestEnv::new();
    configure(&source);
    ok(&source, &["config", "set", "download.retry_count", "7"]);
    let out_dir = tempfile::TempDir::new().expect("temp dir");
    let file = out_dir.path().join("config-export.toml");
    let file_arg = file.display().to_string();
    ok(&source, &["export", "config", "--output", &file_arg]);

    let target = TestEnv::new();
    configure(&target);
    let output = ok(
        &target,
        &[
            "import",
            "config",
            "--input",
            &file_arg,
            "--default-folder",
            "replace",
        ],
    );
    assert!(stdout(&output).contains("Default folder: replaced"));
    assert_eq!(
        stdout(&ok(&target, &["config", "get", "download.retry_count"])).trim(),
        "7"
    );
}

#[test]
fn import_config_default_folder_keep_and_replace() {
    const OTHER_KEY: &str = "11111111-1111-1111-1111-111111111111";
    let env = TestEnv::new();
    configure(&env);
    ok(
        &env,
        &["folder", "config", "default", "--set", "max_concurrent=2"],
    );
    let before = default_folders(&env);
    assert_eq!(before.len(), 1);
    assert_eq!(before[0]["id"], DEFAULT_FOLDER);

    let save = env.dir.path().display();
    let input = env.dir.path().join("in.toml");
    write_file(
        &input,
        &format!(
            "[download]\nretry_count = 8\n\n[folders.{OTHER_KEY}]\nname = \"default\"\nsave_path = '{save}/in'\n\n[folders.extra]\nname = \"Extra\"\nsave_path = '{save}/extra'\n"
        ),
    );
    let input_arg = input.display().to_string();

    // keep is the default: the current default folder survives under its key
    // with its settings, and the incoming one is dropped.
    let output = ok(&env, &["import", "config", "--input", &input_arg]);
    assert!(
        stdout(&output).contains(&format!("Default folder: kept {DEFAULT_FOLDER}")),
        "{}",
        stdout(&output)
    );
    let after = default_folders(&env);
    assert_eq!(after.len(), 1);
    assert_eq!(after[0]["id"], DEFAULT_FOLDER);
    assert_eq!(after[0]["max_concurrent"], 2);
    assert_eq!(folders(&env).len(), 2, "the default and Extra");
    assert_eq!(
        stdout(&ok(&env, &["config", "get", "download.retry_count"])).trim(),
        "8"
    );

    // replace writes the file as is.
    let output = ok(
        &env,
        &[
            "import",
            "config",
            "--input",
            &input_arg,
            "--default-folder",
            "replace",
        ],
    );
    assert!(stdout(&output).contains("Default folder: replaced"));
    let after = default_folders(&env);
    assert_eq!(after.len(), 1);
    assert_eq!(after[0]["id"], OTHER_KEY);
    assert!(after[0]["max_concurrent"].is_null());
}

#[test]
fn import_config_with_a_merged_result_that_does_not_validate_changes_nothing() {
    let env = TestEnv::new();
    // Scripts are on, so the processes below start a script executor.
    let downloads = env.downloads();
    write_file(
        &env.config.config_file(),
        &format!(
            "[download]
default_directory = '{0}'

[folders.{DEFAULT_FOLDER}]
name = \"default\"
save_path = '{0}'
scripts_enabled = true
",
            downloads.display()
        ),
    );
    let before = std::fs::read(env.config.config_file()).expect("read config");
    let input = env.dir.path().join("noscripts.toml");
    write_file(&input, "[scripts]\nenabled = false\n");
    let input_arg = input.display().to_string();

    let output = dwso(&env, &["import", "config", "--input", &input_arg]);
    assert_eq!(exit_code(&output), 3, "{}", stderr(&output));
    assert_eq!(
        std::fs::read(env.config.config_file()).expect("read"),
        before
    );
    ok(
        &env,
        &[
            "import",
            "config",
            "--input",
            &input_arg,
            "--default-folder",
            "replace",
        ],
    );
}

#[test]
fn reset_config_keeps_or_replaces_the_default_folder() {
    let env = TestEnv::new();
    configure(&env);
    ok(
        &env,
        &["folder", "config", "default", "--set", "max_concurrent=2"],
    );
    ok(&env, &["config", "set", "download.retry_count", "9"]);

    let output = ok(&env, &["test", "reset-config"]);
    assert!(
        stdout(&output).contains(&format!("Default folder: kept {DEFAULT_FOLDER}")),
        "{}",
        stdout(&output)
    );
    let all = folders(&env);
    assert_eq!(all.len(), 1, "{all:?}");
    assert_eq!(all[0]["id"], DEFAULT_FOLDER);
    assert_eq!(all[0]["max_concurrent"], 2);
    assert_eq!(
        stdout(&ok(&env, &["config", "get", "download.retry_count"])).trim(),
        "3"
    );

    let output = ok(
        &env,
        &["test", "reset-config", "--default-folder", "replace"],
    );
    assert!(stdout(&output).contains("Default folder: replaced"));
    let again = default_folders(&env);
    assert_eq!(again.len(), 1);
    assert_ne!(
        again[0]["id"], DEFAULT_FOLDER,
        "a new key is created on load"
    );
}

#[test]
fn a_bad_default_folder_value_is_invalid_input_and_changes_nothing() {
    let env = TestEnv::new();
    configure(&env);
    let before = std::fs::read(env.config.config_file()).expect("read config");
    let input = env.dir.path().join("in.toml");
    write_file(&input, "[download]\nretry_count = 8\n");
    let input_arg = input.display().to_string();
    let missing = env.dir.path().join("missing.toml").display().to_string();

    for args in [
        vec![
            "import",
            "config",
            "--input",
            &input_arg,
            "--default-folder",
            "both",
        ],
        vec![
            "import",
            "config",
            "--input",
            &input_arg,
            "--default-folder",
            "",
        ],
        vec!["test", "reset-config", "--default-folder", "KEEP"],
        // The value is checked before the input file is read.
        vec![
            "import",
            "config",
            "--input",
            &missing,
            "--default-folder",
            "x",
        ],
    ] {
        let output = dwso(&env, &args);
        assert_eq!(exit_code(&output), 3, "{args:?}: {}", stderr(&output));
        assert!(
            stderr(&output).contains("--default-folder"),
            "{}",
            stderr(&output)
        );
    }
    assert_eq!(
        std::fs::read(env.config.config_file()).expect("read"),
        before
    );
}

/// Writes lines of an app log in the shape `logging` produces.
fn write_log(path: &Path, levels: &[&str]) {
    let mut text = String::new();
    for (i, level) in levels.iter().enumerate() {
        text.push_str(&format!(
            "{{\"time\":\"2099-01-01T00:00:{i:02}Z\",\"level\":\"{level}\",\"msg\":\"seeded {i} {level}\"}}\n"
        ));
    }
    std::fs::create_dir_all(path.parent().expect("log dir")).expect("create logs dir");
    write_file(path, &text);
}

#[test]
fn logs_shows_the_last_lines_and_filters_by_minimum_level() {
    let env = TestEnv::new();
    configure(&env);
    // Named for a day far ahead, so it is the newest file whatever the clock
    // says and the process's own log lines go elsewhere.
    let log = env.config.logs_dir().join("app-2099-01-01.jsonl");
    write_log(
        &log,
        &[
            "DEBUG", "INFO", "INFO", "WARN", "INFO", "ERROR", "INFO", "INFO", "WARN", "INFO",
            "INFO", "INFO",
        ],
    );

    let output = ok(&env, &["logs", "-n", "5"]);
    assert_eq!(stdout(&output).lines().count(), 5, "{}", stdout(&output));
    assert!(
        stdout(&output)
            .lines()
            .last()
            .expect("last")
            .contains("seeded 11")
    );
    assert!(
        stderr(&output).contains("(5 lines shown)"),
        "{}",
        stderr(&output)
    );

    let output = ok(&env, &["logs", "--level", "warn", "-n", "50"]);
    let shown = stdout(&output);
    assert_eq!(shown.lines().count(), 3, "{shown}");
    assert!(
        !shown.contains("\"INFO\"") && !shown.contains("\"DEBUG\""),
        "{shown}"
    );

    let output = ok(&env, &["logs", "--level", "ERROR"]);
    assert_eq!(stdout(&output).lines().count(), 1, "{}", stdout(&output));

    let output = dwso(&env, &["logs", "--level", "loud"]);
    assert_eq!(exit_code(&output), 3, "{}", stderr(&output));
    assert_eq!(
        exit_code(&dwso(&env, &["logs", "-f", "--level", "loud"])),
        3
    );
}

/// A running `dwso logs -f`, killed when dropped so a failing test leaves no
/// process behind.
struct Follower {
    child: Child,
    lines: mpsc::Receiver<String>,
}

impl Follower {
    fn spawn(env: &TestEnv, args: &[&str]) -> Self {
        let mut command = env.command();
        command
            .args(args)
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::null());
        let mut child = command.spawn().expect("spawn dwso logs -f");
        let stdout = child.stdout.take().expect("stdout pipe");
        let (tx, lines) = mpsc::channel();
        // Ends at the end of the child's output, which also drops the sender
        // and wakes a waiting `next_line`.
        std::thread::spawn(move || {
            for line in BufReader::new(stdout).lines().map_while(Result::ok) {
                if tx.send(line).is_err() {
                    break;
                }
            }
        });
        Self { child, lines }
    }

    /// The next output line. Fails when the child exits first (its output
    /// ends) or after [`FOLLOW_WAIT`].
    fn next_line(&self, what: &str) -> String {
        let deadline = Instant::now() + FOLLOW_WAIT;
        let left = deadline.saturating_duration_since(Instant::now());
        match self.lines.recv_timeout(left) {
            Ok(line) => line,
            Err(mpsc::RecvTimeoutError::Timeout) => {
                panic!("no output within {FOLLOW_WAIT:?}: {what}")
            }
            Err(mpsc::RecvTimeoutError::Disconnected) => {
                panic!("dwso exited before it printed: {what}")
            }
        }
    }
}

impl Drop for Follower {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

fn append(path: &Path, text: &str) {
    let mut file = std::fs::OpenOptions::new()
        .append(true)
        .create(true)
        .open(path)
        .expect("open log for append");
    file.write_all(text.as_bytes()).expect("append to log");
}

#[test]
fn logs_follow_prints_new_lines_above_the_level_and_continues_on_the_next_day() {
    let env = TestEnv::new();
    configure(&env);
    let day1 = env.config.logs_dir().join("app-2098-01-01.jsonl");
    let day2 = env.config.logs_dir().join("app-2098-01-02.jsonl");
    write_log(&day1, &["INFO", "WARN"]);

    let follower = Follower::spawn(&env, &["logs", "-f", "--level", "warn"]);
    // The file is open at its end before this line is printed, so what the test
    // appends afterwards cannot be missed.
    let header = follower.next_line("the follow notice");
    assert!(header.contains("Following log file"), "{header}");

    append(
        &day1,
        "{\"time\":\"2098-01-01T01:00:00Z\",\"level\":\"INFO\",\"msg\":\"hidden\"}\n",
    );
    append(
        &day1,
        "{\"time\":\"2098-01-01T01:00:01Z\",\"level\":\"ERROR\",\"msg\":\"shown\"}\n",
    );
    // The INFO line came first and is filtered out, so the next one is ERROR.
    let line = follower.next_line("the appended ERROR line");
    assert!(line.contains("\"shown\""), "{line}");

    // The day changes: the next file is followed from its start.
    write_log(&day2, &["WARN"]);
    let line = follower.next_line("the first line of the next day's file");
    assert!(line.contains("seeded 0 WARN"), "{line}");
    append(
        &day2,
        "{\"time\":\"2098-01-02T01:00:00Z\",\"level\":\"WARN\",\"msg\":\"later\"}\n",
    );
    let line = follower.next_line("a line appended to the next day's file");
    assert!(line.contains("\"later\""), "{line}");
}

#[test]
fn history_and_stats_read_the_completion_log_only() {
    let env = TestEnv::new();
    configure(&env);
    let logs = env.config.logs_dir();
    std::fs::create_dir_all(&logs).expect("create logs dir");
    let line = |folder: &str, status: &str, secs: Option<i64>| {
        let mut task = seed(
            &env,
            DownloadStatus::Completed,
            folder,
            "https://example.com/a.bin",
        );
        task.started_at = secs.map(|_| chrono::Utc::now() - chrono::Duration::seconds(10));
        task.completed_at = secs.map(|_| chrono::Utc::now());
        let mut entry = CompletedEntry::from(&task);
        entry.status = status.to_string();
        serde_json::to_string(&entry).expect("encode entry")
    };
    let today = chrono::Utc::now().format("%Y%m%d");
    write_file(
        &logs.join("completed-20200101.jsonl"),
        &format!(
            "{}\n{}\n",
            line(DEFAULT_FOLDER, "completed", Some(10)),
            line(OTHER_FOLDER, "error", None)
        ),
    );
    write_file(
        &logs.join(format!("completed-{today}.jsonl")),
        &format!("{}\n", line(DEFAULT_FOLDER, "completed", Some(10))),
    );
    // An app log line in the same directory must not be read as a completion.
    write_log(&logs.join("app-2099-01-01.jsonl"), &["INFO"]);
    store::save(
        &env.config,
        &[
            seed(
                &env,
                DownloadStatus::Pending,
                DEFAULT_FOLDER,
                "https://example.com/p",
            ),
            seed(
                &env,
                DownloadStatus::Paused,
                OTHER_FOLDER,
                "https://example.com/q",
            ),
        ],
    )
    .expect("seed queue");

    let all = json(&ok(&env, &["history", "--json"]));
    assert_eq!(all.as_array().map(Vec::len), Some(3));
    let today_only = json(&ok(&env, &["history", "--today", "--json"]));
    assert_eq!(today_only.as_array().map(Vec::len), Some(1));
    let other = json(&ok(&env, &["history", "--folder", OTHER_FOLDER, "--json"]));
    assert_eq!(other.as_array().map(Vec::len), Some(1));
    assert!(
        stdout(&ok(&env, &["history", "--folder", "none-such"]))
            .contains("No completion history found")
    );
    assert!(stdout(&ok(&env, &["history"])).contains("Completion History (3 entries)"));

    let stats = json(&ok(&env, &["stats", "--json"]));
    assert_eq!(stats["queue"]["total"], 2);
    assert_eq!(stats["queue"]["pending"], 1);
    assert_eq!(stats["queue"]["paused"], 1);
    assert_eq!(stats["history"]["completed"], 2);
    assert_eq!(stats["history"]["errors"], 1);
    assert!(
        stats["history"]["avg_duration_secs"]
            .as_f64()
            .expect("average")
            > 5.0
    );
    let stats = json(&ok(&env, &["stats", "--folder", OTHER_FOLDER, "--json"]));
    assert_eq!(stats["history"]["errors"], 1);
    assert_eq!(stats["history"]["completed"], 0);
    assert!(stdout(&ok(&env, &["stats"])).contains("Download Statistics"));
}

#[test]
fn debug_commands_report_the_queue_and_the_configuration() {
    let env = TestEnv::new();
    configure(&env);
    let task = seed(
        &env,
        DownloadStatus::Pending,
        DEFAULT_FOLDER,
        "https://example.com/a.bin",
    );
    let id = task.id.to_string();
    store::save(&env.config, &[task]).expect("seed queue");

    let state = json(&ok(&env, &["debug", "manager-state", "--json"]));
    assert_eq!(state["total_tasks"], 1);
    assert_eq!(state["task_ids"][0], id.as_str());
    let slots = json(&ok(&env, &["debug", "folder-slots", "--json"]));
    assert_eq!(slots[DEFAULT_FOLDER]["total"], 1);
    assert!(stdout(&ok(&env, &["debug", "task", &id])).contains(&format!("ID: {id}")));
    assert_eq!(
        json(&ok(&env, &["debug", "task", &id, "--json"]))["id"],
        id.as_str()
    );
    assert_eq!(
        exit_code(&dwso(
            &env,
            &["debug", "task", &uuid::Uuid::new_v4().to_string()]
        )),
        2
    );
    assert_eq!(exit_code(&dwso(&env, &["debug", "task", "nope"])), 3);
    assert_eq!(
        json(&ok(&env, &["debug", "check-queue", "--json"]))["is_valid"],
        true
    );
    ok(&env, &["debug", "validate-config"]);

    // A queue that cannot be loaded is an issue, and exit code 1.
    write_file(&env.config.queue_file(), "not json");
    let output = dwso(&env, &["debug", "check-queue", "--json"]);
    assert_eq!(exit_code(&output), 1);
    assert_eq!(json(&output)["is_valid"], false);
    // A saved folder path that is gone is an issue too.
    std::fs::remove_dir_all(env.downloads()).expect("remove downloads");
    let output = dwso(&env, &["debug", "validate-config"]);
    assert_eq!(exit_code(&output), 1);
    assert!(
        stdout(&output).contains("save path does not exist"),
        "{}",
        stdout(&output)
    );
}

#[test]
fn generate_tasks_and_reset_queue_write_queue_json() {
    let env = TestEnv::new();
    configure(&env);

    ok(
        &env,
        &[
            "test",
            "generate-tasks",
            "--count",
            "3",
            "--folder",
            "other",
        ],
    );
    let tasks = store::load(&env.config).expect("load queue");
    assert_eq!(tasks.len(), 3);
    assert!(tasks.iter().all(|t| t.folder_id == OTHER_FOLDER));
    assert_eq!(
        exit_code(&dwso(
            &env,
            &["test", "generate-tasks", "--count", "1", "--folder", "nope"]
        )),
        3
    );

    let output = ok(&env, &["test", "reset-queue"]);
    assert!(stdout(&output).contains("Removed all 3 task(s)"));
    assert!(store::load(&env.config).expect("load queue").is_empty());
}

#[test]
fn queue_commands_are_refused_when_queue_json_does_not_load() {
    let env = TestEnv::new();
    configure(&env);
    let broken = "{\"version\": 2, \"tasks\": []}";
    write_file(&env.config.queue_file(), broken);
    let out = env.dir.path().join("q.json");

    for args in [
        vec![
            "export",
            "queue",
            "--output",
            out.to_str().expect("utf-8 path"),
        ],
        vec!["test", "generate-tasks", "--count", "1"],
        vec!["test", "reset-queue"],
    ] {
        let output = dwso(&env, &args);
        assert_eq!(exit_code(&output), 1, "{args:?}: {}", stderr(&output));
    }
    assert!(!out.exists());
    assert_eq!(
        std::fs::read_to_string(env.config.queue_file()).expect("read queue"),
        broken
    );
}

#[test]
fn scripts_list_enable_disable_and_test() {
    let env = TestEnv::new();
    // Scripts on: this is the one test that starts V8 in the spawned process.
    let downloads = env.downloads();
    write_file(
        &env.config.config_file(),
        &format!(
            "[download]\ndefault_directory = '{0}'\n\n[folders.{DEFAULT_FOLDER}]\nname = \"default\"\nsave_path = '{0}'\n",
            downloads.display()
        ),
    );
    let scripts = env.config.path().join("scripts");
    std::fs::create_dir_all(&scripts).expect("create scripts dir");
    write_file(
        &scripts.join("ua.js"),
        "dwso.on('beforeRequest', (ctx) => { ctx.headers['X-Test'] = '1'; ctx.headers['Cookie'] = 'sid=SECRET'; ctx.userAgent = 'Tester/1'; });",
    );
    write_file(&scripts.join("other.js"), "// no handlers");

    let listed = json(&ok(&env, &["script", "list", "--json"]));
    assert_eq!(listed.as_array().map(Vec::len), Some(2));
    assert!(
        listed
            .as_array()
            .expect("array")
            .iter()
            .all(|s| s["enabled"] == true)
    );

    let output = ok(&env, &["script", "disable", "other.js"]);
    assert!(stdout(&output).contains("Disabled script: other.js"));
    let enabled = json(&ok(&env, &["script", "list", "--enabled-only", "--json"]));
    assert_eq!(enabled.as_array().map(Vec::len), Some(1));
    assert_eq!(enabled[0]["name"], "ua.js");
    ok(&env, &["script", "enable", "other.js"]);
    assert_eq!(
        exit_code(&dwso(&env, &["script", "enable", "missing.js"])),
        2
    );
    assert_eq!(exit_code(&dwso(&env, &["script", "enable", "../ua.js"])), 3);

    let output = ok(
        &env,
        &[
            "script",
            "test",
            "ua.js",
            "--event",
            "beforeRequest",
            "--url",
            "https://example.com/f",
        ],
    );
    let text = stdout(&output);
    assert!(text.contains("Execution result: Continue"), "{text}");
    assert!(text.contains("X-Test: 1"), "{text}");
    assert!(text.contains("User-Agent: Tester/1"), "{text}");
    assert!(!text.contains("SECRET"), "{text}");
    let output = dwso(
        &env,
        &[
            "script",
            "test",
            "ua.js",
            "--event",
            "bogus",
            "--url",
            "https://example.com/f",
        ],
    );
    assert_eq!(exit_code(&output), 3);

    let output = ok(&env, &["script", "reload"]);
    assert!(stdout(&output).contains("nothing to reload"));
}
