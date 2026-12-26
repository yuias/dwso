//! The window: one winit window drawn by egui through wgpu. It owns the view
//! and decides when a frame is drawn. The loop sleeps until something happens.

use crate::app::config::Gui;
use crate::gui::clipboard;
use crate::gui::close::{self, CloseAction, CloseSource, SessionEnd};
use crate::gui::drop_target::{DragEvent, DropHooks, DropRegistration, hwnd_of, screen_to_points};
use crate::gui::fonts::FontState;
use crate::gui::icons::{self, Icon};
use crate::gui::style::LookState;
use crate::gui::style::tokens::{WINDOW_MIN_HEIGHT, WINDOW_MIN_WIDTH};
use crate::gui::surface::{Starter, Surface, resize_target};
use crate::gui::title_bar::TitleBar;
use crate::gui::tray::{self, Tray, TrayCommand};
use crate::gui::view::{self, AboutInfo, Frame, Output, ViewState};
use crate::gui::view_state::{self, SavedState};
use crate::ui::intent::{Intent, IntentSender, Notice, UiEvent, UiSink};
use crate::ui::snapshot::Snapshot;
use crate::util::i18n::Translator;
use egui::ViewportId;
use std::cell::Cell;
use std::ffi::c_void;
use std::path::PathBuf;
use std::rc::Rc;
use std::sync::Arc;
use std::time::{Duration, Instant};
use windows::Win32::Graphics::Dwm::{DWMWA_CLOAK, DwmSetWindowAttribute};
use winit::application::ApplicationHandler;
use winit::dpi::{LogicalSize, PhysicalSize};
use winit::event::WindowEvent;
use winit::event_loop::{ActiveEventLoop, ControlFlow, EventLoopProxy};
use winit::platform::windows::{WindowAttributesExtWindows, WindowExtWindows};
use winit::window::{Icon as WindowIcon, Theme as WindowTheme, Window, WindowId};

/// The shortest time between two frames that the program asks for itself. A
/// frame drawn for the window system (a resize, uncovering the window, the
/// pointer) is not held back. Without a gap a frame that cannot be presented
/// would be asked for again at once.
pub const FRAME_INTERVAL: Duration = Duration::from_millis(16);

/// How many times in a row a frame that was not presented is asked for again,
/// until something else asks for one. A surface that is lost is made anew in
/// the next frame, so one retry is the usual cure; the rest is margin.
const MAX_RETRIES: u32 = 3;

/// How long a test run lasts at most.
const TEST_DEADLINE: Duration = Duration::from_secs(20);

/// What reaches the window from other threads. Events are rare, so the size of
/// the largest one does not matter.
#[allow(clippy::large_enum_variant)]
pub enum HostEvent {
    Ui(UiEvent),
    /// What the drop target saw. It is posted from inside OLE's own message
    /// loop, which runs while the user drags.
    Drag(DragEvent),
    /// The graphics device was lost. Nothing is drawn again.
    GraphicsLost(String),
    /// What the icon in the notification area asks for.
    Tray(TrayCommand),
    /// A button of the title bar looks different now.
    TitleBar,
}

/// Delivers the controller's events to the loop, which also wakes it.
pub struct ProxySink(EventLoopProxy<HostEvent>);

impl ProxySink {
    pub fn new(proxy: EventLoopProxy<HostEvent>) -> Self {
        Self(proxy)
    }
}

impl UiSink for ProxySink {
    fn send(&self, event: UiEvent) {
        // The loop has ended: nobody is left to tell.
        let _ = self.0.send_event(HostEvent::Ui(event));
    }
}

/// What a test asks of the window.
#[derive(Debug, Clone, Copy, Default)]
pub struct Options {
    /// The window is never shown, frames are drawn without waiting for the
    /// window system, and the loop ends after this many frames or after 20 s.
    pub exit_after_frames: Option<u32>,
}

/// What the window is started with besides the channels to the engine.
pub struct Setup {
    pub options: Options,
    pub about: AboutInfo,
    /// What was read from the state file, and where it is written again.
    pub saved: SavedState,
    pub state_file: PathBuf,
    /// Runs once the window and its painter exist.
    pub on_window: Box<dyn FnOnce()>,
    /// Saves the queue when Windows ends the session; see [`SessionEnd`].
    pub on_session_end: Box<dyn Fn()>,
}

/// What `about_to_wait` has to do.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Poll {
    Draw,
    /// Sleep until the time, or until the next event if there is none.
    Wait(Option<Instant>),
}

/// When frames are wanted and when they may be drawn.
#[derive(Debug)]
struct Pacer {
    /// A frame is wanted.
    wanted: bool,
    /// A frame was asked of the window system, and its `RedrawRequested` has
    /// not come.
    requested: bool,
    last_frame: Option<Instant>,
    /// When egui asked to be drawn again, for a time that is not now.
    repaint_at: Option<Instant>,
    /// Frames in a row that were not presented and were asked for again.
    retries: u32,
}

impl Pacer {
    /// The first frame is wanted.
    fn new() -> Self {
        Self {
            wanted: true,
            requested: false,
            last_frame: None,
            repaint_at: None,
            retries: 0,
        }
    }

    fn want(&mut self) {
        self.wanted = true;
    }

    /// The window system will send `RedrawRequested` for a frame that it
    /// caused itself.
    fn requested_by_system(&mut self) {
        self.wanted = false;
        self.requested = true;
    }

