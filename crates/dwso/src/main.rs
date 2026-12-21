use anyhow::{Context, Result};
use clap::Parser;
use dwso::app::console::{self, ErrorSink};
use dwso::app::{bootstrap, logging};
use dwso::cli::remote::{self, RouteDecision};
use dwso::cli::{self, Cli};
use dwso::ipc::protocol::PIPE_ENV;
use dwso::paths::{self, ConfigDir, Lookup};
use dwso::tui;

/// What the process was asked to be.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Mode {
    Command,
    Daemon,
    Tui,
    Gui,
}

fn mode(cli: &Cli) -> Mode {
    // `--tui`, `--gui` and `--headless` are ignored with a subcommand; without
    // one, the TUI is the default and `--tui` only names it.
    match (&cli.command, cli.headless, cli.gui) {
        (Some(_), _, _) => Mode::Command,
        (None, true, _) => Mode::Daemon,
        (None, false, true) => Mode::Gui,
        (None, false, false) => Mode::Tui,
    }
}

fn main() {
    // Usage errors exit with 2, `--help` and `--version` with 0.
    let cli = Cli::parse();
    let mode = mode(&cli);
    // Decided before the TUI may allocate a console. The daemon and the
    // commands run unattended or in a shell, so they always use stderr.
    let sink = match mode {
        Mode::Tui | Mode::Gui => console::error_sink(&console::stdio_facts()),
        Mode::Command | Mode::Daemon => ErrorSink::Stderr,
    };
    let result = match tokio::runtime::Runtime::new() {
        Ok(runtime) => {
            let result = match mode {
                // The window owns this thread: winit and OLE need it, so the
                // runtime only serves the tasks that the window starts.
                Mode::Gui => run_gui(&runtime, &cli, sink),
                _ => runtime.block_on(run(cli, mode, sink)),
            };
            // Dropping the runtime would wait for blocking tasks, and a read
            // from an unreachable network path can block for a long time.
            std::mem::forget(runtime);
            result
        }
        Err(e) => Err(anyhow::Error::new(e).context("start the async runtime")),
    };
    let code = match result {
        Ok(code) => code,
        Err(e) => {
            console::show_error(sink, &format!("dwso: {e:#}"));
            cli::error::ERROR
        }
    };
    std::process::exit(code);
}

/// The only place that looks for the config directory and the pipe override;
/// everything below receives them. Also starts the log, whose panic hook is
/// the only trace of a panic when the process has no console.
fn prepare(cli: &Cli) -> Result<(ConfigDir, Option<String>)> {
    let dir = paths::resolve(&Lookup::from_process(cli.config.as_deref()))
        .context("find the config directory")?;
    let pipe_env = std::env::var(PIPE_ENV).ok();
    // A command that cannot write its log file still works.
    if let Err(e) = logging::init(&dir, cli.verbose) {
        eprintln!("Warning: file logging is off: {e:#}");
    }

    tracing::info!("starting dwso");
    // `Cli`'s Debug output hides header and referrer values.
    tracing::trace!("CLI arguments: {cli:?}");
    Ok((dir, pipe_env))
}

#[cfg(windows)]
fn run_gui(runtime: &tokio::runtime::Runtime, cli: &Cli, sink: ErrorSink) -> Result<i32> {
    let (dir, pipe_env) = prepare(cli)?;
    dwso::gui::run::run(runtime, &dir, pipe_env.as_deref(), sink)
}

#[cfg(not(windows))]
fn run_gui(_: &tokio::runtime::Runtime, _: &Cli, _: ErrorSink) -> Result<i32> {
    anyhow::bail!("the window is only available on Windows")
}

async fn run(cli: Cli, mode: Mode, sink: ErrorSink) -> Result<i32> {
    let (dir, pipe_env) = prepare(&cli)?;

    match (mode, cli.command) {
        (Mode::Command, Some(command)) => {
            // Before anything is loaded: a running host takes the command or
            // refuses it, and a refused command never gets to write.
            if let RouteDecision::Handled(code) =
                remote::route(&command, &dir, pipe_env.as_deref()).await
            {
                return Ok(code);
            }
            // Registers files and a registry key only: no config or queue needed.
            let command = match cli::bridge::handle(command) {
                Ok(code) => return Ok(code),
                Err(command) => command,
            };
            let core = bootstrap::init_core(&dir).await?;
            for warning in core.warnings() {
                eprintln!("{warning}");
            }
            Ok(cli::handle_command(command, core).await)
        }
        (Mode::Command, None) => unreachable!("a command mode has a subcommand"),
        (Mode::Daemon, _) => cli::daemon::run(&dir, pipe_env.as_deref()).await,
        (Mode::Gui, _) => unreachable!("the window runs outside the async runtime"),
        (Mode::Tui, _) => {
            tui::run_tui(&dir, pipe_env.as_deref(), &|message| {
                console::show_error(sink, message)
            })
            .await
        }
    }
}
