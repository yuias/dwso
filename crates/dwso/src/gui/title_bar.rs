//! The title bar that dwso draws itself: the row of the menus reaches to the top
//! edge of the window and holds the buttons that Windows would draw.
//!
//! The window stays an ordinary one with a caption, so Windows keeps the
//! borders to resize it, the shadow, the animations and the snapping. Only the
//! caption is taken into the client area, and the hit test tells Windows which
//! part of the row is what. All of this is the same on Windows 10 and 11.
//!
//! Winit does not know of it. Where it turns the size of the content into that
//! of the window it still adds a caption, which [`TitleBar::install`], the
//! smallest size and [`TitleBar::content_height_for_winit`] take off again.

use egui::{Pos2, Rect, pos2};
use std::cell::Cell;
use std::ffi::c_void;
use windows::Win32::Foundation::{HWND, LPARAM, LRESULT, POINT, RECT, WPARAM};
use windows::Win32::Graphics::Dwm::{DWMWA_VISIBLE_FRAME_BORDER_THICKNESS, DwmGetWindowAttribute};
use windows::Win32::Graphics::Gdi::{
    GetMonitorInfoW, MONITOR_DEFAULTTONEAREST, MONITORINFO, MonitorFromWindow, ScreenToClient,
};
use windows::Win32::UI::HiDpi::{
    AdjustWindowRectExForDpi, GetDpiForWindow, GetSystemMetricsForDpi,
};
use windows::Win32::UI::Input::KeyboardAndMouse::{
    TME_LEAVE, TME_NONCLIENT, TRACKMOUSEEVENT, TrackMouseEvent,
};
use windows::Win32::UI::Shell::{
    ABE_BOTTOM, ABE_LEFT, ABE_RIGHT, ABE_TOP, ABM_GETAUTOHIDEBAREX, APPBARDATA, DefSubclassProc,
    RemoveWindowSubclass, SHAppBarMessage, SetWindowSubclass,
};
use windows::Win32::UI::WindowsAndMessaging::{
    EnableMenuItem, GWL_EXSTYLE, GWL_STYLE, GetSystemMenu, GetWindowLongW, GetWindowRect,
    HTCAPTION, HTCLIENT, HTCLOSE, HTMAXBUTTON, HTMINBUTTON, HTSYSMENU, HTTOP, IsZoomed,
    MF_BYCOMMAND, MF_ENABLED, MF_GRAYED, MINMAXINFO, NCCALCSIZE_PARAMS, PostMessageW, SC_CLOSE,
    SC_MAXIMIZE, SC_MINIMIZE, SC_MOVE, SC_RESTORE, SC_SIZE, SM_CXPADDEDBORDER, SM_CYSIZEFRAME,
    SWP_FRAMECHANGED, SWP_NOACTIVATE, SWP_NOMOVE, SWP_NOZORDER, SetForegroundWindow, SetWindowPos,
    TPM_RETURNCMD, TrackPopupMenu, WINDOW_EX_STYLE, WINDOW_STYLE, WM_GETMINMAXINFO, WM_NCCALCSIZE,
    WM_NCDESTROY, WM_NCHITTEST, WM_NCLBUTTONDBLCLK, WM_NCLBUTTONDOWN, WM_NCLBUTTONUP,
    WM_NCMOUSELEAVE, WM_NCMOUSEMOVE, WM_NCRBUTTONUP, WM_SYSCOMMAND,
};

/// The buttons at the right end, from the left.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CaptionButton {
    Minimise,
    /// Restores the window while it is maximised.
    Maximise,
    Close,
}

impl CaptionButton {
    pub const ALL: [CaptionButton; 3] = [Self::Minimise, Self::Maximise, Self::Close];
}

/// What a point of the window is to Windows.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Part {
    /// The view handles the pointer.
    Client,
    /// The upper edge, which resizes the window.
    TopEdge,
    /// Moves the window.
    Caption,
    /// Opens the system menu.
    Icon,
    Button(CaptionButton),
}

/// Where the parts of the row are, in points, as the last frame drew them.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Zones {
    pub bar: Rect,
    pub icon: Rect,
    pub buttons: [Rect; 3],
    /// The items of the menu bar.
    pub items: [Rect; 5],
    /// A menu is open: a click beside it, also one on this row, closes it.
    pub menu_open: bool,
    /// A dialog is open: the items do nothing, and the window moves by them.
    pub dialog_open: bool,
}

