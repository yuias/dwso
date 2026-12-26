#![cfg(windows)]
//! The window as a process: plain `dwso` against a throwaway config directory
//! and pipe. No window is ever shown: `DWSO_GUI_EXIT_AFTER_FRAMES` keeps it
//! hidden, and every output is piped, so no message box can open either.

mod common;

use chrono::{DateTime, Utc};
use common::{TestEnv, run};
use dwso::ipc::client;
use dwso::ipc::protocol::{ControlRequest, ControlResponse};
use std::io::Read;
use std::process::{Child, ExitStatus, Stdio};
use std::time::{Duration, Instant, SystemTime};
use windows::Win32::Foundation::{HWND, LPARAM, WPARAM};
use windows::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GetWindowTextW, GetWindowThreadProcessId, IsWindowVisible, IsZoomed, PostMessageW,
    SMTO_ABORTIFHUNG, SendMessageTimeoutW, WM_CLOSE, WM_ENDSESSION, WM_QUERYENDSESSION,
};
use windows::core::BOOL;

const FRAMES: &str = "DWSO_GUI_EXIT_AFTER_FRAMES";
const URL: &str = "https://example.com/window.bin";

/// Far more frames than the run lasts: only a close, a shutdown or the 20 s
/// limit of a test ends it.
const MANY: &str = "100000";

fn write_config(env: &TestEnv) {
    std::fs::write(
        env.config.config_file(),
        format!(
            "[download]\ndefault_directory = '{}'\n[scripts]\nenabled = false\n",
            env.downloads().display()
        ),
    )
    .expect("write config");
}

fn gui(env: &TestEnv, frames: &str) -> std::process::Command {
    let mut command = env.command();
    command.arg("-v").env(FRAMES, frames);
    command
}

fn text(bytes: &[u8]) -> String {
    String::from_utf8_lossy(bytes).into_owned()
}

fn queue_modified(env: &TestEnv) -> SystemTime {
    std::fs::metadata(env.config.queue_file())
        .expect("queue.json exists")
        .modified()
        .expect("modification time")
}

fn queue_text(env: &TestEnv) -> String {
    std::fs::read_to_string(env.config.queue_file()).expect("read queue.json")
}

/// Every line of the log that has a `msg`, with its time.
fn log(env: &TestEnv) -> Vec<(DateTime<Utc>, serde_json::Value)> {
    let mut lines = Vec::new();
    for entry in std::fs::read_dir(env.config.logs_dir()).expect("log directory") {
        let path = entry.expect("log entry").path();
        for line in std::fs::read_to_string(path).expect("read log").lines() {
            let value: serde_json::Value = serde_json::from_str(line).expect("log line is JSON");
            let time = value["time"].as_str().expect("log time");
            lines.push((time.parse().expect("RFC 3339 time"), value));
        }
    }
    lines
}

fn logged(env: &TestEnv, msg: &str) -> bool {
    log(env).iter().any(|(_, line)| line["msg"] == msg)
}

/// A window process that is still running. It is killed if the test fails
/// before it ends.
struct Window {
    child: Child,
    stderr: Option<std::thread::JoinHandle<Vec<u8>>>,
    started: Instant,
}

impl Window {
    fn spawn(env: &TestEnv) -> Self {
        Self::spawn_for(env, MANY)
    }

