//! What happens when the user, the pipe or Windows asks the window to end.
//! The decision is pure, so every row of the table can be tested. The one part
//! that is not is the answer to a log-off, which is a message that winit does
//! not pass on.

use crate::app::config::OnClose;
use crate::ui::snapshot::Snapshot;
use windows::Win32::Foundation::{HWND, LPARAM, LRESULT, WPARAM};
use windows::Win32::UI::Shell::{DefSubclassProc, RemoveWindowSubclass, SetWindowSubclass};
use windows::Win32::UI::WindowsAndMessaging::{WM_ENDSESSION, WM_NCDESTROY, WM_QUERYENDSESSION};

/// Who asks the window to end.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CloseSource {
    /// The close button of the window, Alt+F4 and the task bar's close.
    WindowButton,
    /// File > Quit and Ctrl+Q.
    QuitCommand,
    /// Quit in the menu of the tray icon.
    Tray,
    /// A client of the control pipe, or the question's own Quit button.
    Pipe,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CloseAction {
    Quit,
    /// Ask the user first.
    Ask,
    /// Hide the window; dwso goes on, and the icon is the way back.
    Hide,
}

/// What a request to end does. `running` is the number of downloads in flight.
/// The setting decides only what the window's own buttons do: a request from
/// the pipe or the tray always ends dwso, because nobody is there to answer.
pub fn close_action(
    on_close: OnClose,
    running: usize,
    source: CloseSource,
    tray_ready: bool,
) -> CloseAction {
    let ask_if_running = if running > 0 {
        CloseAction::Ask
    } else {
        CloseAction::Quit
    };
    match (source, on_close) {
        (CloseSource::Pipe | CloseSource::Tray, _) | (_, OnClose::Exit) => CloseAction::Quit,
        (_, OnClose::Ask) => ask_if_running,
        (CloseSource::QuitCommand, OnClose::Tray) => CloseAction::Quit,
        // Without an icon there would be no way back to a hidden window.
        (CloseSource::WindowButton, OnClose::Tray) if tray_ready => CloseAction::Hide,
        (CloseSource::WindowButton, OnClose::Tray) => ask_if_running,
    }
}

/// What the host does to the icon and the window after the setting or the
/// state of the icon changed.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct TrayChange {
    pub add: bool,
    pub remove: bool,
    /// Show a window that is hidden. A window must not stay hidden without an
    /// icon, because nothing would bring it back.
    pub show_window: bool,
}

/// The icon is there as long as the setting is `tray`, also while the window
/// is shown, so that the user sees where closing the window leads. `allowed`
/// is false where no icon may appear, as in a test run.
pub fn tray_change(on_close: OnClose, allowed: bool, has_icon: bool, hidden: bool) -> TrayChange {
    let wanted = allowed && on_close == OnClose::Tray;
    TrayChange {
        add: wanted && !has_icon,
        remove: !wanted && has_icon,
        show_window: !wanted && hidden,
    }
}

/// How many downloads are in flight in any folder: those that run, wait for a
/// slot or wait for their next attempt. They are what a quit stops.
pub fn in_flight(snapshot: &Snapshot) -> usize {
    snapshot
        .folders
        .iter()
        .flat_map(|folder| &folder.rows)
        .filter(|row| row.in_flight)
        .count()
}

/// What the answer to a log-off calls.
struct Hook {
    save: Box<dyn Fn()>,
}

/// The identifier of the subclass; one per window is enough.
const SUBCLASS_ID: usize = 1;

/// Winit 0.30 does not handle `WM_QUERYENDSESSION` and `WM_ENDSESSION`, and
/// Windows ends the process once its windows answered, without a word to the
/// event loop. This subclass answers the first with TRUE, so that dwso never
/// holds up a log-off, and on the second saves the queue before it returns.
/// There is no question, whatever the setting says: nobody could answer it.
///
/// It must be dropped before its window.
pub struct SessionEnd {
    hwnd: HWND,
    hook: *mut Hook,
}

impl SessionEnd {
    /// `save` runs on the thread of the window, inside the message, and must
    /// not touch the state that the event loop's handler holds, because the
    /// loop may be in the middle of a call. It must also end soon: Windows
    /// gives a few seconds.
    pub fn install(hwnd: HWND, save: Box<dyn Fn()>) -> Option<Self> {
        let hook = Box::into_raw(Box::new(Hook { save }));
        // SAFETY: the window belongs to this thread. The hook is freed only in
        // `drop`, after the subclass is removed.
        let installed =
            unsafe { SetWindowSubclass(hwnd, Some(subclass_proc), SUBCLASS_ID, hook as usize) };
        if installed.as_bool() {
            Some(Self { hwnd, hook })
        } else {
            // SAFETY: the subclass was not installed, so nothing else has the pointer.
            drop(unsafe { Box::from_raw(hook) });
            None
        }
    }
}

