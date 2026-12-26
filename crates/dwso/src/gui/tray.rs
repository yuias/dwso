//! The icon in the notification area. It is there as long as the setting
//! `on_close` is `tray`, so that a window that was hidden can be reached.
//!
//! The icon reports to a hidden top-level window of its own on the thread of
//! the event loop, whose loop dispatches its messages. A message-only window
//! would not do: those do not get `TaskbarCreated`, which tells that Explorer
//! has restarted and that the icon has to be added again.
//!
//! The window procedure only posts [`TrayCommand`] values to the loop. It must
//! not panic, because a panic in it aborts the process, and it can be called
//! from inside other calls: the menu's own message loop runs the loop's
//! handlers while the procedure waits for the choice. So it keeps its state in
//! cells, never holds a borrow across a call, and the state outlives the window.

use crate::gui::drop_target::hwnd_of;
use crate::gui::icons::{self, Icon};
use anyhow::{Context, Result, bail};
use egui::Color32;
use std::cell::{Cell, RefCell};
use std::ffi::c_void;
use std::rc::Rc;
use windows::Win32::Foundation::{HINSTANCE, HWND, LPARAM, LRESULT, WPARAM};
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::UI::Shell::{
    NIF_ICON, NIF_MESSAGE, NIF_SHOWTIP, NIF_TIP, NIM_ADD, NIM_DELETE, NIM_MODIFY, NIM_SETVERSION,
    NOTIFY_ICON_DATA_FLAGS, NOTIFY_ICON_MESSAGE, NOTIFYICON_VERSION_4, NOTIFYICONDATAW,
    Shell_NotifyIconW,
};
use windows::Win32::UI::WindowsAndMessaging::{
    AppendMenuW, CREATESTRUCTW, ChangeWindowMessageFilterEx, CreateIcon, CreatePopupMenu,
    CreateWindowExW, DefWindowProcW, DestroyIcon, DestroyMenu, DestroyWindow, GWLP_USERDATA,
    GetSystemMetrics, GetWindowLongPtrW, HICON, MF_SEPARATOR, MF_STRING, MSGFLT_ALLOW,
    PostMessageW, RegisterClassExW, RegisterWindowMessageW, SM_CXSMICON, SetForegroundWindow,
    SetMenuDefaultItem, SetWindowLongPtrW, TPM_BOTTOMALIGN, TPM_RETURNCMD, TPM_RIGHTBUTTON,
    TrackPopupMenu, UnregisterClassW, WINDOW_EX_STYLE, WM_APP, WM_CANCELMODE, WM_CLOSE,
    WM_CONTEXTMENU, WM_NCCREATE, WM_NCDESTROY, WM_NULL, WNDCLASSEXW, WS_OVERLAPPED,
};
use windows::core::{PCWSTR, w};
use winit::window::Window;

/// What the icon asks of the window.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TrayCommand {
    Open,
    ResumeAll,
    PauseAll,
    Quit,
    /// The icon was lost and could not be added again.
    IconGone,
}

/// What a message of the icon asks for.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Callback {
    Command(TrayCommand),
    /// Show the menu.
    Menu,
}

/// The message that Windows sends to the window of the icon.
const CALLBACK_MESSAGE: u32 = WM_APP + 1;

/// `NIN_SELECT` and `NIN_KEYSELECT`: a click with the left button, or Enter or
/// Space on the icon. Version 4 of the notification sends them, and
/// `WM_CONTEXTMENU` for the right button and the menu key.
const SELECT: u32 = 0x400;
const KEY_SELECT: u32 = 0x401;

/// What the low word of `lParam` of a message of the icon means. The other
/// events, such as the pointer moving over the icon, mean nothing.
pub fn callback(event: u32) -> Option<Callback> {
    match event {
        SELECT | KEY_SELECT => Some(Callback::Command(TrayCommand::Open)),
        WM_CONTEXTMENU => Some(Callback::Menu),
        _ => None,
    }
}