    /// A window event after which egui wants a frame. Returns whether the
    /// window system is to be asked for it. A window that is not shown gets no
    /// `RedrawRequested`, so a request would stay open for good and block every
    /// frame, the first one included: it is drawn directly instead, and a window
    /// that is hidden for the icon draws nothing.
    fn on_repaint(&mut self, visible: bool, hidden: bool) -> bool {
        if hidden {
            return false;
        }
        if !visible {
            self.want();
            return false;
        }
        self.requested_by_system();
        true
    }

    /// An answer that may never come, as for a minimised window, must not
    /// block the next request.
    fn forget_request(&mut self) {
        self.requested = false;
    }

    /// A frame was drawn or skipped. `delay` is when egui asked for the next
    /// one.
    fn drawn(&mut self, now: Instant, delay: Duration, presented: bool) {
        self.requested = false;
        self.last_frame = Some(now);
        if presented {
            self.retries = 0;
            self.wanted |= delay.is_zero();
        } else if self.retries < MAX_RETRIES {
            // Asked for again, but no more than a few times: a surface that
            // never gives a texture must not cost a frame every 16 ms.
            self.retries += 1;
            self.wanted = true;
        }
        if !delay.is_zero() {
            self.repaint_at = now.checked_add(delay);
        }
    }

    /// A frame was not drawn because the window has no area.
    fn skipped(&mut self, now: Instant) {
        self.requested = false;
        self.last_frame = Some(now);
    }

    fn poll(&mut self, now: Instant, drawable: bool) -> Poll {
        if self.repaint_at.is_some_and(|at| at <= now) {
            self.repaint_at = None;
            self.wanted = true;
        }
        // A window with no area gets no frame and no timer; its `Resized`
        // wakes the loop again.
        if !drawable {
            return Poll::Wait(None);
        }
        if self.wanted && !self.requested {
            let ready = self.last_frame.map_or(now, |last| last + FRAME_INTERVAL);
            if ready <= now {
                self.wanted = false;
                self.requested = true;
                return Poll::Draw;
            }
            return Poll::Wait(Some(self.repaint_at.map_or(ready, |at| at.min(ready))));
        }
        Poll::Wait(self.repaint_at)
    }
}

fn egui_theme(theme: WindowTheme) -> egui::Theme {
    match theme {
        WindowTheme::Dark => egui::Theme::Dark,
        WindowTheme::Light => egui::Theme::Light,
    }
}

/// The icon of the window is the `downloading` symbol in the accent colour:
/// the small one for the title bar, a larger one for the task bar and Alt+Tab.
fn set_window_icon(window: &Window, accent: egui::Color32) {
    let icon =
        |px: u32| match WindowIcon::from_rgba(icons::rgba(Icon::Downloading, px, accent), px, px) {
            Ok(icon) => Some(icon),
            Err(error) => {
                tracing::warn!("the window icon was not made: {error}");
                None
            }
        };
    window.set_window_icon(icon(32));
    window.set_taskbar_icon(icon(64));
}

/// The tooltip of the icon: dwso, and how many downloads run when any does.
fn tray_tip(t: &Translator, running: usize) -> String {
    if running == 0 {
        "dwso".to_string()
    } else {
        t.t_args("gui-tray-tip", &[("count", &running)])
    }
}

fn tray_labels(t: &Translator) -> tray::Labels {
    [
        t.t("gui-tray-open"),
        t.t("gui-cmd-resume-all"),
        t.t("gui-cmd-pause-all"),
        t.t("gui-cmd-quit"),
    ]
}

/// Runs `change` on a window that is not on the screen without the system
/// showing it for a moment. Winit's `set_maximized` and `set_minimized(false)`
/// call `ShowWindow`, which shows the window, and hide it again at the end of
/// the call; cloaked, the window is not composed in between. The window is
/// never left cloaked.
fn unseen(window: &Window, change: impl FnOnce(&Window)) {
    let Ok(hwnd) = hwnd_of(window) else {
        change(window);
        return;
    };
    let cloak = |on: bool| {
        let value = i32::from(on);
        // SAFETY: the window is ours; the value is a 4-byte boolean as the
        // attribute says.
        unsafe {
            DwmSetWindowAttribute(
                hwnd,
                DWMWA_CLOAK,
                (&raw const value).cast::<c_void>(),
                size_of::<i32>() as u32,
            )
        }
    };
    let cloaked = cloak(true).is_ok();
    change(window);
    if cloaked && let Err(error) = cloak(false) {
        tracing::error!("the window stays cloaked: {error}");
    }
}

/// Whether the window is maximised, as far as the state file is concerned. A
/// size without an area belongs to a minimised window, which says nothing: a
/// window that was maximised and then minimised is still a maximised window.
fn tracked_maximised(size: PhysicalSize<u32>, is_maximized: bool, before: bool) -> bool {
    if resize_target(size).is_some() {
        is_maximized
    } else {
        before
    }
}

/// What exists once the window does. The drop target comes first, so that it
/// is revoked before anything that it points to goes, and the painter before
/// the window it draws in.
struct Live {
    /// `None` when OLE refused it: the window works without drops.
    registration: Option<DropRegistration>,
    /// The answer to a log-off. `None` when it could not be installed, and
    /// then a log-off ends the process without a last save.
    /// Held for its drop, which removes the hook.
    _session_end: Option<SessionEnd>,
    /// `None` when the window could not be hooked: it then has the title bar of
    /// Windows above its own.
    title_bar: Option<TitleBar>,
    /// False while a dialog is open: the drop target takes nothing then.
    accepts: Rc<Cell<bool>>,
    /// Pixels per point, for the position of the pointer in a drag.
    scale: Rc<Cell<f32>>,
    surface: Surface,
    input: egui_winit::State,
    window: Arc<Window>,
}