    fn spawn_for(env: &TestEnv, frames: &str) -> Self {
        let mut command = gui(env, frames);
        command
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());
        let started = Instant::now();
        let mut child = command.spawn().expect("spawn dwso");
        // Read on their own threads, so that a chatty child never blocks on a
        // full pipe.
        let mut stdout = child.stdout.take().expect("stdout pipe");
        std::thread::spawn(move || std::io::copy(&mut stdout, &mut std::io::sink()));
        let mut stderr = child.stderr.take().expect("stderr pipe");
        let stderr = std::thread::spawn(move || {
            let mut buf = Vec::new();
            let _ = stderr.read_to_end(&mut buf);
            buf
        });
        Self {
            child,
            stderr: Some(stderr),
            started,
        }
    }

    /// Waits until the window process answers on its pipe.
    fn wait_for_pipe(&mut self, env: &TestEnv) {
        let runtime = tokio::runtime::Builder::new_current_thread()
            .enable_all()
            .build()
            .expect("runtime");
        let deadline = Instant::now() + Duration::from_secs(15);
        loop {
            let answer = runtime.block_on(client::send(
                &env.pipe,
                &ControlRequest::Ping,
                Some(Duration::from_secs(2)),
            ));
            if let Ok(ControlResponse::Pong { pid, .. }) = answer {
                assert_eq!(pid, self.child.id(), "another process answers the pipe");
                return;
            }
            assert!(
                self.child.try_wait().expect("poll dwso").is_none(),
                "the window ended before it served its pipe"
            );
            assert!(Instant::now() < deadline, "the pipe was not served in 15 s");
            std::thread::sleep(Duration::from_millis(50));
        }
    }

    /// The exit status and what the process wrote to stderr. Fails the test,
    /// and ends the process, if it runs longer than `within`.
    fn finish(mut self, within: Duration) -> (ExitStatus, String) {
        let deadline = Instant::now() + within;
        let status = loop {
            if let Some(status) = self.child.try_wait().expect("poll dwso") {
                break status;
            }
            assert!(
                Instant::now() < deadline,
                "dwso did not end within {within:?}"
            );
            std::thread::sleep(Duration::from_millis(20));
        };
        let stderr = self.stderr.take().expect("stderr reader").join().unwrap();
        (status, text(&stderr))
    }
}

impl Drop for Window {
    fn drop(&mut self) {
        if self.child.try_wait().ok().flatten().is_none() {
            let _ = self.child.kill();
            let _ = self.child.wait();
        }
    }
}

/// Adds `URL` through the window's pipe and waits until it is in the queue
/// file. Returns when the file was last written.
fn add_through_the_pipe(env: &TestEnv) -> SystemTime {
    let output = run({
        let mut command = env.command();
        command.args(["add", URL]);
        command
    });
    assert_eq!(output.status.code(), Some(0), "{}", text(&output.stderr));
    let deadline = Instant::now() + Duration::from_secs(5);
    while !queue_text(env).contains(URL) {
        assert!(
            Instant::now() < deadline,
            "the URL never reached queue.json"
        );
        std::thread::sleep(Duration::from_millis(20));
    }
    // Lets a save that is still running end, so that a later write is the last
    // save.
    std::thread::sleep(Duration::from_millis(300));
    queue_modified(env)
}

#[test]
fn three_frames_end_the_window_and_the_queue_is_saved() {
    let env = TestEnv::new();
    write_config(&env);

    let output = run(gui(&env, "3"));

    assert_eq!(output.status.code(), Some(0), "{}", text(&output.stderr));
    assert_eq!(text(&output.stderr), "");
    let queue: serde_json::Value = serde_json::from_str(&queue_text(&env)).expect("queue JSON");
    assert_eq!(queue["tasks"].as_array().map(Vec::len), Some(0));
    assert!(logged(&env, "console detached"));
    assert!(logged(&env, "first frame drawn"));
}

fn state_file(env: &TestEnv) -> std::path::PathBuf {
    env.config.path().join("gui-state.json")
}

fn state(env: &TestEnv) -> serde_json::Value {
    let text = std::fs::read_to_string(state_file(env)).expect("gui-state.json exists");
    serde_json::from_str(&text).expect("gui-state.json is JSON")
}