impl Default for Zones {
    fn default() -> Self {
        Self {
            bar: Rect::NOTHING,
            icon: Rect::NOTHING,
            buttons: [Rect::NOTHING; 3],
            items: [Rect::NOTHING; 5],
            menu_open: false,
            dialog_open: false,
        }
    }
}

impl Zones {
    /// `edge` is the height of the part that resizes, 0 for a maximised window.
    pub fn part(&self, at: Pos2, edge: f32) -> Part {
        if at.y < edge {
            return Part::TopEdge;
        }
        for (button, rect) in CaptionButton::ALL.into_iter().zip(self.buttons) {
            if rect.contains(at) {
                return Part::Button(button);
            }
        }
        if self.menu_open || !self.bar.contains(at) {
            return Part::Client;
        }
        if self.icon.contains(at) {
            return Part::Icon;
        }
        if !self.dialog_open && self.items.iter().any(|item| item.contains(at)) {
            return Part::Client;
        }
        Part::Caption
    }
}

/// What the view needs to draw the row.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Shown {
    pub hovered: Option<CaptionButton>,
    pub pressed: Option<CaptionButton>,
    pub maximised: bool,
    /// Windows draws no border along the upper edge, so dwso draws a line.
    pub top_line: bool,
}

struct State {
    zones: Cell<Zones>,
    /// Physical pixels in a point.
    scale: Cell<f32>,
    hovered: Cell<Option<CaptionButton>>,
    pressed: Cell<Option<CaptionButton>>,
    /// A button looks different now. Called inside a message of the window.
    changed: Box<dyn Fn()>,
}

/// The identifier of the subclass; `close.rs` has another one.
const SUBCLASS_ID: usize = 2;

/// It must be dropped before its window.
pub struct TitleBar {
    hwnd: HWND,
    state: *mut State,
    top_line: bool,
}

impl TitleBar {
    /// `changed` must not touch the state that the event loop's handler holds.
    pub fn install(hwnd: HWND, changed: Box<dyn Fn()>) -> Option<Self> {
        let state = Box::into_raw(Box::new(State {
            zones: Cell::default(),
            scale: Cell::new(1.0),
            hovered: Cell::new(None),
            pressed: Cell::new(None),
            changed,
        }));
        // SAFETY: the window belongs to this thread. The state is freed only in
        // `drop`, after the subclass is removed.
        let installed =
            unsafe { SetWindowSubclass(hwnd, Some(subclass_proc), SUBCLASS_ID, state as usize) };
        if !installed.as_bool() {
            // SAFETY: the subclass was not installed, so nothing else has the pointer.
            drop(unsafe { Box::from_raw(state) });
            return None;
        }

        // The frame is worked out anew, without a caption, and the content
        // keeps the height that it was created with.
        let mut rect = RECT::default();
        // SAFETY: plain calls on a window of this thread.
        unsafe {
            if GetWindowRect(hwnd, &mut rect).is_ok() {
                let height = rect.bottom - rect.top - caption_inset(hwnd, GetDpiForWindow(hwnd));
                let _ = SetWindowPos(
                    hwnd,
                    None,
                    0,
                    0,
                    rect.right - rect.left,
                    height,
                    SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE,
                );
            }
        }

        // Windows 11 draws its border around the whole window and knows this
        // attribute; Windows 10 draws none over the client area.
        let mut thickness = 0u32;
        // SAFETY: the value is a 4-byte integer as the attribute says.
        let has_border = unsafe {
            DwmGetWindowAttribute(
                hwnd,
                DWMWA_VISIBLE_FRAME_BORDER_THICKNESS,
                (&raw mut thickness).cast::<c_void>(),
                size_of::<u32>() as u32,
            )
        }
        .is_ok();
        Some(Self {
            hwnd,
            state,
            top_line: !has_border,
        })
    }

    fn state(&self) -> &State {
        // SAFETY: the state lives until `drop`, and is only read through
        // shared references.
        unsafe { &*self.state }
    }

    /// Takes over where the frame that was just drawn has its parts.
    pub fn set_zones(&self, zones: Zones, scale: f32) {
        self.state().zones.set(zones);
        self.state().scale.set(scale);
    }