pub struct Host {
    ctx: egui::Context,
    proxy: EventLoopProxy<HostEvent>,
    intents: IntentSender,
    starter: Starter,
    options: Options,
    /// Runs once the window and its painter exist.
    on_window: Option<Box<dyn FnOnce()>>,
    /// Moves into the window's subclass when the window exists.
    on_session_end: Option<Box<dyn Fn()>>,
    state_file: PathBuf,
    /// The size of the window in points while it is neither maximised nor
    /// minimised: what the state file keeps.
    normal_size: (f32, f32),
    /// The window is maximised, as of its last size with an area.
    maximised: bool,
    /// The state file says maximised, and the window has not been shown yet.
    /// It is created normal and maximised when it is first shown, because a
    /// window that is created maximised is shown by winit for a moment.
    maximise_pending: bool,
    live: Option<Live>,
    /// The icon in the notification area, while the setting is `tray`.
    tray: Option<Tray>,
    /// What the tooltip of the icon says now: the number of downloads that run,
    /// and the translator that worded it.
    tray_tip: Option<(usize, Arc<Translator>)>,
    /// The window is hidden for the icon. No frame is drawn and no timer runs
    /// meanwhile; the engine, the pipe and the browser extension go on.
    hidden: bool,
    /// The frame that shows the window again also brings it to the front.
    to_front: bool,
    snapshot: Option<Arc<Snapshot>>,
    /// The `[gui]` settings that the look was last made from.
    gui: Gui,
    /// The theme of Windows, as the window last reported it.
    system_theme: Option<egui::Theme>,
    fonts: FontState,
    look: LookState,
    view: ViewState,
    pacer: Pacer,
    /// The window is shown. Until then, and always in a test, frames are drawn
    /// without waiting for the window system, which sends none for a hidden
    /// window.
    visible: bool,
    frames: u64,
    wakeups: u64,
    started: Instant,
    deadline: Option<Instant>,
    failure: Option<String>,
}

impl Host {
    pub fn new(
        ctx: egui::Context,
        proxy: EventLoopProxy<HostEvent>,
        intents: IntentSender,
        starter: Starter,
        setup: Setup,
    ) -> Self {
        let Setup {
            options,
            about,
            saved,
            state_file,
            on_window,
            on_session_end,
        } = setup;
        let started = Instant::now();
        let gui = Gui::default();
        // The default fonts, before the first frame. The first snapshot
        // installs the configured ones if they differ.
        let mut fonts = FontState::default();
        fonts.sync(&ctx, &gui);
        let mut look = LookState::new();
        look.update(&ctx, &gui, None);
        Self {
            ctx,
            proxy,
            intents,
            starter,
            options,
            on_window: Some(on_window),
            on_session_end: Some(on_session_end),
            state_file,
            normal_size: (saved.width, saved.height),
            maximised: false,
            maximise_pending: saved.maximised,
            live: None,
            tray: None,
            tray_tip: None,
            hidden: false,
            to_front: false,
            snapshot: None,
            gui,
            system_theme: None,
            fonts,
            look,
            view: ViewState {
                about,
                panes: saved.panes(),
                columns: saved.columns(),
                ..ViewState::default()
            },
            pacer: Pacer::new(),
            visible: false,
            frames: 0,
            wakeups: 0,
            started,
            deadline: options.exit_after_frames.map(|_| started + TEST_DEADLINE),
            failure: None,
        }
    }

    /// Why the window could not be opened or kept, if it could not.
    pub fn failure(&mut self) -> Option<String> {
        self.failure.take()
    }

    fn fail(&mut self, event_loop: &ActiveEventLoop, message: String) {
        tracing::error!("{message}");
        self.failure.get_or_insert(message);
        self.exit(event_loop);
    }