impl Drop for SessionEnd {
    fn drop(&mut self) {
        // SAFETY: pairs the successful `install`. A window that is gone has
        // lost its subclass already, which only makes the call fail.
        unsafe {
            let _ = RemoveWindowSubclass(self.hwnd, Some(subclass_proc), SUBCLASS_ID);
            drop(Box::from_raw(self.hook));
        }
    }
}

/// Called by Windows for every message of the window. A panic here would abort
/// the process, so nothing in it can fail.
unsafe extern "system" fn subclass_proc(
    hwnd: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
    _id: usize,
    data: usize,
) -> LRESULT {
    match message {
        WM_QUERYENDSESSION => return LRESULT(1),
        // A false `wparam` says that the log-off was cancelled.
        WM_ENDSESSION if wparam.0 != 0 => {
            // SAFETY: `data` is the hook of `install`, which outlives the subclass.
            let hook = unsafe { &*(data as *const Hook) };
            (hook.save)();
        }
        WM_NCDESTROY => {
            // SAFETY: removes this subclass from the window that is going.
            let _ = unsafe { RemoveWindowSubclass(hwnd, Some(subclass_proc), SUBCLASS_ID) };
        }
        _ => {}
    }
    // SAFETY: passes the message on to the next procedure of the chain.
    unsafe { DefSubclassProc(hwnd, message, wparam, lparam) }
}

#[cfg(test)]
mod tests {
    use super::*;
    use CloseAction::{Ask, Hide, Quit};
    use CloseSource::{Pipe, QuitCommand, Tray, WindowButton};
    use OnClose::{Ask as AskSetting, Exit, Tray as TraySetting};

    #[test]
    fn every_row_of_the_closing_table_gives_its_action() {
        // (setting, source, running, tray ready) -> action
        let table = [
            (Exit, WindowButton, 3, false, Quit),
            (Exit, WindowButton, 0, true, Quit),
            (Exit, QuitCommand, 3, false, Quit),
            (AskSetting, WindowButton, 2, false, Ask),
            (AskSetting, WindowButton, 0, false, Quit),
            (AskSetting, QuitCommand, 2, false, Ask),
            (AskSetting, QuitCommand, 0, false, Quit),
            // The icon does not matter to a setting that does not hide.
            (AskSetting, WindowButton, 2, true, Ask),
            (TraySetting, WindowButton, 2, true, Hide),
            (TraySetting, WindowButton, 0, true, Hide),
            // No icon: the window asks, or ends when nothing runs.
            (TraySetting, WindowButton, 2, false, Ask),
            (TraySetting, WindowButton, 0, false, Quit),
            // The quit command always quits when the setting is `tray`.
            (TraySetting, QuitCommand, 2, true, Quit),
            (TraySetting, QuitCommand, 2, false, Quit),
        ];
        for (on_close, source, running, ready, want) in table {
            assert_eq!(
                close_action(on_close, running, source, ready),
                want,
                "{on_close:?} {source:?} running {running} tray {ready}"
            );
        }
        // The pipe and the tray end dwso under every setting.
        for on_close in [Exit, AskSetting, TraySetting] {
            for source in [Pipe, Tray] {
                for (running, ready) in [(0, false), (3, true)] {
                    assert_eq!(close_action(on_close, running, source, ready), Quit);
                }
            }
        }
    }

    #[test]
    fn the_icon_follows_the_setting_and_a_hidden_window_is_never_left_without_one() {
        let change = tray_change;
        let none = TrayChange::default();

        // Tray to exit while hidden: show the window and take the icon away.
        assert_eq!(
            change(Exit, true, true, true),
            TrayChange {
                add: false,
                remove: true,
                show_window: true
            }
        );
        // Ask does the same as exit; the window is shown, so only the icon goes.
        assert_eq!(
            change(AskSetting, true, true, false),
            TrayChange {
                remove: true,
                ..none
            }
        );
        // Exit to tray: the icon is added, also with the window shown.
        assert_eq!(
            change(TraySetting, true, false, false),
            TrayChange { add: true, ..none }
        );
        // Nothing changed.
        assert_eq!(change(TraySetting, true, true, true), none);
        assert_eq!(change(Exit, true, false, false), none);
        // Where no icon may appear, none is added, and a hidden window shows.
        assert_eq!(change(TraySetting, false, false, false), none);
        assert!(change(TraySetting, false, false, true).show_window);
    }
}
