#![cfg(windows)]
//! The TUI as the engine host: it serves the control pipe of its config
//! directory, and the app state reflects what clients do. Driven through
//! `start_hosted` and `TuiApp::handle_event`, so no terminal is involved.
//!
//! Each test has its own config directory and pipe name (`TestEnv`), so a dwso
//! running on this machine cannot collide with it.

mod common;

use std::time::{Duration, Instant};

use common::TestEnv;
use dwso::ipc::client;
use dwso::ipc::protocol::{ControlRequest, ControlResponse};
use dwso::tui::app::{HostedTui, Start, start_hosted};
use dwso::tui::events::TuiEvent;

const TIMEOUT: Duration = Duration::from_secs(5);

/// Scripts off (no script thread) and downloads inside the temp directory.
async fn start(env: &TestEnv) -> Box<HostedTui> {
    let downloads = env.downloads();
    std::fs::write(
        env.config.config_file(),
        format!(
            "[download]\ndefault_directory = '{}'\n[scripts]\nenabled = false\n\
             [folders.second]\nname = 'second'\n",
            downloads.display()
        ),
    )
    .expect("write config");
    match start_hosted(&env.config, Some(&env.pipe))
        .await
        .expect("start")
    {
        Start::Ready(hosted) => hosted,
        Start::Refused(refused) => panic!("start-up refused: {refused:?}"),
    }
}

#[tokio::test]
async fn add_over_the_pipe_appears_in_the_app_after_a_tick() {
    let env = TestEnv::new();
    let mut hosted = start(&env).await;

    let response = client::send(
        &env.pipe,
        &ControlRequest::Add {
            url: "https://example.com/a.bin".to_string(),
            folder: None,
            referrer: None,
            headers: Vec::new(),
            immediate: false,
            no_expand: false,
        },
        Some(TIMEOUT),
    )
    .await
    .expect("add");
    assert!(
        matches!(response, ControlResponse::Added { .. }),
        "{response:?}"
    );

    // A tick refreshes the list at most every 250 ms.
    tokio::time::sleep(Duration::from_millis(300)).await;
    hosted.app.handle_event(TuiEvent::Tick).await.expect("tick");

    let urls: Vec<&str> = hosted
        .app
        .state
        .folder_downloads
        .values()
        .flatten()
        .map(|task| task.url.as_str())
        .collect();
    assert_eq!(urls, ["https://example.com/a.bin"]);
}

/// The browser bridge names no folder; its URLs go to the folder selected in
/// the TUI.
#[tokio::test]
async fn add_without_a_folder_goes_to_the_selected_folder() {
    let env = TestEnv::new();
    let mut hosted = start(&env).await;
    hosted.app.state.current_folder_id = "second".to_string();
    hosted.app.handle_event(TuiEvent::Tick).await.expect("tick");

    let response = client::send(
        &env.pipe,
        &ControlRequest::Add {
            url: "https://example.com/b.bin".to_string(),
            folder: None,
            referrer: None,
            headers: Vec::new(),
            immediate: false,
            no_expand: false,
        },
        Some(TIMEOUT),
    )
    .await
    .expect("add");
    let ControlResponse::Added { added, .. } = response else {
        panic!("{response:?}");
    };
    assert_eq!(added[0].folder_id, "second");
}

#[tokio::test]
async fn shutdown_over_the_pipe_sets_the_quit_flag() {
    let env = TestEnv::new();
    let mut hosted = start(&env).await;

    let response = client::send(&env.pipe, &ControlRequest::Shutdown, Some(TIMEOUT))
        .await
        .expect("shutdown");
    assert!(
        matches!(response, ControlResponse::Ok { .. }),
        "{response:?}"
    );

    // The host raises the signal just after the reply is written.
    let deadline = Instant::now() + TIMEOUT;
    while !hosted.app.should_quit {
        assert!(Instant::now() < deadline, "no quit within {TIMEOUT:?}");
        tokio::time::sleep(Duration::from_millis(50)).await;
        hosted.app.handle_event(TuiEvent::Tick).await.expect("tick");
    }
}

#[tokio::test]
async fn a_second_instance_for_the_same_pipe_exits_4() {
    let env = TestEnv::new();
    let _first = start(&env).await;

    let second = start_hosted(&env.config, Some(&env.pipe))
        .await
        .expect("start");
    assert!(matches!(second, Start::Refused(refused) if refused.code == 4));
}