    fn open(&mut self, event_loop: &ActiveEventLoop) -> Result<Live, String> {
        // A new window opens on the primary monitor.
        let monitor = event_loop
            .primary_monitor()
            .or_else(|| event_loop.available_monitors().next())
            .map(|monitor| {
                let size = monitor.size().to_logical::<f32>(monitor.scale_factor());
                (size.width, size.height)
            });
        self.normal_size = view_state::fit_to_monitor(self.normal_size, monitor);
        let attributes = Window::default_attributes()
            .with_title("dwso")
            .with_inner_size(LogicalSize::new(self.normal_size.0, self.normal_size.1))
            .with_min_inner_size(LogicalSize::new(WINDOW_MIN_WIDTH, WINDOW_MIN_HEIGHT))
            // Shown after the first frame, so that no empty window flashes.
            .with_visible(false)
            // The window takes drops through OLE itself.
            .with_drag_and_drop(false);
        let window = Arc::new(
            event_loop
                .create_window(attributes)
                .map_err(|error| format!("cannot open the window: {error}"))?,
        );
        // Before the surface, which takes the size of the content.
        let proxy = self.proxy.clone();
        let title_bar = hwnd_of(&window).ok().and_then(|hwnd| {
            TitleBar::install(
                hwnd,
                Box::new(move || {
                    // The loop has ended: nobody is left to tell.
                    let _ = proxy.send_event(HostEvent::TitleBar);
                }),
            )
        });
        if title_bar.is_none() {
            tracing::warn!("the title bar of Windows stays: the window cannot be hooked");
        }
        // The theme can be asked for only now. The first frame is drawn in it.
        self.system_theme = window.theme().map(egui_theme);
        self.look.update(&self.ctx, &self.gui, self.system_theme);
        set_window_icon(&window, self.look.look().palette.accent.to_color32());
        let proxy = self.proxy.clone();
        let surface = Surface::create(
            &self.starter,
            &self.ctx,
            &window,
            event_loop.owned_display_handle(),
            move |message| {
                let _ = proxy.send_event(HostEvent::GraphicsLost(message));
            },
        )?;
        let input = egui_winit::State::new(
            self.ctx.clone(),
            ViewportId::ROOT,
            event_loop,
            Some(window.scale_factor() as f32),
            window.theme(),
            surface.max_texture_side(),
        );
        let scale = Rc::new(Cell::new(window.scale_factor() as f32));
        let proxy = self.proxy.clone();
        let accepts = Rc::new(Cell::new(true));
        let hooks = screen_to_points(&window, scale.clone()).map(|to_points| DropHooks {
            accepts: accepts.clone(),
            to_points,
            post: Box::new(move |event| {
                // The loop has ended: nobody is left to tell.
                let _ = proxy.send_event(HostEvent::Drag(event));
            }),
        });
        let registration = hooks
            .and_then(|hooks| DropRegistration::new(&window, hooks))
            .inspect(|_| tracing::info!("drop target registered"))
            .map_err(|error| tracing::warn!("drag and drop is not available: {error:#}"))
            .ok();
        let session_end = self.on_session_end.take().and_then(|save| {
            let hwnd = hwnd_of(&window).ok()?;
            let installed = SessionEnd::install(hwnd, save);
            if installed.is_none() {
                tracing::warn!("a log-off will not save the queue: the window cannot be hooked");
            }
            installed
        });
        Ok(Live {
            registration,
            _session_end: session_end,
            title_bar,
            accepts,
            scale,
            surface,
            input,
            window,
        })
    }

    /// Gives the look of the current settings and system theme to egui, and
    /// the window the icon in its accent colour. Frames are asked for by the
    /// caller's event.
    fn apply_look(&mut self) {
        if self.look.update(&self.ctx, &self.gui, self.system_theme) {
            let accent = self.look.look().palette.accent.to_color32();
            if let Some(live) = &self.live {
                set_window_icon(&live.window, accent);
            }
            if let Some(tray) = &self.tray {
                tray.set_accent(accent);
            }
        }
    }

    /// Asks for a frame after something changed what the window shows.
    fn ask_for_frame(&mut self) {
        self.pacer.want();
        // While the user holds the title bar or a border, or drags something
        // over the window, Windows runs its own message loop, which delivers
        // events like this one but never reaches `about_to_wait`.
        if self.visible
            && self.pacer.poll(Instant::now(), self.drawable()) == Poll::Draw
            && let Some(live) = &self.live
        {
            live.window.request_redraw();
        }
    }

    /// Whether the window has an area to draw in. A minimised one has none,
    /// and a hidden one is not drawn at all.
    fn drawable(&self) -> bool {
        !self.hidden
            && self
                .live
                .as_ref()
                .is_some_and(|live| resize_target(live.window.inner_size()).is_some())
    }

    fn apply(&mut self, outputs: Vec<Output>, event_loop: &ActiveEventLoop) {
        for output in outputs {
            match output {
                Output::Intent(intent) => self.intents.send(intent),
                // The clipboard is read here, on the window's thread, once for
                // this paste, and not while a frame is being drawn.
                Output::Paste => {
                    let contents = clipboard::read();
                    self.intents.send(clipboard::paste_intent(
                        contents,
                        self.view.target_folder().to_string(),
                    ));
                }
                // The view has opened the dialog itself.
                Output::Dialog(_) | Output::FolderDialog(..) => {}
                Output::CloseRequested => {
                    self.request_close(CloseSource::QuitCommand, event_loop);
                }
            }
        }
    }

    /// Something asks the window to end; what that means is in `close_action`.
    fn request_close(&mut self, source: CloseSource, event_loop: &ActiveEventLoop) {
        // Nothing is known before the first snapshot, and the default setting
        // quits.
        let action = match self.snapshot.clone() {
            Some(snapshot) => {
                // Only the window's own button hides it, and the icon may have
                // gone with Explorer without a word to the program.
                let tray_ready = source == CloseSource::WindowButton
                    && self.tray.as_ref().is_some_and(Tray::verify);
                self.view.request_close(source, &snapshot, tray_ready)
            }
            None => CloseAction::Quit,
        };
        match action {
            CloseAction::Quit => self.exit(event_loop),
            CloseAction::Ask => {
                // The question must be seen.
                if self.hidden {
                    self.show_window();
                }
                self.ask_for_frame();
            }
            CloseAction::Hide => self.hide_window(),
        }
    }

    /// Ends the loop. A menu of the icon that is open would keep the loop in
    /// its own message loop until it is closed.
    fn exit(&self, event_loop: &ActiveEventLoop) {
        if let Some(tray) = &self.tray {
            tray.cancel_menu();
        }
        event_loop.exit();
    }

    fn hide_window(&mut self) {
        let Some(live) = &self.live else {
            return;
        };
        live.window.set_visible(false);
        self.hidden = true;
        // A frame that was asked for would never be answered.
        self.pacer.forget_request();
    }

