//! The command line as a user runs it: the built binary against a throwaway
//! config directory.

mod common;

use common::{TestEnv, run};
use std::ffi::OsStr;

fn stdout(output: &std::process::Output) -> String {
    String::from_utf8_lossy(&output.stdout).into_owned()
}

fn stderr(output: &std::process::Output) -> String {
    String::from_utf8_lossy(&output.stderr).into_owned()
}

/// Every line of every `logs/app-*.jsonl` in the env, parsed.
fn log_lines(env: &TestEnv) -> Vec<serde_json::Value> {
    let mut lines = Vec::new();
    let Ok(entries) = std::fs::read_dir(env.config.logs_dir()) else {
        return lines;
    };
    for entry in entries {
        let path = entry.expect("read log dir entry").path();
        let name = path.file_name().and_then(OsStr::to_str).unwrap_or_default();
        if name.starts_with("app-") && name.ends_with(".jsonl") {
            for line in std::fs::read_to_string(&path).expect("read log").lines() {
                lines.push(serde_json::from_str(line).expect("log line is JSON"));
            }
        }
    }
    lines
}

#[test]
fn command_points_at_the_env() {
    let env = TestEnv::new();
    let command = env.command();
    let args: Vec<_> = command.get_args().collect();
    assert_eq!(
        args,
        [OsStr::new("--config"), env.config.path().as_os_str()]
    );
    let pipe = command
        .get_envs()
        .find(|(name, _)| *name == OsStr::new("DWSO_PIPE"))
        .and_then(|(_, value)| value);
    assert_eq!(pipe, Some(OsStr::new(&env.pipe)));
    assert!(env.pipe.starts_with(r"\\.\pipe\dwso-test-"));
    // Plain `dwso` opens the window; this keeps it hidden and short.
    let frames = command
        .get_envs()
        .find(|(name, _)| *name == OsStr::new("DWSO_GUI_EXIT_AFTER_FRAMES"))
        .and_then(|(_, value)| value);
    assert_eq!(frames, Some(OsStr::new("1")));
}

#[test]
fn version_prints_version_and_build_hash() {
    let env = TestEnv::new();
    let output = run({
        let mut command = env.command();
        command.arg("--version");
        command
    });
    assert_eq!(output.status.code(), Some(0), "{}", stderr(&output));
    let text = stdout(&output);
    let text = text.trim_end();
    let prefix = format!("dwso {} (", env!("CARGO_PKG_VERSION"));
    assert!(
        text.starts_with(&prefix) && text.ends_with(')'),
        "unexpected version text {text:?}"
    );
}

#[test]
fn usage_errors_exit_with_2() {
    let env = TestEnv::new();
    for args in [
        &["--no-such-flag"][..],
        &["add"],
        &["move", "abc", "--to-top", "--to-bottom"],
        &["bridge", "install"],
        &["--tui", "--headless"],
        // The flag of the window's first versions is gone; plain `dwso` is the window.
        &["--gui"],
    ] {
        let output = run({
            let mut command = env.command();
            command.args(args);
            command
        });
        assert_eq!(
            output.status.code(),
            Some(2),
            "{args:?}: {}",
            stderr(&output)
        );
    }
}

#[test]
fn empty_config_path_is_a_usage_error_not_a_crash() {
    let env = TestEnv::new();
    let output = run({
        let mut command = env.command();
        // The later occurrence is the one that is rejected.
        command.args(["list", "--config", ""]);
        command
    });
    assert_eq!(output.status.code(), Some(2), "{}", stderr(&output));
    assert!(
        stderr(&output).contains("must not be empty"),
        "{}",
        stderr(&output)
    );
}

#[test]
fn help_names_the_window_the_tui_and_the_daemon() {
    let env = TestEnv::new();
    let output = run({
        let mut command = env.command();
        command.arg("--help");
        command
    });
    assert_eq!(output.status.code(), Some(0), "{}", stderr(&output));
    let text = stdout(&output);
    assert!(text.contains("opens the window"), "{text}");
    assert!(text.contains("--tui"), "{text}");
    assert!(text.contains("--headless"), "{text}");
    assert!(!text.contains("--gui"), "{text}");
}