    pub fn shown(&self, maximised: bool) -> Shown {
        Shown {
            hovered: self.state().hovered.get(),
            pressed: self.state().pressed.get(),
            maximised,
            top_line: self.top_line && !maximised,
        }
    }

    /// The height to ask winit for so that the content gets `height` pixels:
    /// winit adds a caption to what it is asked for. The caption is that of the
    /// DPI that the window has now, which is what winit adds too.
    pub fn content_height_for_winit(&self, height: u32) -> u32 {
        // SAFETY: a plain query.
        let inset = caption_inset(self.hwnd, unsafe { GetDpiForWindow(self.hwnd) });
        height.saturating_sub(inset as u32)
    }
}

impl Drop for TitleBar {
    fn drop(&mut self) {
        // SAFETY: pairs the successful `install`. A window that is gone has
        // lost its subclass already, which only makes the call fail.
        unsafe {
            let _ = RemoveWindowSubclass(self.hwnd, Some(subclass_proc), SUBCLASS_ID);
            drop(Box::from_raw(self.state));
        }
    }
}

/// How far a caption and the border above it reach into a window, in pixels.
fn caption_inset(hwnd: HWND, dpi: u32) -> i32 {
    let mut rect = RECT::default();
    // SAFETY: plain queries; `rect` is a valid out pointer.
    let adjusted = unsafe {
        AdjustWindowRectExForDpi(
            &mut rect,
            WINDOW_STYLE(GetWindowLongW(hwnd, GWL_STYLE) as u32),
            false,
            WINDOW_EX_STYLE(GetWindowLongW(hwnd, GWL_EXSTYLE) as u32),
            dpi,
        )
    };
    if adjusted.is_ok() { -rect.top } else { 0 }
}

/// The height of the border that resizes a window, in pixels.
fn border(hwnd: HWND) -> i32 {
    // SAFETY: plain queries.
    unsafe {
        let dpi = GetDpiForWindow(hwnd);
        GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi)
    }
}

/// Leaves two pixels of a maximised window's edge to a taskbar that hides
/// itself there. A window that covers the whole monitor would keep the pointer
/// from calling it.
fn spare_hidden_taskbar(hwnd: HWND, client: &mut RECT) {
    const STRIP: i32 = 2;
    let mut monitor = MONITORINFO {
        cbSize: size_of::<MONITORINFO>() as u32,
        ..Default::default()
    };
    // SAFETY: `monitor` has its size set, as the call needs.
    let known = unsafe {
        GetMonitorInfoW(
            MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST),
            &mut monitor,
        )
    };
    if !known.as_bool() {
        return;
    }
    let hides_at = |edge: u32| {
        let mut data = APPBARDATA {
            cbSize: size_of::<APPBARDATA>() as u32,
            uEdge: edge,
            rc: monitor.rcMonitor,
            ..Default::default()
        };
        // SAFETY: `data` has its size set, as the call needs.
        unsafe { SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &mut data) != 0 }
    };
    if hides_at(ABE_BOTTOM) {
        client.bottom -= STRIP;
    } else if hides_at(ABE_TOP) {
        client.top += STRIP;
    } else if hides_at(ABE_LEFT) {
        client.left += STRIP;
    } else if hides_at(ABE_RIGHT) {
        client.right -= STRIP;
    }
}

/// The point that a mouse message carries in `lparam`, on the screen.
fn point_of(lparam: LPARAM) -> POINT {
    POINT {
        x: i32::from(lparam.0 as i16),
        y: i32::from((lparam.0 >> 16) as i16),
    }
}

fn button_of(hit: WPARAM) -> Option<CaptionButton> {
    match hit.0 as u32 {
        HTMINBUTTON => Some(CaptionButton::Minimise),
        HTMAXBUTTON => Some(CaptionButton::Maximise),
        HTCLOSE => Some(CaptionButton::Close),
        _ => None,
    }
}