    /// Shows the window, restores it if it was minimised, and brings it to the
    /// front. A window that was hidden is drawn first, with the snapshot that is
    /// current, and shown by that frame, so that the picture of the last time
    /// is never seen.
    fn show_window(&mut self) {
        let Some(live) = &self.live else {
            return;
        };
        let on_screen = self.visible && !self.hidden;
        if live.window.is_minimized() == Some(true) {
            if on_screen {
                live.window.set_minimized(false);
            } else {
                // The restore shows the window with what it showed last.
                unseen(&live.window, |window| window.set_minimized(false));
            }
        }
        if on_screen {
            tray::bring_to_front(&live.window);
        } else {
            // Also a window that was never shown, because the first frame has
            // not been drawn yet: the frame that shows it is drawn directly.
            self.hidden = false;
            // An answer that never came, as a hidden window sends none, must not
            // hold up the first frame.
            self.pacer.forget_request();
            if self.drawable() {
                self.visible = false;
                self.to_front = true;
                self.pacer.want();
            } else {
                live.window.set_visible(true);
                self.visible = true;
                tray::bring_to_front(&live.window);
            }
        }
    }

    /// Adds or removes the icon as the setting says, and shows a hidden window
    /// that is left without one.
    fn sync_tray(&mut self) {
        if self.live.is_none() {
            return;
        }
        // A test run never shows a window, so it shows no icon either.
        let allowed = self.options.exit_after_frames.is_none();
        let change = close::tray_change(
            self.gui.on_close(),
            allowed,
            self.tray.is_some(),
            self.hidden,
        );
        if change.remove {
            self.tray = None;
            self.tray_tip = None;
        }
        if change.add {
            self.add_tray();
        }
        if change.show_window {
            self.show_window();
        }
    }

    fn add_tray(&mut self) {
        let Some(snapshot) = self.snapshot.clone() else {
            return;
        };
        let proxy = self.proxy.clone();
        let accent = self.look.look().palette.accent.to_color32();
        let running = view::bars::running(&snapshot).0;
        let post = Box::new(move |command| {
            // The loop has ended: nobody is left to tell.
            let _ = proxy.send_event(HostEvent::Tray(command));
        });
        match Tray::new(
            accent,
            &tray_tip(&snapshot.translator, running),
            tray_labels(&snapshot.translator),
            post,
        ) {
            Ok(tray) => {
                self.tray = Some(tray);
                self.tray_tip = Some((running, snapshot.translator.clone()));
            }
            // The window then closes as the setting `ask` says, so that dwso
            // is never out of reach.
            Err(error) => tracing::warn!("no icon in the notification area: {error:#}"),
        }
    }

    /// The tooltip changes with the number of running downloads, and nothing
    /// else is sent to the notification area for a snapshot.
    fn update_tray(&mut self, snapshot: &Snapshot) {
        let Some(tray) = &self.tray else {
            return;
        };
        let running = view::bars::running(snapshot).0;
        let same_words = self
            .tray_tip
            .as_ref()
            .is_some_and(|(_, translator)| Arc::ptr_eq(translator, &snapshot.translator));
        if same_words
            && self
                .tray_tip
                .as_ref()
                .is_some_and(|(count, _)| *count == running)
        {
            return;
        }
        if !same_words {
            tray.set_labels(tray_labels(&snapshot.translator));
        }
        tray.set_tip(&tray_tip(&snapshot.translator, running));
        self.tray_tip = Some((running, snapshot.translator.clone()));
    }

    fn redraw(&mut self, event_loop: &ActiveEventLoop) {
        let now = Instant::now();
        let Some(live) = &mut self.live else {
            self.pacer.skipped(now);
            return;
        };
        // A frame that was asked for before the window was hidden.
        if self.hidden {
            self.pacer.skipped(now);
            return;
        }
        // A minimised window has no area, and nothing is drawn until it has.
        if resize_target(live.window.inner_size()).is_none() {
            self.pacer.skipped(now);
            return;
        }
        let mut outputs = Vec::new();
        if let Some(title_bar) = &live.title_bar {
            self.view.title = title_bar.shown(live.window.is_maximized());
        }
        let input = live.input.take_egui_input(&live.window);
        let snapshot = self.snapshot.clone();
        let look = self.look.look();
        let mut output = self.ctx.run_ui(input, |ui| match &snapshot {
            Some(snapshot) => view::window(
                ui,
                &mut Frame {
                    snapshot,
                    look,
                    state: &mut self.view,
                    out: &mut outputs,
                },
            ),
            // Before the first snapshot there is nothing to show.
            None => {
                egui::CentralPanel::default_margins().show(ui, |_| {});
            }
        });
        if let Some(title_bar) = &live.title_bar {
            title_bar.set_zones(self.view.title_zones, output.pixels_per_point);
        }
        live.input
            .handle_platform_output(&live.window, output.platform_output);
        let primitives = self.ctx.tessellate(output.shapes, output.pixels_per_point);
        let delay = output
            .viewport_output
            .get(&ViewportId::ROOT)
            .map_or(Duration::MAX, |viewport| viewport.repaint_delay);
        let clear = look.palette.frame.to_color32().to_normalized_gamma_f32();
        let presented = live.surface.paint(
            &live.window,
            output.pixels_per_point,
            clear,
            &primitives,
            std::mem::take(&mut output.textures_delta),
        );
        self.frames += 1;
        tracing::trace!(frame = self.frames, presented, ?delay, "frame drawn");
        if self.frames == 1 {
            tracing::info!(
                elapsed_ms = self.started.elapsed().as_millis() as u64,
                presented,
                "first frame drawn"
            );
        }
        let first_show = !self.visible && self.options.exit_after_frames.is_none();
        // The first frame that was drawn is normal-sized. The window is maximised
        // before it is shown, and the next frame, at its final size, shows it.
        let maximise_first = first_show && std::mem::take(&mut self.maximise_pending);
        if maximise_first {
            unseen(&live.window, |window| window.set_maximized(true));
            // `Resized` comes only when this handler has returned.
            live.surface.resized(live.window.inner_size());
        }
        let shown_now = first_show && !maximise_first;
        if shown_now {
            live.window.set_visible(true);
            self.visible = true;
            if std::mem::take(&mut self.to_front) {
                tray::bring_to_front(&live.window);
            }
        }
        // A key that no text field wants is a command of the window, so the
        // keys of the clipboard must reach the view as keys outside a field.
        live.input.set_clipboard_shortcuts(self.view.text_focused);
        live.accepts.set(self.view.accepts_drops());
        self.pacer.drawn(Instant::now(), delay, presented);
        // The first frame, and the first after the window was hidden, was drawn
        // while the window was hidden; the next one is the one the user sees.
        if self.frames == 1 || shown_now || maximise_first {
            self.pacer.want();
        }
        self.apply(outputs, event_loop);
        if self
            .options
            .exit_after_frames
            .is_some_and(|frames| self.frames >= u64::from(frames))
        {
            event_loop.exit();
        }
    }
}

