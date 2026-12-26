//! Start and end of the window, outside its event loop: OLE, the engine, the
//! controller, and the last save, whichever way the window ends.

use crate::app::console::{self, ErrorSink};
use crate::app::hosted::{self, HostedCore, Start};
use crate::gui::host::{Host, HostEvent, Options, ProxySink, Setup};
use crate::gui::surface::Starter;
use crate::gui::view::AboutInfo;
use crate::gui::view_state;
use crate::paths::ConfigDir;
use crate::ui::controller;
use crate::ui::intent::UiEvent;
use anyhow::{Context, Result};
use std::cell::Cell;
use std::rc::Rc;
use std::sync::Arc;
use std::time::Duration;
use tokio::runtime::Runtime;
use windows::Win32::System::Ole::{OleInitialize, OleUninitialize};
use winit::event_loop::EventLoop;

/// Tests only: never show the window, and end after this many frames.
const EXIT_AFTER_FRAMES: &str = "DWSO_GUI_EXIT_AFTER_FRAMES";

/// Tests only: fail to start the graphics after the window exists.
const REFUSE_START: &str = "DWSO_GUI_REFUSE_START";

/// How long Windows' notice of a log-off waits for the save of the queue. Windows
/// gives an application a few seconds, and it may end the process after that.
const SESSION_END_WAIT: Duration = Duration::from_secs(4);

/// OLE is initialised for the thread that owns the window, which also pumps
/// its messages.
struct Ole;

impl Ole {
    fn init() -> Result<Self> {
        // SAFETY: called once, on the thread that stays the window's.
        unsafe { OleInitialize(None) }.context("initialise OLE")?;
        Ok(Self)
    }
}

impl Drop for Ole {
    fn drop(&mut self) {
        // SAFETY: pairs the successful `OleInitialize` of this thread.
        unsafe { OleUninitialize() };
    }
}

fn options_from_env() -> Result<Options> {
    let exit_after_frames = match std::env::var_os(EXIT_AFTER_FRAMES) {
        None => None,
        Some(value) => {
            let value = value.to_string_lossy();
            Some(
                value
                    .parse::<u32>()
                    .with_context(|| format!("{EXIT_AFTER_FRAMES} is not a number: {value}"))?,
            )
        }
    };
    Ok(Options { exit_after_frames })
}

/// Opens the window and serves the engine until the window closes or a
/// client of the pipe asks dwso to shut down. Returns the exit code.
///
/// Errors before the window loop starts come back as `Err`. Whatever happens
/// after the engine is up is shown through the sink that is valid by then,
/// because the console that the first one may rest on is freed with the window.
pub fn run(
    runtime: &Runtime,
    dir: &ConfigDir,
    pipe_env: Option<&str>,
    sink: ErrorSink,
) -> Result<i32> {
    let options = options_from_env()?;
    // Only together with the frame limit, so that no normal run can set it.
    let refuse_start =
        options.exit_after_frames.is_some() && std::env::var_os(REFUSE_START).is_some();
    let _ole = Ole::init()?;
    let core = match runtime.block_on(hosted::start(dir, pipe_env))? {
        Start::Ready(core) => core,
        Start::Refused(refused) => {
            console::show_error(sink, &refused.message);
            return Ok(refused.code);
        }
    };

    let sink = Rc::new(Cell::new(sink));
    let failure = drive(runtime, dir, &core, options, refuse_start, &sink);
    // Stops the pipe server first, then saves once: on every way out of the
    // window, including a window that could not be opened.
    let saved = runtime.block_on((*core).finish());

    let mut code = 0;
    if let Some(message) = failure {
        console::show_error(sink.get(), &format!("dwso: {message}"));
        code = crate::cli::error::ERROR;
    }
    if let Err(error) = saved {
        console::show_error(sink.get(), &format!("dwso: save the queue: {error:#}"));
        code = crate::cli::error::ERROR;
    }
    Ok(code)
}

/// Runs the window loop with the controller around it. Returns why the window
/// could not be opened or kept, if it could not.
fn drive(
    runtime: &Runtime,
    dir: &ConfigDir,
    core: &HostedCore,
    options: Options,
    refuse_start: bool,
    sink: &Rc<Cell<ErrorSink>>,
) -> Option<String> {
    let event_loop = match EventLoop::<HostEvent>::with_user_event().build() {
        Ok(event_loop) => event_loop,
        Err(error) => return Some(format!("cannot start the event loop: {error}")),
    };
    let proxy = event_loop.create_proxy();
    let controller = controller::start(
        runtime.handle(),
        core,
        Arc::new(ProxySink::new(proxy.clone())),
    );
    // Called by the window when Windows ends the session. The queue is saved
    // here, at once: the controller's stop, which the normal way out runs first,
    // can take 3 s. The loop is told to end afterwards, so that the process
    // leaves by itself if Windows does not end it.
    let on_session_end = {
        let save = core.final_save();
        let handle = runtime.handle().clone();
        let proxy = proxy.clone();
        Box::new(move || {
            let (done, answer) = std::sync::mpsc::channel();
            let task = save.clone();
            handle.spawn(async move {
                let _ = done.send(task.run().await);
            });
            match answer.recv_timeout(SESSION_END_WAIT) {
                Ok(Ok(())) => {}
                Ok(Err(error)) => tracing::error!("the queue was not saved at log-off: {error:#}"),
                Err(_) => {
                    tracing::error!("the queue was not saved at log-off in {SESSION_END_WAIT:?}");
                    // The save goes on; the save at the normal end waits for it.
                    save.forget();
                }
            }
            let _ = proxy.send_event(HostEvent::Ui(UiEvent::Quit));
        })
    };
    let on_window = {
        let sink = sink.clone();
        Box::new(move || sink.set(console::detach(sink.get())))
    };
    // Read before the window exists, so that it opens as it was left.
    let state_file = dir.path().join(view_state::FILE_NAME);
    let mut host = Host::new(
        egui::Context::default(),
        proxy,
        controller.intents(),
        Starter::new(runtime.handle().clone(), refuse_start),
        Setup {
            options,
            about: AboutInfo {
                version: format!("{} ({})", env!("CARGO_PKG_VERSION"), env!("GIT_HASH")),
                pipe: core.pipe_name.clone(),
            },
            saved: view_state::load(&state_file),
            state_file,
            on_window,
            on_session_end,
        },
    );
    let result = event_loop.run_app(&mut host);
    runtime.block_on(controller.stop());

    let mut failure = host.failure();
    if let Err(error) = result {
        failure.get_or_insert(format!("the window loop failed: {error}"));
    }
    failure
}