/// Opens the system menu at a point of the screen. Windows does it by itself
/// for the icon and for Alt+Space, but not for a right click here.
fn system_menu(hwnd: HWND, at: POINT) {
    // SAFETY: plain calls on the menu of a window of this thread. Opening it
    // runs a message loop, which is why nothing is borrowed here.
    unsafe {
        let menu = GetSystemMenu(hwnd, false);
        let zoomed = IsZoomed(hwnd).as_bool();
        for (command, enabled) in [
            (SC_RESTORE, zoomed),
            (SC_MOVE, !zoomed),
            (SC_SIZE, !zoomed),
            (SC_MAXIMIZE, !zoomed),
        ] {
            let state = if enabled { MF_ENABLED } else { MF_GRAYED };
            let _ = EnableMenuItem(menu, command, MF_BYCOMMAND | state);
        }
        // A menu closes by a click elsewhere only for the window in front.
        let _ = SetForegroundWindow(hwnd);
        let command = TrackPopupMenu(menu, TPM_RETURNCMD, at.x, at.y, None, hwnd, None);
        if command.0 != 0 {
            let _ = PostMessageW(
                Some(hwnd),
                WM_SYSCOMMAND,
                WPARAM(command.0 as usize),
                LPARAM(0),
            );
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
    // SAFETY: `data` is the state of `install`, which outlives the subclass.
    let state = unsafe { &*(data as *const State) };
    // SAFETY: passes the message on to the next procedure of the chain.
    let next = || unsafe { DefSubclassProc(hwnd, message, wparam, lparam) };
    let show = |hovered, pressed| {
        let before = (state.hovered.get(), state.pressed.get());
        state.hovered.set(hovered);
        state.pressed.set(pressed);
        if before != (hovered, pressed) {
            (state.changed)();
        }
    };
    match message {
        WM_NCCALCSIZE if wparam.0 != 0 => {
            // SAFETY: with a true `wparam` the message carries this struct.
            let client = unsafe { &mut (*(lparam.0 as *mut NCCALCSIZE_PARAMS)).rgrc[0] };
            let top = client.top;
            let result = next();
            if result.0 != 0 {
                return result;
            }
            client.top = top;
            // SAFETY: a plain query.
            if unsafe { IsZoomed(hwnd) }.as_bool() {
                // A maximised window reaches over the monitor by its borders.
                client.top += border(hwnd);
                spare_hidden_taskbar(hwnd, client);
            }
            LRESULT(0)
        }
        WM_NCHITTEST => {
            // The borders at the other three sides are still Windows' own.
            let result = next();
            if result.0 != HTCLIENT as isize {
                return result;
            }
            let mut at = point_of(lparam);
            // SAFETY: `at` is a valid pointer.
            let _ = unsafe { ScreenToClient(hwnd, &mut at) };
            // SAFETY: a plain query.
            let edge = if unsafe { IsZoomed(hwnd) }.as_bool() {
                0
            } else {
                border(hwnd)
            };
            let scale = state.scale.get();
            let part = state.zones.get().part(
                pos2(at.x as f32 / scale, at.y as f32 / scale),
                edge as f32 / scale,
            );
            LRESULT(match part {
                Part::Client => HTCLIENT,
                Part::TopEdge => HTTOP,
                Part::Caption => HTCAPTION,
                Part::Icon => HTSYSMENU,
                Part::Button(CaptionButton::Minimise) => HTMINBUTTON,
                Part::Button(CaptionButton::Maximise) => HTMAXBUTTON,
                Part::Button(CaptionButton::Close) => HTCLOSE,
            } as isize)
        }
        WM_NCMOUSEMOVE => {
            let hovered = button_of(wparam);
            if hovered.is_some() {
                let mut track = TRACKMOUSEEVENT {
                    cbSize: size_of::<TRACKMOUSEEVENT>() as u32,
                    dwFlags: TME_LEAVE | TME_NONCLIENT,
                    hwndTrack: hwnd,
                    dwHoverTime: 0,
                };
                // SAFETY: `track` has its size set, as the call needs.
                let _ = unsafe { TrackMouseEvent(&mut track) };
            }
            show(hovered, state.pressed.get().filter(|_| hovered.is_some()));
            next()
        }
        WM_NCMOUSELEAVE => {
            show(None, None);
            next()
        }
        // Not passed on: Windows would draw a button of its own.
        WM_NCLBUTTONDOWN | WM_NCLBUTTONDBLCLK if button_of(wparam).is_some() => {
            let button = button_of(wparam);
            show(button, button);
            LRESULT(0)
        }
        WM_NCLBUTTONUP if button_of(wparam).is_some() => {
            let button = button_of(wparam);
            let pressed = state.pressed.get();
            show(button, None);
            if pressed == button {
                // SAFETY: plain calls on a window of this thread.
                unsafe {
                    let command = match button {
                        Some(CaptionButton::Minimise) => SC_MINIMIZE,
                        Some(CaptionButton::Maximise) if IsZoomed(hwnd).as_bool() => SC_RESTORE,
                        Some(CaptionButton::Maximise) => SC_MAXIMIZE,
                        _ => SC_CLOSE,
                    };
                    let _ =
                        PostMessageW(Some(hwnd), WM_SYSCOMMAND, WPARAM(command as usize), lparam);
                }
            }
            LRESULT(0)
        }
        WM_NCRBUTTONUP if matches!(wparam.0 as u32, HTCAPTION | HTSYSMENU) => {
            system_menu(hwnd, point_of(lparam));
            LRESULT(0)
        }
        WM_GETMINMAXINFO => {
            let result = next();
            // SAFETY: the message carries this struct. A plain query.
            unsafe {
                let limits = &mut *(lparam.0 as *mut MINMAXINFO);
                limits.ptMinTrackSize.y -= caption_inset(hwnd, GetDpiForWindow(hwnd));
            }
            result
        }
        WM_NCDESTROY => {
            // SAFETY: removes this subclass from the window that is going.
            let _ = unsafe { RemoveWindowSubclass(hwnd, Some(subclass_proc), SUBCLASS_ID) };
            next()
        }
        _ => next(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rect(left: f32, right: f32) -> Rect {
        Rect::from_min_max(pos2(left, 0.0), pos2(right, 40.0))
    }

    fn zones() -> Zones {
        let mut items = [Rect::NOTHING; 5];
        items[0] = Rect::from_min_max(pos2(50.0, 6.0), pos2(90.0, 34.0));
        Zones {
            bar: rect(0.0, 800.0),
            icon: rect(0.0, 44.0),
            buttons: [rect(662.0, 708.0), rect(708.0, 754.0), rect(754.0, 800.0)],
            items,
            ..Zones::default()
        }
    }

    #[test]
    fn every_point_of_the_row_is_one_part() {
        let table = [
            (400.0, 3.0, Part::TopEdge),
            (780.0, 3.0, Part::TopEdge),
            (20.0, 20.0, Part::Icon),
            (70.0, 20.0, Part::Client),
            // Beside an item of the menu bar the window is moved.
            (47.0, 20.0, Part::Caption),
            (400.0, 20.0, Part::Caption),
            (670.0, 20.0, Part::Button(CaptionButton::Minimise)),
            (720.0, 20.0, Part::Button(CaptionButton::Maximise)),
            (799.0, 20.0, Part::Button(CaptionButton::Close)),
            (400.0, 60.0, Part::Client),
        ];
        for (x, y, want) in table {
            assert_eq!(zones().part(pos2(x, y), 8.0), want, "{x} {y}");
        }
        // Maximised, the close button reaches into the corner of the screen.
        assert_eq!(
            zones().part(pos2(799.0, 0.0), 0.0),
            Part::Button(CaptionButton::Close)
        );
    }

    #[test]
    fn an_open_menu_gets_the_clicks_beside_it_and_a_dialog_lets_the_window_move() {
        let menu = Zones {
            menu_open: true,
            ..zones()
        };
        assert_eq!(menu.part(pos2(400.0, 20.0), 8.0), Part::Client);
        assert_eq!(menu.part(pos2(20.0, 20.0), 8.0), Part::Client);
        let close = Part::Button(CaptionButton::Close);
        assert_eq!(menu.part(pos2(780.0, 20.0), 8.0), close);

        let dialog = Zones {
            dialog_open: true,
            ..zones()
        };
        assert_eq!(dialog.part(pos2(70.0, 20.0), 8.0), Part::Caption);
        assert_eq!(dialog.part(pos2(780.0, 20.0), 8.0), close);
    }

    #[test]
    fn nothing_is_known_before_the_first_frame() {
        assert_eq!(Zones::default().part(pos2(5.0, 20.0), 8.0), Part::Client);
    }
}