const ITEM_OPEN: u32 = 1;
const ITEM_RESUME_ALL: u32 = 2;
const ITEM_PAUSE_ALL: u32 = 3;
const ITEM_QUIT: u32 = 4;

/// What a choice in the menu asks for. `TrackPopupMenu` gives 0 when the menu
/// was closed without a choice.
pub fn menu_command(id: u32) -> Option<TrayCommand> {
    match id {
        ITEM_OPEN => Some(TrayCommand::Open),
        ITEM_RESUME_ALL => Some(TrayCommand::ResumeAll),
        ITEM_PAUSE_ALL => Some(TrayCommand::PauseAll),
        ITEM_QUIT => Some(TrayCommand::Quit),
        _ => None,
    }
}

/// The texts of the menu: Open, Resume all, Pause all and Quit.
pub type Labels = [String; 4];

fn default_labels() -> Labels {
    ["Open dwso", "Resume all", "Pause all", "Quit"].map(str::to_string)
}

const ICON_ID: u32 = 1;

/// What the window procedure works with. It is shared with the window through
/// a reference count, so that it stays alive for a procedure that is running
/// while the window is destroyed.
struct State {
    post: Box<dyn Fn(TrayCommand)>,
    /// Sends a request to the notification area. A test puts its own in place.
    shell: Cell<fn(NOTIFY_ICON_MESSAGE, &NOTIFYICONDATAW) -> bool>,
    /// The number of the broadcast message that Explorer sends after a restart.
    taskbar_created: u32,
    /// The icon is in the notification area.
    ready: Cell<bool>,
    /// The shell was asked to add the icon at least once, so that it may hold
    /// one even when `ready` is false, as after a failed check. A window that
    /// never reached the shell (a test) has nothing to remove.
    shell_used: Cell<bool>,
    icon: Cell<HICON>,
    tip: Cell<[u16; 128]>,
    labels: RefCell<Labels>,
    /// The menu is open. A second request for it meanwhile is ignored.
    in_menu: Cell<bool>,
}

fn notify_shell(message: NOTIFY_ICON_MESSAGE, data: &NOTIFYICONDATAW) -> bool {
    // SAFETY: `data` is filled in and lives for the call; the window and the
    // icon that it names are ours.
    unsafe { Shell_NotifyIconW(message, data) }.as_bool()
}

impl State {
    fn data(&self, hwnd: HWND, flags: NOTIFY_ICON_DATA_FLAGS) -> NOTIFYICONDATAW {
        let mut data = NOTIFYICONDATAW {
            cbSize: std::mem::size_of::<NOTIFYICONDATAW>() as u32,
            hWnd: hwnd,
            uID: ICON_ID,
            uFlags: flags,
            uCallbackMessage: CALLBACK_MESSAGE,
            hIcon: self.icon.get(),
            szTip: self.tip.get(),
            ..Default::default()
        };
        data.Anonymous.uVersion = NOTIFYICON_VERSION_4;
        data
    }

    fn notify(
        &self,
        hwnd: HWND,
        message: NOTIFY_ICON_MESSAGE,
        flags: NOTIFY_ICON_DATA_FLAGS,
    ) -> bool {
        (self.shell.get())(message, &self.data(hwnd, flags))
    }

    /// Adds the icon, in the version whose messages [`callback`] reads.
    fn add(&self, hwnd: HWND) -> bool {
        self.shell_used.set(true);
        let flags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        let added = self.notify(hwnd, NIM_ADD, flags)
            && (self.notify(hwnd, NIM_SETVERSION, flags) || {
                // An icon that sends other messages would never be understood.
                self.notify(hwnd, NIM_DELETE, flags);
                false
            });
        self.ready.set(added);
        added
    }

    /// Adds the icon when it may or may not be there: after `TaskbarCreated`,
    /// which also comes when the scale of the primary display changes, and after
    /// a request that failed. Adding an icon that is there would fail, so it is
    /// removed first; the answer is false when Explorer has none, and ignored.
    fn add_again(&self, hwnd: HWND) -> bool {
        self.ready.set(false);
        self.notify(hwnd, NIM_DELETE, NIF_MESSAGE | NIF_ICON | NIF_TIP);
        self.add(hwnd)
    }
}

