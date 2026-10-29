use anyhow::{Context, Result};
use clap::Parser;
use dwso::app::{bootstrap, logging};
use dwso::cli::remote::{self, RouteDecision};
use dwso::cli::{self, Cli};
use dwso::ipc::protocol::PIPE_ENV;
use dwso::paths::{self, Lookup};
use dwso::tui;

#[tokio::main]
async fn main() {
    // Usage errors exit with 2, `--help` and `--version` with 0.
    let cli = Cli::parse();
    let code = match run(cli).await {
        Ok(code) => code,
        Err(e) => {
            eprintln!("dwso: {e:#}");
            cli::error::ERROR
        }
    };
    std::process::exit(code);
}

async fn run(cli: Cli) -> Result<i32> {
    // The only place that looks for the config directory and the pipe override;
    // everything below receives them.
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

    match cli.command {
        Some(command) => {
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
        None if cli.headless => cli::daemon::run(&dir, pipe_env.as_deref()).await,
        None => {
            let core = bootstrap::init_core(&dir).await?;
            // Checked before the terminal changes, so the message stays readable;
            // the TUI never edits on top of a file it could not read.
            if let Some(error) = core.config_error.as_ref().or(core.queue_error.as_ref()) {
                eprintln!("Error: {error}");
                return Ok(cli::error::ERROR);
            }
            tui::run_tui(core.state, core.manager).await?;
            Ok(cli::error::SUCCESS)
        }
    }
}