#[test]
fn the_window_state_is_read_at_the_start_and_written_at_the_exit() {
    let env = TestEnv::new();
    write_config(&env);
    assert!(!state_file(&env).exists());

    // A run with nothing saved leaves the defaults, and a readable file.
    let output = run(gui(&env, "3"));
    assert_eq!(output.status.code(), Some(0), "{}", text(&output.stderr));
    assert_eq!(state(&env)["width"], 1120.0);
    // What was not dragged is saved as `null`, so it follows the density.
    assert!(state(&env)["tree_width"].is_null());
    assert_eq!(
        state(&env)["columns"],
        serde_json::json!([null, null, null, null, null, null, null])
    );

    // The next run opens as the file says and writes it again. The size comes
    // from the window itself, so the window was created with it; a pane that
    // is hidden stays hidden.
    std::fs::write(
        state_file(&env),
        r#"{"width": 900, "height": 600, "tree_width": 250, "details": false,
            "columns": [91, 92, 93, 94, 95, 96, 97], "from_a_later_version": 1}"#,
    )
    .unwrap();
    let output = run(gui(&env, "3"));
    assert_eq!(output.status.code(), Some(0), "{}", text(&output.stderr));
    let saved = state(&env);
    assert!(
        (saved["width"].as_f64().unwrap() - 900.0).abs() < 1.0,
        "{saved}"
    );
    assert!(
        (saved["height"].as_f64().unwrap() - 600.0).abs() < 1.0,
        "{saved}"
    );
    assert_eq!(saved["tree_width"], 250.0);
    assert_eq!(saved["details"], false);
    assert_eq!(saved["log"], true);
    assert_eq!(
        saved["columns"],
        serde_json::json!([91.0, 92.0, 93.0, 94.0, 95.0, 96.0, 97.0])
    );
    assert!(saved.get("from_a_later_version").is_none());
}

