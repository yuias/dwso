//! End-to-end download workflows through the public manager API.

mod common;

use common::*;
use dwso::app::config::Config;
use dwso::download::manager::{DownloadEvent, StartOutcome};
use dwso::download::task::{DownloadStatus, DownloadTask};
use std::collections::HashSet;
use std::time::Duration;

#[tokio::test]
async fn full_download_workflow() {
    let content = generate_test_content(2048);
    let server = setup_mock_file_server("/file.zip", content.clone()).await;
    let env = TestEnv::new();
    let downloads = env.downloads();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let mut events = manager.subscribe();

    let url = format!("{}/file.zip", server.uri());
    let task = DownloadTask::new(url.clone(), downloads.clone());
    let id = task.id;
    manager.add_download(task).await;

    let added = manager.get_by_id(id).await.expect("task was added");
    assert_eq!(added.status, DownloadStatus::Pending);
    assert_eq!(added.url, url);

    assert_eq!(
        manager
            .start_download(id, None, shared(Config::default()))
            .await
            .unwrap(),
        StartOutcome::Started
    );

    // The lifecycle events of this task arrive in order.
    let mut seen = Vec::new();
    wait_for_event(&mut events, "Completed", |e| {
        let (name, task_id) = match e {
            DownloadEvent::Added { task_id, .. } => ("added", task_id),
            DownloadEvent::Started { task_id } => ("started", task_id),
            DownloadEvent::Completed { task_id } => ("completed", task_id),
            DownloadEvent::Failed { task_id, error } => {
                panic!("download {task_id} failed: {error}")
            }
            _ => return false,
        };
        if *task_id == id {
            seen.push(name);
        }
        name == "completed" && *task_id == id
    })
    .await;
    assert_eq!(seen, ["added", "started", "completed"]);

    assert_eq!(std::fs::read(downloads.join("file.zip")).unwrap(), content);
    let done = manager.get_history_item(id).await.expect("history entry");
    assert_eq!(done.status, DownloadStatus::Completed);
    assert!(done.started_at.is_some());
    assert_eq!(done.downloaded, 2048);
    assert!(manager.get_by_id(id).await.is_none());
}

#[tokio::test]
async fn concurrent_downloads_respect_the_global_limit() {
    // Each transfer takes about 450 ms, so downloads overlap unless the limit
    // holds them back.
    let server = start_chunk_server(ChunkPlan {
        chunks: 4,
        chunk_len: 1024,
        delay: Duration::from_millis(150),
        advertise_length: true,
        cut_after: None,
    })
    .await;
    let env = TestEnv::new();
    let downloads = env.downloads();
    let manager = env.manager(limits(3, 3, 1, 0, 1));
    let mut events = manager.subscribe();
    let config = shared(Config::default());

    let mut ids = HashSet::new();
    for i in 0..5 {
        let task = DownloadTask::new(format!("{}/file{i}.bin", server.url), downloads.clone());
        ids.insert(task.id);
        manager.add_download(task).await;
    }
    assert_eq!(manager.get_all_downloads().await.len(), 5);

    for id in &ids {
        assert_eq!(
            manager
                .start_download(*id, None, config.clone())
                .await
                .unwrap(),
            StartOutcome::Started
        );
    }

    let mut completed = HashSet::new();
    while completed.len() < ids.len() {
        let event = wait_for_event(&mut events, "a Completed event", |e| match e {
            DownloadEvent::Failed { task_id, error } => {
                panic!("download {task_id} failed: {error}")
            }
            _ => matches!(e, DownloadEvent::Completed { .. }),
        })
        .await;
        if let DownloadEvent::Completed { task_id } = event {
            completed.insert(task_id);
        }
    }
    assert_eq!(completed, ids);

    let peak = server.peak_gets.load(std::sync::atomic::Ordering::SeqCst);
    assert!(peak <= 3, "{peak} transfers ran at the same time");
    assert!(peak >= 2, "the downloads never overlapped (peak {peak})");

    let names = std::fs::read_dir(&downloads).unwrap().count();
    assert_eq!(names, 5);
    for entry in std::fs::read_dir(&downloads).unwrap() {
        assert_eq!(entry.unwrap().metadata().unwrap().len(), 4096);
    }
}