impl ApplicationHandler<HostEvent> for Host {
    fn resumed(&mut self, event_loop: &ActiveEventLoop) {
        if self.live.is_some() || self.failure.is_some() {
            return;
        }
        match self.open(event_loop) {
            Ok(live) => {
                self.live = Some(live);
                if let Some(on_window) = self.on_window.take() {
                    on_window();
                }
                self.sync_tray();
            }
            Err(message) => self.fail(event_loop, message),
        }
    }

    fn user_event(&mut self, event_loop: &ActiveEventLoop, event: HostEvent) {
        match event {
            HostEvent::Ui(UiEvent::Quit) => self.request_close(CloseSource::Pipe, event_loop),
            HostEvent::Ui(event) => {
                if let UiEvent::Snapshot(snapshot) = &event {
                    self.snapshot = Some(snapshot.clone());
                    if snapshot.gui != self.gui {
                        self.gui.clone_from(&snapshot.gui);
                        // `sync` installs only when a font setting changed, and
                        // names a missing font once, at that installation.
                        if let Some(missing) = self.fonts.sync(&self.ctx, &self.gui)
                            && !missing.is_empty()
                        {
                            self.view.notice = Some(Notice::FontMissing(missing.join(", ")));
                        }
                        self.apply_look();
                        self.sync_tray();
                    }
                    self.update_tray(snapshot);
                }
                let mut outputs = Vec::new();
                self.view.on_event(event, &mut outputs);
                self.apply(outputs, event_loop);
                self.ask_for_frame();
            }
            HostEvent::Drag(DragEvent::Drop { pos, data }) => {
                // Sent at once, whether or not a frame can be drawn: a drop
                // onto a window in the background must reach the engine.
                let mut outputs = Vec::new();
                self.view.drop_data(pos, data, &mut outputs);
                self.apply(outputs, event_loop);
                self.ask_for_frame();
            }
            HostEvent::Drag(DragEvent::Over(pos)) => {
                // The target is worked out for every move, and a frame is
                // drawn only when it differs from the one that is shown.
                let mut changed = self.view.drag_over(pos);
                // A drag from another program closes a menu, and the drop
                // is not blocked by it.
                if self.view.menu.is_some() {
                    self.view.close_menu();
                    changed = true;
                }
                if changed {
                    self.ask_for_frame();
                }
            }
            HostEvent::Drag(DragEvent::Leave) => {
                if self.view.drag_leave() {
                    self.ask_for_frame();
                }
            }
            HostEvent::Tray(command) => match command {
                TrayCommand::Open => self.show_window(),
                TrayCommand::ResumeAll => self.intents.send(Intent::ResumeAll),
                TrayCommand::PauseAll => self.intents.send(Intent::PauseAll),
                TrayCommand::Quit => self.request_close(CloseSource::Tray, event_loop),
                // A window that is hidden has no other way back.
                TrayCommand::IconGone => {
                    if self.hidden {
                        self.show_window();
                    }
                }
            },
            HostEvent::TitleBar => self.ask_for_frame(),
            HostEvent::GraphicsLost(message) => {
                self.fail(
                    event_loop,
                    format!("the graphics device was lost: {message}"),
                );
            }
        }
    }