#[test]
fn tui_refuses_to_start_on_a_broken_file() {
    // The error comes before the terminal is touched, so no TTY is needed.
    for file in ["config.toml", "queue.json"] {
        let env = TestEnv::new();
        std::fs::write(env.config.path().join(file), "{ not valid").expect("write broken file");
        let output = run({
            let mut command = env.command();
            command.arg("--tui");
            command
        });
        assert_eq!(output.status.code(), Some(1), "{file}: {}", stderr(&output));
        assert!(
            stderr(&output).contains(file),
            "{file}: {}",
            stderr(&output)
        );
    }
}

#[test]
fn plain_dwso_refuses_to_start_on_a_broken_file_before_any_window_exists() {
    // The error comes before the window loop is built. Stderr is a pipe, so
    // the error goes there and no message box opens.
    for file in ["config.toml", "queue.json"] {
        let env = TestEnv::new();
        std::fs::write(env.config.path().join(file), "{ not valid").expect("write broken file");
        // `-v` so that a drawn frame would be logged.
        let output = run({
            let mut command = env.command();
            command.arg("-v");
            command
        });
        assert_eq!(output.status.code(), Some(1), "{file}: {}", stderr(&output));
        assert!(
            stderr(&output).contains(file),
            "{file}: {}",
            stderr(&output)
        );
        assert!(
            !log_lines(&env)
                .iter()
                .any(|line| line["msg"] == "console detached" || line["msg"] == "first frame drawn"),
            "{file}: a window was opened"
        );
    }
}

#[test]
fn verbose_writes_a_trace_line_without_secrets() {
    let env = TestEnv::new();
    let add = [
        "add",
        "https://example.com/f",
        "--header",
        "Cookie: sid=SECRET",
        "--referrer",
        "https://example.org/SECRET-PATH",
    ];

    run({
        let mut command = env.command();
        command.args(add);
        command
    });
    let lines = log_lines(&env);
    assert!(!lines.is_empty(), "no log line was written");
    assert!(
        lines.iter().all(|l| l["level"] != "TRACE"),
        "TRACE lines without -v: {lines:?}"
    );

    run({
        let mut command = env.command();
        command.arg("-v").args(add);
        command
    });
    let lines = log_lines(&env);
    let trace = lines
        .iter()
        .find(|l| {
            l["level"] == "TRACE"
                && l["msg"]
                    .as_str()
                    .is_some_and(|m| m.contains("CLI arguments"))
        })
        .unwrap_or_else(|| panic!("no CLI arguments trace line in {lines:?}"));
    // The header name stays visible; the secret values never reach the file.
    assert!(trace["msg"].as_str().unwrap().contains("Cookie"));
    let all: String = lines.iter().map(|l| l.to_string()).collect();
    assert!(!all.contains("SECRET"), "{all}");
    assert!(lines.iter().all(|l| l["time"].is_string()));
}

#[test]
fn broken_config_is_reported_with_its_line_and_left_untouched() {
    let env = TestEnv::new();
    let content = "[download]\nmax_concurrent = 3\nretry_count = = 1\n";
    std::fs::write(env.config.config_file(), content).expect("write config");

    let output = run({
        let mut command = env.command();
        command.arg("list");
        command
    });

    // A read-only command still runs, on defaults.
    assert_eq!(output.status.code(), Some(0), "{}", stderr(&output));
    let err = stderr(&output);
    assert!(err.contains("config.toml:3:15"), "{err}");
    assert!(err.contains("commands that save are refused"), "{err}");
    assert_eq!(
        std::fs::read_to_string(env.config.config_file()).expect("read config"),
        content
    );
}

/// Without this setting, Windows opens a console window next to the program
/// when it is started from Explorer.
#[cfg(target_env = "msvc")]
#[test]
fn the_program_asks_windows_for_no_console_of_its_own() {
    let program = std::fs::read(env!("CARGO_BIN_EXE_dwso")).expect("read dwso.exe");
    let setting = b"consoleAllocationPolicy";
    assert!(program.windows(setting.len()).any(|part| part == setting));
}