/// `text` as the tooltip, cut to what it holds, with a NUL at the end.
fn tip_of(text: &str) -> [u16; 128] {
    let mut tip = [0u16; 128];
    for (slot, unit) in tip.iter_mut().take(127).zip(text.encode_utf16()) {
        *slot = unit;
    }
    tip
}

/// An icon of `px` by `px` pixels from straight RGBA bytes.
fn make_icon(rgba: &[u8], px: u32) -> Result<HICON> {
    let size = px as usize;
    // The image has an alpha channel, so the mask over it is all zero. Its rows
    // are padded to whole words.
    let mask = vec![0u8; size.div_ceil(16) * 2 * size];
    let bgra: Vec<u8> = rgba
        .as_chunks::<4>()
        .0
        .iter()
        .flat_map(|[red, green, blue, alpha]| [*blue, *green, *red, *alpha])
        .collect();
    if bgra.len() != size * size * 4 {
        bail!("the icon has {} bytes for {px} by {px} pixels", rgba.len());
    }
    // SAFETY: both buffers are as large as the sizes say.
    unsafe {
        CreateIcon(
            None,
            px as i32,
            px as i32,
            1,
            32,
            mask.as_ptr(),
            bgra.as_ptr(),
        )
    }
    .context("create the icon")
}

/// The size of a small icon, which the notification area draws.
fn small_icon_size() -> u32 {
    // SAFETY: a plain query.
    let size = unsafe { GetSystemMetrics(SM_CXSMICON) };
    u32::try_from(size).unwrap_or(16).clamp(16, 64)
}

fn accent_icon(accent: Color32) -> Result<HICON> {
    let px = small_icon_size();
    make_icon(&icons::rgba(Icon::Downloading, px, accent), px)
}

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(std::iter::once(0)).collect()
}

fn show_menu(hwnd: HWND, state: &State, at: (i32, i32)) {
    // A copy, so that no borrow is held while the menu runs the message loop.
    let labels = state
        .labels
        .try_borrow()
        .map_or_else(|_| default_labels(), |labels| labels.clone());
    // SAFETY: the menu is ours until `DestroyMenu`; the texts outlive the calls
    // that copy them.
    unsafe {
        let Ok(menu) = CreatePopupMenu() else {
            return;
        };
        let items = [
            (ITEM_OPEN, &labels[0]),
            (ITEM_RESUME_ALL, &labels[1]),
            (ITEM_PAUSE_ALL, &labels[2]),
        ];
        for (id, label) in items {
            let _ = AppendMenuW(menu, MF_STRING, id as usize, PCWSTR(wide(label).as_ptr()));
        }
        let _ = AppendMenuW(menu, MF_SEPARATOR, 0, PCWSTR::null());
        let _ = AppendMenuW(
            menu,
            MF_STRING,
            ITEM_QUIT as usize,
            PCWSTR(wide(&labels[3]).as_ptr()),
        );
        let _ = SetMenuDefaultItem(menu, ITEM_OPEN, 0);
        // Without the foreground the menu stays open when the user clicks
        // elsewhere, and the posted message lets it close again.
        let _ = SetForegroundWindow(hwnd);
        let chosen = TrackPopupMenu(
            menu,
            TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN,
            at.0,
            at.1,
            None,
            hwnd,
            None,
        );
        let _ = PostMessageW(Some(hwnd), WM_NULL, WPARAM(0), LPARAM(0));
        let _ = DestroyMenu(menu);
        if let Some(command) = menu_command(chosen.0 as u32) {
            (state.post)(command);
        }
    }
}

/// Shows the menu, unless it is open already: a right click while it is up
/// reaches the procedure through the menu's own message loop.
fn open_menu(hwnd: HWND, state: &State, at: (i32, i32)) {
    if !state.in_menu.replace(true) {
        show_menu(hwnd, state, at);
        state.in_menu.set(false);
    }
}