    fn window_event(&mut self, event_loop: &ActiveEventLoop, id: WindowId, event: WindowEvent) {
        let Some(live) = &mut self.live else {
            return;
        };
        if live.window.id() != id {
            return;
        }
        let response = live.input.on_window_event(&live.window, &event);
        // Egui reports a repaint for `RedrawRequested` itself; acting on it
        // would draw frames back to back. Its own requests come through the
        // repaint delay of a frame.
        if response.repaint
            && !matches!(event, WindowEvent::RedrawRequested)
            && self.pacer.on_repaint(self.visible, self.hidden)
        {
            live.window.request_redraw();
        }
        match event {
            WindowEvent::CloseRequested => {
                self.request_close(CloseSource::WindowButton, event_loop)
            }
            WindowEvent::Resized(size) => {
                live.surface.resized(size);
                // Neither a minimised window (no area) nor a maximised one
                // says what size the window has when it is restored.
                let is_maximized = live.window.is_maximized();
                if resize_target(size).is_some() && !is_maximized {
                    let size = size.to_logical::<f32>(live.window.scale_factor());
                    self.normal_size = (size.width, size.height);
                }
                self.maximised = tracked_maximised(size, is_maximized, self.maximised);
                self.pacer.forget_request();
                if resize_target(size).is_some() {
                    self.pacer.want();
                }
            }
            WindowEvent::ScaleFactorChanged {
                scale_factor,
                mut inner_size_writer,
            } => {
                // The window keeps its size in points. A maximised one keeps
                // its pixels, and another answer would restore it.
                if let Some(title_bar) = &live.title_bar
                    && !live.window.is_maximized()
                {
                    let size = live
                        .window
                        .inner_size()
                        .to_logical::<f64>(f64::from(live.scale.get()))
                        .to_physical::<u32>(scale_factor);
                    let height = title_bar.content_height_for_winit(size.height);
                    // Fails only after the event, which is not over yet.
                    let _ =
                        inner_size_writer.request_inner_size(PhysicalSize::new(size.width, height));
                }
                live.scale.set(scale_factor as f32);
            }
            WindowEvent::Focused(false) => {
                // A menu does not stay open in a window that is not in use.
                if self.view.menu.is_some() {
                    self.view.close_menu();
                    self.pacer.want();
                }
            }
            WindowEvent::ThemeChanged(theme) => {
                self.system_theme = Some(egui_theme(theme));
                self.apply_look();
            }
            WindowEvent::RedrawRequested => self.redraw(event_loop),
            _ => {}
        }
    }

    fn about_to_wait(&mut self, event_loop: &ActiveEventLoop) {
        self.wakeups += 1;
        let now = Instant::now();
        if self.deadline.is_some_and(|deadline| deadline <= now) {
            tracing::warn!("the test run reached its time limit");
            event_loop.exit();
        }
        if event_loop.exiting() {
            // The loop checks for the exit only after a wake, and nothing is
            // left that would wake it.
            event_loop.set_control_flow(ControlFlow::Poll);
            return;
        }
        let drawable = self.drawable();
        let mut poll = self.pacer.poll(now, drawable);
        if poll == Poll::Draw {
            let direct = !self.visible;
            if direct {
                self.redraw(event_loop);
            } else if let Some(live) = &self.live {
                live.window.request_redraw();
            }
            // The state after the frame, or after asking for one.
            poll = self.pacer.poll(Instant::now(), drawable);
        }
        // A frame that was just drawn may have been the last one.
        if event_loop.exiting() {
            event_loop.set_control_flow(ControlFlow::Poll);
            return;
        }
        let wake_at = match poll {
            Poll::Wait(at) => at,
            // Cannot follow a frame that was just drawn.
            Poll::Draw => Some(Instant::now() + FRAME_INTERVAL),
        };
        let wake_at = match (wake_at, self.deadline) {
            (Some(a), Some(b)) => Some(a.min(b)),
            (a, b) => a.or(b),
        };
        event_loop.set_control_flow(wake_at.map_or(ControlFlow::Wait, ControlFlow::WaitUntil));
    }

