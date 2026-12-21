//! Where a start-up error goes, and a console for the TUI when the process has
//! none.
//!
//! Without a console the standard handles are null: writing to stderr reports
//! success and the text is lost. A front end that can start that way (the
//! window, or the TUI after Explorer starts it) therefore picks one place for
//! its errors once, before it creates or frees a console.

/// What the process can see of its console and standard error.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct StdioFacts {
    /// Standard error is not null, not invalid, and has a known file type.
    pub stderr_valid: bool,
    /// Standard error is a console, not a pipe, a file or NUL.
    pub stderr_is_console: bool,
    /// How many processes share the console; 0 when there is none.
    pub console_processes: u32,
    /// The console has a window.
    pub has_console_window: bool,
}

/// Where an error that ends start-up is shown.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ErrorSink {
    Stderr,
    MessageBox,
}

/// The sink for the given facts. A message box waits for a click, so it is used
/// only when a person is at the process: nothing redirects stderr, and the
/// console is the process's own visible one or does not exist.
pub fn error_sink(facts: &StdioFacts) -> ErrorSink {
    if facts.stderr_valid && !facts.stderr_is_console {
        return ErrorSink::Stderr;
    }
    // A shell or a parent owns the console and shows what is written to it.
    if facts.console_processes >= 2 {
        return ErrorSink::Stderr;
    }
    // A hidden console of its own, as under a pseudo console, shows nothing but
    // keeps stderr usable for whoever reads it.
    if facts.console_processes == 1 && !facts.has_console_window {
        return ErrorSink::Stderr;
    }
    ErrorSink::MessageBox
}

/// Shows `message` where `sink` says.
pub fn show_error(sink: ErrorSink, message: &str) {
    match sink {
        ErrorSink::Stderr => eprintln!("{message}"),
        ErrorSink::MessageBox => message_box(message),
    }
}

#[cfg(windows)]
mod sys {
    use super::StdioFacts;
    use std::io;
    use windows::Win32::Foundation::{HANDLE, INVALID_HANDLE_VALUE};
    use windows::Win32::Storage::FileSystem::{
        CreateFileW, FILE_SHARE_READ, FILE_SHARE_WRITE, FILE_TYPE_UNKNOWN, GetFileType,
        OPEN_EXISTING,
    };
    use windows::Win32::System::Console::{
        AllocConsole, CONSOLE_MODE, FreeConsole, GetConsoleMode, GetConsoleProcessList,
        GetConsoleWindow, GetStdHandle, STD_ERROR_HANDLE, STD_HANDLE, STD_INPUT_HANDLE,
        STD_OUTPUT_HANDLE, SetStdHandle,
    };
    use windows::Win32::UI::WindowsAndMessaging::{MB_ICONERROR, MB_OK, MessageBoxW};
    use windows::core::{HSTRING, w};

    const GENERIC_READ_WRITE: u32 = 0xC000_0000;

    fn std_handle(id: STD_HANDLE) -> Option<HANDLE> {
        // SAFETY: reads the process's own handle table.
        let handle = unsafe { GetStdHandle(id) }.ok()?;
        (!handle.is_invalid() && handle != INVALID_HANDLE_VALUE).then_some(handle)
    }

    fn is_console(handle: HANDLE) -> bool {
        let mut mode = CONSOLE_MODE(0);
        // SAFETY: `mode` is a valid out pointer; any handle value may be tested.
        unsafe { GetConsoleMode(handle, &mut mode) }.is_ok()
    }

    pub fn stdio_facts() -> StdioFacts {
        let stderr = std_handle(STD_ERROR_HANDLE);
        // SAFETY: plain queries of the process's console state.
        unsafe {
            StdioFacts {
                stderr_valid: stderr.is_some_and(|h| GetFileType(h) != FILE_TYPE_UNKNOWN),
                stderr_is_console: stderr.is_some_and(is_console),
                // The buffer only has to hold the answer to tell 0, 1 and
                // "more than one" apart; the count itself is not capped.
                console_processes: GetConsoleProcessList(&mut [0; 2]),
                has_console_window: !GetConsoleWindow().is_invalid(),
            }
        }
    }

    pub fn message_box(message: &str) {
        // SAFETY: both strings outlive the call, which blocks until it is closed.
        unsafe {
            MessageBoxW(
                None,
                &HSTRING::from(message),
                w!("dwso"),
                MB_OK | MB_ICONERROR,
            );
        }
    }

