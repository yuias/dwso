//! Starts the `dwso.exe` beside it, with the same arguments and without a
//! console window.
//!
//! `dwso.exe` is a console program, so that its commands can write to the shell
//! that runs them. Whoever starts it may therefore open a console window for
//! it: Windows before 11 24H2 does, and so does a shim of Scoop, whose window
//! dwso cannot close. This program belongs to the window subsystem and starts
//! dwso detached, so neither happens.

#![windows_subsystem = "windows"]

#[cfg(windows)]
fn main() {
    use std::os::windows::process::CommandExt;
    use windows::Win32::UI::WindowsAndMessaging::{
        AllowSetForegroundWindow, MB_ICONERROR, MB_OK, MessageBoxW,
    };
    use windows::core::{HSTRING, w};

    const DETACHED_PROCESS: u32 = 0x8;

    let started = std::env::current_exe().and_then(|own| {
        let dwso = own.with_file_name("dwso.exe");
        std::process::Command::new(&dwso)
            .args(std::env::args_os().skip(1))
            .creation_flags(DETACHED_PROCESS)
            .spawn()
            .map_err(|error| {
                std::io::Error::new(error.kind(), format!("{}: {error}", dwso.display()))
            })
    });
    match started {
        // Windows lets a program come to the front when the one in front
        // started it. That is this program, so it passes the right on. Without
        // it the window opens behind the others, which is no reason to fail.
        // SAFETY: takes a process id.
        Ok(child) => {
            let _ = unsafe { AllowSetForegroundWindow(child.id()) };
        }
        Err(error) => {
            let text = HSTRING::from(format!("Cannot start dwso.\n{error}"));
            // SAFETY: both strings outlive the call, which blocks until the
            // box is closed.
            unsafe { MessageBoxW(None, &text, w!("dwso"), MB_OK | MB_ICONERROR) };
            std::process::exit(1);
        }
    }
}

#[cfg(not(windows))]
fn main() {
    eprintln!("dwsow is only available on Windows");
    std::process::exit(1);
}