#[test]
fn a_broken_state_file_is_logged_and_replaced_and_a_refused_start_leaves_it_alone() {
    let env = TestEnv::new();
    write_config(&env);
    std::fs::write(state_file(&env), "{not json").unwrap();

    let output = run(gui(&env, "3"));

    assert_eq!(output.status.code(), Some(0), "{}", text(&output.stderr));
    assert!(
        log(&env).iter().any(|(_, line)| line["msg"]
            .as_str()
            .is_some_and(|msg| msg.contains("gui-state.json") && msg.contains("defaults"))),
        "no log line about the broken file"
    );
    assert_eq!(state(&env)["width"], 1120.0);

    // A window that could not be started has no state to keep.
    std::fs::write(state_file(&env), r#"{"width": 900}"#).unwrap();
    let output = run({
        let mut command = gui(&env, "3");
        command.env("DWSO_GUI_REFUSE_START", "1");
        command
    });
    assert_eq!(output.status.code(), Some(1));
    assert_eq!(state(&env), serde_json::json!({"width": 900}));
}

#[test]
fn bad_input_ends_the_start_with_exit_1_and_names_the_cause() {
    let env = TestEnv::new();
    std::fs::write(env.config.config_file(), "[download\n").unwrap();
    let output = run(gui(&env, "3"));
    assert_eq!(output.status.code(), Some(1));
    assert!(text(&output.stderr).contains("config.toml"), "{output:?}");

    let env = TestEnv::new();
    write_config(&env);
    let output = run(gui(&env, "many"));
    assert_eq!(output.status.code(), Some(1));
    assert!(text(&output.stderr).contains(FRAMES), "{output:?}");
}

#[test]
fn a_graphics_start_that_fails_still_saves_the_queue() {
    let env = TestEnv::new();
    write_config(&env);
    let added = run({
        let mut command = env.command();
        command.args(["add", URL]);
        command
    });
    assert_eq!(added.status.code(), Some(0), "{}", text(&added.stderr));
    let before = queue_modified(&env);
    std::thread::sleep(Duration::from_millis(50));

    let output = run({
        let mut command = gui(&env, "3");
        command.env("DWSO_GUI_REFUSE_START", "1");
        command
    });

    assert_eq!(output.status.code(), Some(1));
    assert!(
        text(&output.stderr).contains("graphics start refused"),
        "{output:?}"
    );
    assert!(queue_text(&env).contains(URL));
    assert!(queue_modified(&env) > before, "the queue was not saved");
}

#[test]
fn a_running_window_serves_the_pipe_sleeps_when_idle_and_ends_on_shutdown() {
    let env = TestEnv::new();
    write_config(&env);
    let mut window = Window::spawn(&env);
    window.wait_for_pipe(&env);

    // A second start finds the pipe taken.
    let second = run(gui(&env, "3"));
    assert_eq!(second.status.code(), Some(4), "{}", text(&second.stderr));

    let saved = add_through_the_pipe(&env);
    // The change arrives as a snapshot and is drawn; after that nothing is.
    std::thread::sleep(Duration::from_millis(1000));
    let idle_from = Utc::now();
    std::thread::sleep(Duration::from_secs(4));
    let idle_until = Utc::now();

    let stopped = run({
        let mut command = env.command();
        command.args(["daemon", "stop"]);
        command
    });
    assert_eq!(stopped.status.code(), Some(0), "{}", text(&stopped.stderr));
    let started = window.started;
    let (status, stderr) = window.finish(Duration::from_secs(10));

    assert_eq!(status.code(), Some(0), "{stderr}");
    assert!(
        started.elapsed() < Duration::from_secs(19),
        "the 20 s limit ended the run, not the shutdown"
    );
    assert!(!logged(&env, "the test run reached its time limit"));
    assert!(queue_text(&env).contains(URL));
    assert!(
        queue_modified(&env) > saved,
        "the queue was not saved at the end"
    );
    assert_eq!(final_saves(&env), 1);

    let frames: Vec<_> = log(&env)
        .into_iter()
        .filter(|(_, line)| line["msg"] == "frame drawn")
        .map(|(time, _)| time)
        .collect();
    assert!(frames.len() >= 3, "the window drew {} frames", frames.len());
    let idle: Vec<_> = frames
        .iter()
        .filter(|&&time| time > idle_from && time < idle_until)
        .collect();
    assert!(
        idle.is_empty(),
        "{} frames while idle, the first at {:?}",
        idle.len(),
        idle[0]
    );
}

#[test]
fn a_configured_font_that_is_not_installed_is_logged_once_and_the_window_runs() {
    let env = TestEnv::new();
    std::fs::write(
        env.config.config_file(),
        format!(
            "[download]\ndefault_directory = '{}'\n[scripts]\nenabled = false\n\
             [gui]\nfont_family = 'No Such Family 7d2c'\nlog_font_family = 'No Such Mono 7d2c'\n",
            env.downloads().display()
        ),
    )
    .expect("write config");
    let mut window = Window::spawn(&env);
    window.wait_for_pipe(&env);
    // A second snapshot arrives with the same settings.
    add_through_the_pipe(&env);

    let deadline = Instant::now() + Duration::from_secs(10);
    let missing = |env: &TestEnv| {
        log(env)
            .into_iter()
            .filter(|(_, line)| {
                line["msg"]
                    .as_str()
                    .is_some_and(|msg| msg.contains("is not available") && msg.contains("No Such"))
            })
            .count()
    };
    while missing(&env) < 2 {
        assert!(
            Instant::now() < deadline,
            "the missing fonts were not logged"
        );
        std::thread::sleep(Duration::from_millis(50));
    }
    // Settled: nothing more arrives for the same settings.
    std::thread::sleep(Duration::from_millis(500));

    let stopped = run({
        let mut command = env.command();
        command.args(["daemon", "stop"]);
        command
    });
    assert_eq!(stopped.status.code(), Some(0), "{}", text(&stopped.stderr));
    let (status, stderr) = window.finish(Duration::from_secs(10));
    assert_eq!(status.code(), Some(0), "{stderr}");

    // One line for each of the two names, not one per snapshot.
    assert_eq!(missing(&env), 2);
    // The default fonts before the first frame, the configured ones with the
    // first snapshot, and nothing for the second.
    let installed = log(&env)
        .into_iter()
        .filter(|(_, line)| line["msg"] == "fonts installed")
        .count();
    assert_eq!(installed, 2);
}

/// The window titled "dwso" of the process.
fn window_of(pid: u32) -> Option<HWND> {
    struct Search {
        pid: u32,
        found: Option<HWND>,
    }
    unsafe extern "system" fn visit(hwnd: HWND, lparam: LPARAM) -> BOOL {
        // SAFETY: `lparam` is the `Search` that `window_of` keeps alive for the
        // whole enumeration.
        let search = unsafe { &mut *(lparam.0 as *mut Search) };
        let mut owner = 0;
        // SAFETY: plain queries of a window handle that the system just gave.
        unsafe { GetWindowThreadProcessId(hwnd, Some(&mut owner)) };
        if owner == search.pid {
            let mut title = [0u16; 16];
            // SAFETY: as above.
            let n = unsafe { GetWindowTextW(hwnd, &mut title) };
            if String::from_utf16_lossy(&title[..n.max(0) as usize]) == "dwso" {
                search.found = Some(hwnd);
            }
        }
        // Go on until the window is found.
        search.found.is_none().into()
    }
    let mut search = Search { pid, found: None };
    // SAFETY: the callback only reads and writes `search`, which outlives it.
    // Ending the enumeration early is reported as an error.
    let _ = unsafe { EnumWindows(Some(visit), LPARAM(&mut search as *mut Search as isize)) };
    search.found
}

/// The window is created when the loop starts, a moment after the pipe is up.
fn wait_for_window(window: &Window) -> HWND {
    let deadline = Instant::now() + Duration::from_secs(15);
    loop {
        if let Some(hwnd) = window_of(window.child.id()) {
            return hwnd;
        }
        assert!(Instant::now() < deadline, "the window never appeared");
        std::thread::sleep(Duration::from_millis(50));
    }
}

/// How often the final save of the queue ran, by its line in the log.
fn final_saves(env: &TestEnv) -> usize {
    log(env)
        .iter()
        .filter(|(_, line)| line["msg"] == "saving the queue at the end")
        .count()
}

#[test]
fn closing_the_window_ends_the_loop_and_saves_the_queue() {
    let env = TestEnv::new();
    write_config(&env);
    let mut window = Window::spawn(&env);
    window.wait_for_pipe(&env);
    let saved = add_through_the_pipe(&env);

    let hwnd = wait_for_window(&window);
    // What the close button of a window sends; the window is hidden, so no
    // pointer or key is involved.
    // SAFETY: posts a message to a window of the process that this test started.
    unsafe { PostMessageW(Some(hwnd), WM_CLOSE, WPARAM(0), LPARAM(0)) }.expect("post WM_CLOSE");

    let started = window.started;
    let (status, stderr) = window.finish(Duration::from_secs(10));

    assert_eq!(status.code(), Some(0), "{stderr}");
    assert!(
        started.elapsed() < Duration::from_secs(19),
        "the 20 s limit ended the run, not the close"
    );
    assert!(
        queue_modified(&env) > saved,
        "the queue was not saved at the end"
    );
    assert_eq!(final_saves(&env), 1);
}

#[test]
fn a_log_off_saves_the_queue_before_it_returns_and_the_end_that_follows_saves_nothing_more() {
    let env = TestEnv::new();
    write_config(&env);
    let mut window = Window::spawn(&env);
    window.wait_for_pipe(&env);
    let saved = add_through_the_pipe(&env);
    let hwnd = wait_for_window(&window);

    // What Windows sends to every window of a session that is ending. They go
    // to the window that this test started, and nowhere else.
    let send = |message, wparam| {
        let mut answer = 0usize;
        // SAFETY: a message without pointers, to a window of the process that
        // this test started; the call returns after 5 s at the latest.
        let sent = unsafe {
            SendMessageTimeoutW(
                hwnd,
                message,
                WPARAM(wparam),
                LPARAM(0),
                SMTO_ABORTIFHUNG,
                5000,
                Some(&mut answer),
            )
        };
        assert_ne!(sent.0, 0, "the window did not answer in 5 s");
        answer
    };
    assert_eq!(send(WM_QUERYENDSESSION, 0), 1, "the log-off is held up");
    // A cancelled log-off saves nothing.
    send(WM_ENDSESSION, 0);
    assert_eq!(queue_modified(&env), saved);
    assert_eq!(final_saves(&env), 0);

    send(WM_ENDSESSION, 1);
    // The save is done when the message returns, before the loop has ended.
    let at_log_off = queue_modified(&env);
    assert!(at_log_off > saved, "the queue was not saved at the log-off");
    assert_eq!(final_saves(&env), 1);

    // The window ends by itself after that, and does not save again.
    let (status, stderr) = window.finish(Duration::from_secs(10));
    assert_eq!(status.code(), Some(0), "{stderr}");
    assert_eq!(queue_modified(&env), at_log_off);
    assert_eq!(final_saves(&env), 1);
    assert!(queue_text(&env).contains(URL));
}

#[test]
fn a_test_run_with_the_tray_setting_shows_no_icon_and_closing_ends_the_loop() {
    let env = TestEnv::new();
    std::fs::write(
        env.config.config_file(),
        format!(
            "[download]\ndefault_directory = '{}'\n[scripts]\nenabled = false\n[gui]\non_close = 'tray'\n",
            env.downloads().display()
        ),
    )
    .expect("write config");
    let mut window = Window::spawn(&env);
    window.wait_for_pipe(&env);
    // A snapshot with the setting has to arrive before the close request is
    // judged by it.
    add_through_the_pipe(&env);
    std::thread::sleep(Duration::from_millis(500));
    let hwnd = wait_for_window(&window);

    // With an icon the window would hide and run on. A test run has none, so
    // the close button ends the loop, as the setting `ask` does with nothing
    // running.
    // SAFETY: posts a message to a window of the process that this test started.
    unsafe { PostMessageW(Some(hwnd), WM_CLOSE, WPARAM(0), LPARAM(0)) }.expect("post WM_CLOSE");
    let (status, stderr) = window.finish(Duration::from_secs(10));

    assert_eq!(status.code(), Some(0), "{stderr}");
    assert!(
        !log(&env).iter().any(|(_, line)| line["msg"]
            .as_str()
            .is_some_and(|msg| msg.contains("notification area"))),
        "the run tried to add an icon"
    );
    assert_eq!(final_saves(&env), 1);
}

#[test]
fn a_window_that_was_maximised_is_not_shown_in_a_test_run_and_its_state_comes_back() {
    let env = TestEnv::new();
    write_config(&env);
    std::fs::write(
        state_file(&env),
        r#"{"width": 900, "height": 600, "maximised": true}"#,
    )
    .unwrap();

    // The window is created normal and maximised only when it is first shown,
    // which a test run never does: a window that is created maximised is shown
    // by winit for a moment and stays maximised, also while it is hidden.
    // Looked at as often as possible until the end.
    let mut window = Window::spawn_for(&env, "3");
    let (mut polls, mut seen_visible, mut seen_zoomed) = (0, false, false);
    let deadline = Instant::now() + Duration::from_secs(15);
    while window.child.try_wait().expect("poll dwso").is_none() {
        assert!(Instant::now() < deadline, "the run did not end in 15 s");
        if let Some(hwnd) = window_of(window.child.id()) {
            polls += 1;
            // SAFETY: queries of a window handle that may have gone meanwhile.
            seen_visible |= unsafe { IsWindowVisible(hwnd) }.as_bool();
            seen_zoomed |= unsafe { IsZoomed(hwnd) }.as_bool();
        }
        std::thread::sleep(Duration::from_millis(1));
    }
    let (status, stderr) = window.finish(Duration::from_secs(10));

    assert_eq!(status.code(), Some(0), "{stderr}");
    assert!(polls > 0, "the window was never found");
    assert!(!seen_visible, "the window was visible during a test run");
    assert!(!seen_zoomed, "the window was maximised in a test run");
    // The state file keeps both the saved size to restore to and the wish to
    // start maximised, although nothing was maximised.
    let saved = state(&env);
    assert_eq!(saved["maximised"], true, "{saved}");
    assert!(
        (saved["width"].as_f64().unwrap() - 900.0).abs() < 1.0,
        "{saved}"
    );
    assert!(
        (saved["height"].as_f64().unwrap() - 600.0).abs() < 1.0,
        "{saved}"
    );
}

#[test]
fn windows_takes_the_row_of_the_menus_for_the_title_bar() {
    use windows::Win32::Foundation::{POINT, RECT};
    use windows::Win32::Graphics::Gdi::ClientToScreen;
    use windows::Win32::UI::HiDpi::{
        DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2, GetDpiForWindow, SetThreadDpiAwarenessContext,
    };
    use windows::Win32::UI::WindowsAndMessaging::{
        GetClientRect, GetWindowRect, HTCAPTION, HTCLIENT, HTCLOSE, HTMAXBUTTON, HTMINBUTTON,
        HTSYSMENU, HTTOP, WM_NCHITTEST,
    };
    // Without it Windows would give this thread scaled coordinates.
    // SAFETY: changes only what this thread is told.
    unsafe { SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) };

    let env = TestEnv::new();
    write_config(&env);
    let window = Window::spawn(&env);
    let hwnd = wait_for_window(&window);
    // SAFETY: a query of a window handle.
    let scale = unsafe { GetDpiForWindow(hwnd) } as f32 / 96.0;
    // What the window calls the point `x`, `y`, in points from the upper left of
    // its content; from the right edge if `x` is below 0.
    let hit = |x: f32, y: f32| {
        let (mut client, mut at) = (RECT::default(), POINT::default());
        let mut answer = 0;
        // SAFETY: queries of a window handle with valid out pointers.
        unsafe {
            GetClientRect(hwnd, &mut client).expect("client size");
            at.x = (x * scale) as i32 + if x < 0.0 { client.right } else { 0 };
            at.y = (y * scale) as i32;
            let _ = ClientToScreen(hwnd, &mut at);
            let lparam = LPARAM(((at.y << 16) | (at.x & 0xffff)) as isize);
            SendMessageTimeoutW(
                hwnd,
                WM_NCHITTEST,
                WPARAM(0),
                lparam,
                SMTO_ABORTIFHUNG,
                5000,
                Some(&mut answer),
            );
        }
        answer as u32
    };
    // The parts are known once a frame was drawn.
    let deadline = Instant::now() + Duration::from_secs(15);
    while hit(-20.0, 20.0) != HTCLOSE {
        assert!(Instant::now() < deadline, "the title bar never answered");
        std::thread::sleep(Duration::from_millis(50));
    }
    for (x, y, want) in [
        (-60.0, 20.0, HTMAXBUTTON),
        (-110.0, 20.0, HTMINBUTTON),
        (-200.0, 20.0, HTCAPTION),
        (-200.0, 1.0, HTTOP),
        (25.0, 20.0, HTSYSMENU),
        // The first menu, and the toolbar below.
        (70.0, 20.0, HTCLIENT),
        (-200.0, 60.0, HTCLIENT),
    ] {
        assert_eq!(hit(x, y), want, "{x} {y}");
    }
    // The content begins at the upper edge of the window.
    let (mut outer, mut origin) = (RECT::default(), POINT::default());
    // SAFETY: queries of a window handle with valid out pointers.
    unsafe {
        GetWindowRect(hwnd, &mut outer).expect("window rectangle");
        let _ = ClientToScreen(hwnd, &mut origin);
    }
    assert_eq!(origin.y, outer.top);
}