unsafe extern "system" fn procedure(
    hwnd: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    if message == WM_NCCREATE {
        // SAFETY: for this message `lparam` points to the creation data, whose
        // parameter is the state that `Tray::new` handed over.
        unsafe {
            let create = lparam.0 as *const CREATESTRUCTW;
            if let Some(create) = create.as_ref() {
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, create.lpCreateParams as isize);
            }
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
    }
    // SAFETY: the user data is a reference that was counted for the window, and
    // is taken out when the window ends.
    let state = unsafe {
        let pointer = GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *const State;
        if pointer.is_null() {
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        // One more reference for as long as this call runs.
        Rc::increment_strong_count(pointer);
        Rc::from_raw(pointer)
    };
    if message == CALLBACK_MESSAGE {
        // Version 4: the low word of `lparam` is the event, and the position
        // that it happened at is in `wparam`, in screen coordinates.
        let event = (lparam.0 as u32) & 0xFFFF;
        let at = (
            i32::from((wparam.0 & 0xFFFF) as u16 as i16),
            i32::from(((wparam.0 >> 16) & 0xFFFF) as u16 as i16),
        );
        match callback(event) {
            Some(Callback::Command(command)) => (state.post)(command),
            Some(Callback::Menu) => open_menu(hwnd, &state, at),
            None => {}
        }
        return LRESULT(0);
    }
    if state.taskbar_created != 0 && message == state.taskbar_created {
        // Explorer restarted and its area is empty, or the scale of the primary
        // display changed and the icon is still there.
        if !state.add_again(hwnd) {
            (state.post)(TrayCommand::IconGone);
        }
        return LRESULT(0);
    }
    if message == WM_CLOSE {
        // The default handling destroys the window, and the icon with it, while
        // nothing tells the host: a hidden window would have no way back. The
        // window ends only in `Tray::drop`.
        return LRESULT(0);
    }
    if message == WM_NCDESTROY {
        // Only `Tray::drop` ends the window on purpose, and it clears `ready`
        // first. Any other end has taken the icon away.
        if state.ready.replace(false) {
            (state.post)(TrayCommand::IconGone);
        }
        // SAFETY: gives back the reference that `Tray::new` put into the window.
        unsafe {
            let pointer = SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0) as *const State;
            if !pointer.is_null() {
                drop(Rc::from_raw(pointer));
            }
        }
    }
    // SAFETY: the default handling of a message that this procedure got.
    unsafe { DefWindowProcW(hwnd, message, wparam, lparam) }
}

/// The class of the window of the icon. Its name has capitals, so that it is
/// not taken for a message id.
const CLASS: PCWSTR = w!("DwsoTrayWindow");

/// The icon, with the window that it reports to. Dropping it removes the icon
/// and frees every handle.
pub struct Tray {
    hwnd: HWND,
    instance: HINSTANCE,
    state: Rc<State>,
}

impl Tray {
    /// Creates the window and adds the icon. The icon may be refused, as when
    /// no taskbar exists yet; [`Tray::ready`] tells, and the icon is added
    /// again when Explorer announces a new taskbar. `post` is called on this
    /// thread, from inside the window procedure.
    pub fn new(
        accent: Color32,
        tip: &str,
        labels: Labels,
        post: Box<dyn Fn(TrayCommand)>,
    ) -> Result<Self> {
        let tray = Self::create(accent, tip, labels, post)?;
        if !tray.state.add(tray.hwnd) {
            tracing::warn!("the icon cannot be added to the notification area");
        }
        Ok(tray)
    }

