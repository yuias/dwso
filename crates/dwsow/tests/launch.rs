#![cfg(windows)]

use std::path::Path;
use std::process::Command;
use std::time::{Duration, Instant};

/// A copy of `cmd.exe` stands in for dwso: it writes the arguments it got.
#[test]
fn it_starts_the_dwso_beside_it_with_its_arguments() {
    let dir = tempfile::tempdir().unwrap();
    let launcher = dir.path().join("dwsow.exe");
    std::fs::copy(env!("CARGO_BIN_EXE_dwsow"), &launcher).unwrap();
    let system = std::env::var_os("SystemRoot").unwrap();
    std::fs::copy(
        Path::new(&system).join("System32").join("cmd.exe"),
        dir.path().join("dwso.exe"),
    )
    .unwrap();

    let status = Command::new(&launcher)
        .args(["/c", "echo", "started>out.txt"])
        .current_dir(dir.path())
        .status()
        .unwrap();
    assert!(status.success());

    // The launcher does not wait for the program it starts.
    let out = dir.path().join("out.txt");
    let deadline = Instant::now() + Duration::from_secs(10);
    loop {
        if std::fs::read_to_string(&out).is_ok_and(|text| text.trim() == "started") {
            break;
        }
        assert!(Instant::now() < deadline, "dwso was not started");
        std::thread::sleep(Duration::from_millis(20));
    }
}