    fn exiting(&mut self, _event_loop: &ActiveEventLoop) {
        tracing::info!(
            frames = self.frames,
            wakeups = self.wakeups,
            "window loop ended"
        );
        // First: OLE must not call the target of a window that is going away.
        if let Some(live) = &mut self.live {
            live.registration = None;
        }
        // Dropping the window only posts a message that nobody reads any more,
        // so it would stay on the screen, dead, until the last save is done.
        if let Some(live) = &self.live {
            live.window.set_visible(false);
        }
        // The icon goes before the window: it must not stay behind in the
        // notification area when the process ends.
        self.tray = None;
        // Only a window that was opened and did not fail leaves a state: a
        // refused start must not replace a good file with the defaults.
        if self.live.is_some() && self.failure.is_none() {
            let state = SavedState::of(
                self.normal_size,
                // A window that has not been shown yet keeps what the file said.
                self.maximised || self.maximise_pending,
                &self.view.panes,
                &self.view.columns,
            );
            if let Err(error) = view_state::save(&self.state_file, &state) {
                tracing::warn!("cannot write the window state: {error:#}");
            }
        }
        // The painter goes before the window.
        self.live = None;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_tooltip_of_the_icon_counts_the_running_downloads_and_the_menu_has_four_items() {
        let en = Translator::new("en", None);
        assert_eq!(tray_tip(&en, 0), "dwso");
        assert_eq!(tray_tip(&en, 2), "dwso: 2 downloading");
        assert_eq!(
            tray_labels(&en),
            ["Open dwso", "Resume all", "Pause all", "Quit"]
        );
        let ja = Translator::new("ja", None);
        assert_eq!(tray_tip(&ja, 2), "dwso: 2件をダウンロード中");
        assert_eq!(tray_labels(&ja)[0], "dwso を開く");
    }

    fn at(base: Instant, ms: u64) -> Instant {
        base + Duration::from_millis(ms)
    }

    /// A pacer that drew its first frame at `base`, with nothing more asked.
    fn idle(base: Instant) -> Pacer {
        let mut pacer = Pacer::new();
        assert_eq!(pacer.poll(base, true), Poll::Draw);
        pacer.drawn(base, Duration::MAX, true);
        pacer
    }

    #[test]
    fn an_idle_window_has_no_frame_and_no_timer() {
        let base = Instant::now();
        let mut pacer = idle(base);
        assert_eq!(pacer.poll(at(base, 1), true), Poll::Wait(None));
        assert_eq!(pacer.poll(at(base, 60_000), true), Poll::Wait(None));
    }

    #[test]
    fn frames_that_the_program_asks_for_keep_a_gap() {
        let base = Instant::now();
        let mut pacer = idle(base);
        pacer.want();
        let due = at(base, 16);
        assert_eq!(pacer.poll(at(base, 5), true), Poll::Wait(Some(due)));
        assert_eq!(pacer.poll(due, true), Poll::Draw);
        // Asked for, and not answered yet: no second request.
        pacer.want();
        assert_eq!(pacer.poll(at(base, 40), true), Poll::Wait(None));
    }

    #[test]
    fn a_delayed_repaint_of_egui_comes_when_it_is_due_and_not_before() {
        let base = Instant::now();
        let mut pacer = idle(base);
        pacer.drawn(at(base, 100), Duration::from_millis(500), true);
        assert_eq!(
            pacer.poll(at(base, 200), true),
            Poll::Wait(Some(at(base, 600)))
        );
        assert_eq!(pacer.poll(at(base, 600), true), Poll::Draw);
    }

    #[test]
    fn a_frame_that_is_not_presented_is_asked_for_a_few_times_only() {
        let base = Instant::now();
        let mut pacer = idle(base);
        let mut now = base;
        let mut drawn = 0;
        // Something keeps wanting frames, and none of them is shown.
        pacer.want();
        for _ in 0..20 {
            now += FRAME_INTERVAL;
            if pacer.poll(now, true) == Poll::Draw {
                drawn += 1;
                pacer.drawn(now, Duration::ZERO, false);
            }
        }
        assert_eq!(drawn, MAX_RETRIES + 1);
        assert_eq!(pacer.poll(now + FRAME_INTERVAL, true), Poll::Wait(None));
        // A frame that is shown starts the count again.
        pacer.want();
        now += FRAME_INTERVAL;
        assert_eq!(pacer.poll(now, true), Poll::Draw);
        pacer.drawn(now, Duration::MAX, true);
        assert_eq!(pacer.retries, 0);
    }

    #[test]
    fn a_window_with_no_area_gets_no_frame_and_no_timer() {
        let base = Instant::now();
        let mut pacer = idle(base);
        pacer.want();
        assert_eq!(pacer.poll(at(base, 100), false), Poll::Wait(None));
        // It was wanted all along, and is drawn once there is an area again.
        assert_eq!(pacer.poll(at(base, 200), true), Poll::Draw);
    }

    #[test]
    fn a_request_that_a_hidden_window_never_answers_does_not_block_the_first_frame_after_it() {
        let base = Instant::now();
        let mut pacer = idle(base);
        // The system was asked for a frame as the window lost the focus, and
        // the window was hidden then, so no `RedrawRequested` follows.
        pacer.requested_by_system();
        pacer.want();
        assert_eq!(pacer.poll(at(base, 100), true), Poll::Wait(None));
        // Showing the window forgets the request and asks for a frame.
        pacer.forget_request();
        pacer.want();
        assert_eq!(pacer.poll(at(base, 200), true), Poll::Draw);
    }

    #[test]
    fn an_event_before_the_window_is_shown_does_not_block_the_frame_that_shows_it() {
        let base = Instant::now();
        // Before the very first frame: the window is neither shown nor hidden.
        let mut pacer = Pacer::new();
        assert!(!pacer.on_repaint(false, false));
        assert_eq!(pacer.poll(base, true), Poll::Draw);

        // Between Open and the frame that shows the window again: `show_window`
        // asked for the frame, then the restore of the window sent an event.
        let mut pacer = idle(base);
        pacer.forget_request();
        pacer.want();
        assert!(!pacer.on_repaint(false, false));
        assert_eq!(pacer.poll(at(base, 100), true), Poll::Draw);

        // A shown window asks the system, which answers with `RedrawRequested`;
        // a hidden one asks for nothing.
        let mut pacer = idle(base);
        assert!(pacer.on_repaint(true, false));
        assert_eq!(pacer.poll(at(base, 100), true), Poll::Wait(None));
        let mut pacer = idle(base);
        assert!(!pacer.on_repaint(true, true));
        assert_eq!(pacer.poll(at(base, 100), true), Poll::Wait(None));
    }

    #[test]
    fn a_window_that_was_maximised_and_then_minimised_is_still_maximised() {
        let size = |width, height| PhysicalSize::new(width, height);
        // Maximised, then minimised (no area, and winit reports it as not
        // maximised), then restored to the maximised state, then to normal.
        let mut maximised = false;
        maximised = tracked_maximised(size(3840, 2089), true, maximised);
        assert!(maximised);
        maximised = tracked_maximised(size(0, 0), false, maximised);
        assert!(maximised);
        maximised = tracked_maximised(size(3840, 2089), true, maximised);
        assert!(maximised);
        maximised = tracked_maximised(size(900, 600), false, maximised);
        assert!(!maximised);
        // A window that was normal stays normal while it is minimised.
        assert!(!tracked_maximised(size(0, 0), false, maximised));
    }

    #[test]
    fn an_unanswered_request_does_not_block_the_next_one() {
        let base = Instant::now();
        let mut pacer = idle(base);
        pacer.want();
        assert_eq!(pacer.poll(at(base, 20), true), Poll::Draw);
        // `RedrawRequested` never came, as for a window that was minimised.
        pacer.forget_request();
        pacer.want();
        assert_eq!(pacer.poll(at(base, 40), true), Poll::Draw);
    }
}