    /// The window of the icon, without the icon: a test can make it and send
    /// it messages without a notification area.
    fn create(
        accent: Color32,
        tip: &str,
        labels: Labels,
        post: Box<dyn Fn(TrayCommand)>,
    ) -> Result<Self> {
        let icon = accent_icon(accent)?;
        // SAFETY: `w!` gives a valid wide string.
        let taskbar_created = unsafe { RegisterWindowMessageW(w!("TaskbarCreated")) };
        let state = Rc::new(State {
            post,
            shell: Cell::new(notify_shell),
            taskbar_created,
            ready: Cell::new(false),
            shell_used: Cell::new(false),
            icon: Cell::new(icon),
            tip: Cell::new(tip_of(tip)),
            labels: RefCell::new(labels),
            in_menu: Cell::new(false),
        });
        let created = (|| -> Result<(HWND, HINSTANCE)> {
            // SAFETY: plain calls with valid arguments. The window gets one
            // reference of the state, which it gives back when it is destroyed.
            unsafe {
                let instance = HINSTANCE(GetModuleHandleW(None).context("the module handle")?.0);
                let class = WNDCLASSEXW {
                    cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
                    lpfnWndProc: Some(procedure),
                    hInstance: instance,
                    lpszClassName: CLASS,
                    ..Default::default()
                };
                if RegisterClassExW(&class) == 0 {
                    bail!(
                        "register the window class: {}",
                        windows::core::Error::from_thread()
                    );
                }
                let reference = Rc::into_raw(state.clone());
                let window = CreateWindowExW(
                    WINDOW_EX_STYLE(0),
                    CLASS,
                    PCWSTR::null(),
                    WS_OVERLAPPED,
                    0,
                    0,
                    0,
                    0,
                    None,
                    None,
                    Some(instance),
                    Some(reference as *const c_void),
                );
                match window {
                    Ok(hwnd) => {
                        // An elevated process drops messages from Explorer,
                        // which runs at a lower level, unless they are
                        // allowed; without this it would never learn that the
                        // icon has to be added again.
                        if taskbar_created != 0
                            && let Err(error) = ChangeWindowMessageFilterEx(
                                hwnd,
                                taskbar_created,
                                MSGFLT_ALLOW,
                                None,
                            )
                        {
                            tracing::warn!("TaskbarCreated is not allowed through: {error}");
                        }
                        Ok((hwnd, instance))
                    }
                    Err(error) => {
                        // A window that failed after `WM_NCCREATE` gave the
                        // reference back in `WM_NCDESTROY`; one that failed
                        // before keeps it, which is a few bytes.
                        let _ = UnregisterClassW(CLASS, Some(instance));
                        Err(error).context("create the window of the icon")
                    }
                }
            }
        })();
        let (hwnd, instance) = match created {
            Ok(created) => created,
            Err(error) => {
                // SAFETY: the icon was made above and is used nowhere else.
                let _ = unsafe { DestroyIcon(icon) };
                return Err(error);
            }
        };
        Ok(Self {
            hwnd,
            instance,
            state,
        })
    }

    /// The icon is in the notification area.
    pub fn ready(&self) -> bool {
        self.state.ready.get()
    }

    /// Makes sure that the icon is in the notification area, which is asked
    /// before the window is hidden. `ready` goes stale while Explorer is down,
    /// because nothing tells the program until it is back. The request does not
    /// change the icon. If it fails, the icon is added again, so that one failure
    /// does not keep the window from being hidden from then on.
    pub fn verify(&self) -> bool {
        let state = &self.state;
        if state.ready.get() && state.notify(self.hwnd, NIM_MODIFY, NIF_MESSAGE | NIF_SHOWTIP) {
            return true;
        }
        let added = state.add_again(self.hwnd);
        if !added {
            tracing::warn!("the icon is not in the notification area and cannot be added");
        }
        added
    }

    /// Closes the menu if it is open. `TrackPopupMenu` runs its own message
    /// loop, in which the loop's handlers still run, so a quit request is seen
    /// while the menu is up and takes effect only when it has closed.
    pub fn cancel_menu(&self) {
        if self.state.in_menu.get() {
            // SAFETY: a message to the window of this icon, on this thread. The
            // menu loop dispatches it, and the default handling ends the menu.
            let _ = unsafe { PostMessageW(Some(self.hwnd), WM_CANCELMODE, WPARAM(0), LPARAM(0)) };
        }
    }