    pub fn ensure_terminal() -> io::Result<()> {
        // SAFETY: plain query of the process's console state.
        if unsafe { GetConsoleProcessList(&mut [0; 2]) } != 0 {
            return Ok(());
        }
        // SAFETY: no argument.
        unsafe { AllocConsole() }.map_err(io::Error::other)?;

        // The new console is attached to the standard handles only when they
        // were null. A redirected or invalid handle stays as it was and the
        // console would stay blank.
        let attached = [STD_INPUT_HANDLE, STD_OUTPUT_HANDLE]
            .into_iter()
            .all(|id| std_handle(id).is_some_and(is_console));
        if !attached {
            for (id, name) in [
                (STD_INPUT_HANDLE, w!("CONIN$")),
                (STD_OUTPUT_HANDLE, w!("CONOUT$")),
                (STD_ERROR_HANDLE, w!("CONOUT$")),
            ] {
                // SAFETY: `name` is a static string. The handle is kept for
                // the life of the process.
                let handle = unsafe {
                    CreateFileW(
                        name,
                        GENERIC_READ_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        None,
                        OPEN_EXISTING,
                        Default::default(),
                        None,
                    )
                }
                .map_err(io::Error::other)?;
                // SAFETY: `handle` was just opened and is valid.
                unsafe { SetStdHandle(id, handle) }.map_err(io::Error::other)?;
            }
        }
        Ok(())
    }

    /// Returns how many console handles were cleared.
    pub fn detach() -> usize {
        // Asked first: once the console is gone its handles no longer answer.
        let on_console: Vec<_> = [STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE]
            .into_iter()
            .filter(|&id| std_handle(id).is_some_and(is_console))
            .collect();
        // Fails when there is no console, which is the state wanted.
        // SAFETY: no argument.
        let _ = unsafe { FreeConsole() };
        // A file opened from now on can get the number of a closed console
        // handle, and `eprintln!` would then write into that file.
        for &id in &on_console {
            // SAFETY: a null handle is how a process without a console starts.
            let _ = unsafe { SetStdHandle(id, HANDLE::default()) };
        }
        on_console.len()
    }
}

#[cfg(windows)]
fn message_box(message: &str) {
    sys::message_box(message);
}

/// The facts of this process. Call it before anything allocates or frees a
/// console.
#[cfg(windows)]
pub fn stdio_facts() -> StdioFacts {
    sys::stdio_facts()
}

/// Gives a process without a console one, and handles that reach it.
#[cfg(windows)]
pub fn ensure_terminal() -> std::io::Result<()> {
    sys::ensure_terminal()
}

/// Frees the console of a window that stays open after the shell that started
/// it, so that Ctrl+C or closing the terminal does not end dwso before its last
/// save. Std handles that pointed to the console are cleared; redirected ones
/// stay.
///
/// Returns the sink to use from now on: stderr only if it is redirected, else a
/// message box. `_sink`, chosen at start-up, may have rested on the console
/// that is gone.
pub fn detach(_sink: ErrorSink) -> ErrorSink {
    let facts = stdio_facts();
    let sink = sink_after_detach(&facts);
    #[cfg(windows)]
    let cleared = sys::detach();
    #[cfg(not(windows))]
    let cleared = 0;
    tracing::info!(cleared, "console detached");
    sink
}

fn sink_after_detach(facts: &StdioFacts) -> ErrorSink {
    if facts.stderr_valid && !facts.stderr_is_console {
        ErrorSink::Stderr
    } else {
        ErrorSink::MessageBox
    }
}

#[cfg(not(windows))]
fn message_box(message: &str) {
    eprintln!("{message}");
}

#[cfg(not(windows))]
pub fn stdio_facts() -> StdioFacts {
    StdioFacts {
        stderr_valid: true,
        stderr_is_console: false,
        console_processes: 0,
        has_console_window: false,
    }
}

#[cfg(not(windows))]
pub fn ensure_terminal() -> std::io::Result<()> {
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_detached_process_keeps_only_a_redirected_stderr() {
        let facts = |stderr_valid, stderr_is_console, console_processes| StdioFacts {
            stderr_valid,
            stderr_is_console,
            console_processes,
            has_console_window: true,
        };
        // A shell shares the console, so `error_sink` said stderr; once the
        // console is freed that stderr is gone.
        assert_eq!(
            sink_after_detach(&facts(true, true, 2)),
            ErrorSink::MessageBox
        );
        assert_eq!(
            sink_after_detach(&facts(false, false, 0)),
            ErrorSink::MessageBox
        );
        assert_eq!(sink_after_detach(&facts(true, false, 2)), ErrorSink::Stderr);
    }

    #[test]
    fn error_sink_follows_the_four_facts() {
        // (stderr_valid, stderr_is_console, processes, window, expected)
        let table = [
            // Redirected stderr wins over any console.
            (true, false, 0, false, ErrorSink::Stderr),
            (true, false, 1, true, ErrorSink::Stderr),
            (true, false, 3, true, ErrorSink::Stderr),
            // A console shared with a shell.
            (true, true, 2, true, ErrorSink::Stderr),
            (true, true, 2, false, ErrorSink::Stderr),
            // Alone on a console without a window.
            (true, true, 1, false, ErrorSink::Stderr),
            // Alone on a console with a window, or on none at all.
            (true, true, 1, true, ErrorSink::MessageBox),
            (false, false, 1, true, ErrorSink::MessageBox),
            (false, false, 0, false, ErrorSink::MessageBox),
        ];
        for (stderr_valid, stderr_is_console, console_processes, has_console_window, want) in table
        {
            let facts = StdioFacts {
                stderr_valid,
                stderr_is_console,
                console_processes,
                has_console_window,
            };
            assert_eq!(error_sink(&facts), want, "{facts:?}");
        }
    }
}