    pub fn set_tip(&self, text: &str) {
        self.state.tip.set(tip_of(text));
        if self.ready() {
            self.state
                .notify(self.hwnd, NIM_MODIFY, NIF_TIP | NIF_SHOWTIP);
        }
    }

    /// Draws the icon in another accent colour.
    pub fn set_accent(&self, accent: Color32) {
        let new = match accent_icon(accent) {
            Ok(icon) => icon,
            Err(error) => {
                tracing::warn!("the icon of the notification area was not redrawn: {error:#}");
                return;
            }
        };
        let old = self.state.icon.replace(new);
        if self.ready() {
            self.state
                .notify(self.hwnd, NIM_MODIFY, NIF_ICON | NIF_SHOWTIP);
        }
        // SAFETY: the old icon is no longer set anywhere, as the call has returned.
        let _ = unsafe { DestroyIcon(old) };
    }

    pub fn set_labels(&self, labels: Labels) {
        // Nothing runs between the borrow and its end.
        if let Ok(mut current) = self.state.labels.try_borrow_mut() {
            *current = labels;
        }
    }
}

impl Drop for Tray {
    fn drop(&mut self) {
        // Whatever `ready` says: an icon that a failed check marked as gone may
        // still be there, and it would stay behind after the process ends.
        if self.state.shell_used.get() {
            self.state
                .notify(self.hwnd, NIM_DELETE, NIF_MESSAGE | NIF_ICON | NIF_TIP);
        }
        // Before the window goes, so that its end is not taken for a loss.
        self.state.ready.set(false);
        // SAFETY: handles that `new` made. The window gives up its reference of
        // the state in `WM_NCDESTROY`; one that is running meanwhile has its own.
        unsafe {
            let _ = DestroyWindow(self.hwnd);
            let _ = UnregisterClassW(CLASS, Some(self.instance));
            let _ = DestroyIcon(self.state.icon.get());
        }
    }
}

/// Brings the window to the front. A click on the icon gives the program the
/// right to do so; winit's own `focus_window` sends keystrokes to get it.
pub fn bring_to_front(window: &Window) {
    if let Ok(hwnd) = hwnd_of(window) {
        // SAFETY: a window of this process; a refusal is not an error.
        let _ = unsafe { SetForegroundWindow(hwnd) };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_click_opens_the_window_and_the_right_button_opens_the_menu() {
        assert_eq!(callback(SELECT), Some(Callback::Command(TrayCommand::Open)));
        assert_eq!(
            callback(KEY_SELECT),
            Some(Callback::Command(TrayCommand::Open))
        );
        assert_eq!(callback(WM_CONTEXTMENU), Some(Callback::Menu));
        // The pointer moving over the icon, a button going down, a balloon.
        for other in [0x200, 0x201, 0x202, 0x203, 0x402, 0x403, 0] {
            assert_eq!(callback(other), None, "{other:#x}");
        }
    }

    #[test]
    fn every_item_of_the_menu_gives_its_command_and_a_closed_menu_gives_none() {
        assert_eq!(menu_command(ITEM_OPEN), Some(TrayCommand::Open));
        assert_eq!(menu_command(ITEM_RESUME_ALL), Some(TrayCommand::ResumeAll));
        assert_eq!(menu_command(ITEM_PAUSE_ALL), Some(TrayCommand::PauseAll));
        assert_eq!(menu_command(ITEM_QUIT), Some(TrayCommand::Quit));
        assert_eq!(menu_command(0), None);
        assert_eq!(menu_command(5), None);
    }

    #[test]
    fn the_window_of_the_icon_posts_what_a_click_means_keeps_its_window_and_frees_every_handle() {
        use std::cell::RefCell;
        use windows::Win32::UI::WindowsAndMessaging::{IsWindow, SendMessageW};
        let posted = Rc::new(RefCell::new(Vec::new()));
        let make = || {
            let posted = posted.clone();
            Tray::create(
                Color32::from_rgb(20, 90, 200),
                "dwso",
                default_labels(),
                Box::new(move |command| posted.borrow_mut().push(command)),
            )
            .expect("the window of the icon")
        };

        // The window is never shown, and no icon is added to the notification
        // area: only its window procedure is reached, with its own messages.
        let tray = make();
        assert!(!tray.ready());
        let hwnd = tray.hwnd;
        for event in [SELECT, KEY_SELECT, 0x200, 0x201] {
            // SAFETY: a message to the window that this test just made, on this thread.
            unsafe {
                SendMessageW(
                    hwnd,
                    CALLBACK_MESSAGE,
                    Some(WPARAM(0)),
                    Some(LPARAM(event as isize)),
                )
            };
        }
        assert_eq!(*posted.borrow(), [TrayCommand::Open, TrayCommand::Open]);
        // A message that is not the icon's goes to the default handling.
        // SAFETY: as above.
        unsafe { SendMessageW(hwnd, WM_NULL, Some(WPARAM(0)), Some(LPARAM(0))) };
        assert_eq!(posted.borrow().len(), 2);

        // Dropping gives the window, the class and the icon back: another one
        // can be made at once, and the first handle is dead.
        drop(tray);
        // SAFETY: a query of a handle that may be dead.
        assert!(!unsafe { IsWindow(Some(hwnd)) }.as_bool());
        drop(make());

        // `WM_CLOSE` leaves the window, because its end would take the icon away
        // without a word to the host. As if the shell had accepted the icon; no
        // call reaches the notification area, as `Drop` calls it only after an add.
        posted.borrow_mut().clear();
        let tray = make();
        tray.state.ready.set(true);
        let hwnd = tray.hwnd;
        // SAFETY: a message to the window that this test just made, on this thread.
        unsafe { SendMessageW(hwnd, WM_CLOSE, Some(WPARAM(0)), Some(LPARAM(0))) };
        // SAFETY: a query of a handle that is alive.
        assert!(unsafe { IsWindow(Some(hwnd)) }.as_bool());
        assert!(tray.ready());
        assert!(posted.borrow().is_empty());
        // An end by other means is reported, so that a hidden window is shown.
        // SAFETY: the window belongs to this thread.
        let _ = unsafe { DestroyWindow(hwnd) };
        assert_eq!(*posted.borrow(), [TrayCommand::IconGone]);
        assert!(!tray.ready());
        drop(tray);

        // A window that is dropped on purpose reports nothing.
        posted.borrow_mut().clear();
        let tray = make();
        tray.state.ready.set(true);
        drop(tray);
        assert!(posted.borrow().is_empty());

        // A notification area that refuses one request while it has the icon: the
        // icon is added again, and the check answers yes, then and later.
        thread_local! {
            static HAS_ICON: Cell<bool> = const { Cell::new(true) };
            static REFUSE: Cell<bool> = const { Cell::new(true) };
            static DOWN: Cell<bool> = const { Cell::new(false) };
        }
        let tray = make();
        tray.state.ready.set(true);
        tray.state.shell.set(|message, _| {
            if DOWN.get() {
                return false;
            }
            match message {
                NIM_ADD => !HAS_ICON.replace(true),
                NIM_DELETE => HAS_ICON.replace(false),
                NIM_MODIFY => HAS_ICON.get() && !REFUSE.replace(false),
                _ => HAS_ICON.get(),
            }
        });
        assert!(tray.verify());
        assert!(tray.ready());
        assert!(tray.verify());
        // Without Explorer the answer is no, and yes again once it is back.
        DOWN.set(true);
        assert!(!tray.verify());
        assert!(!tray.ready());
        DOWN.set(false);
        assert!(tray.verify());
        drop(tray);
        assert!(!HAS_ICON.get());
    }

    #[test]
    fn a_tooltip_is_cut_to_the_room_of_the_icon_and_ends_with_a_nul() {
        let long = "d".repeat(300);
        let tip = tip_of(&long);
        assert_eq!(tip[126], u16::from(b'd'));
        assert_eq!(tip[127], 0);
        assert_eq!(&tip_of("dwso")[..5], &[100, 119, 115, 111, 0]);
    }
}
