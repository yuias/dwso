use anyhow::{Context, Result};
use clap::Parser;
use dwso::app::{bootstrap, logging};
use dwso::cli::{self, Cli};
use dwso::paths::{self, Lookup};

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
    // The only place that looks for the config directory; everything below
    // receives it.
    let dir = paths::resolve(&Lookup::from_process(cli.config.as_deref()))
        .context("find the config directory")?;
    // A command that cannot write its log file still works.
    if let Err(e) = logging::init(&dir, cli.verbose) {
        eprintln!("Warning: file logging is off: {e:#}");
    }

    tracing::info!("starting dwso");
    // `Cli`'s Debug output hides header and referrer values.
    tracing::trace!("CLI arguments: {cli:?}");

    match cli.command {
        Some(command) => {
            let core = bootstrap::init_core(&dir).await?;
            for warning in core.warnings() {
                eprintln!("{warning}");
            }
            Ok(cli::handle_command(command, core).await)
        }
        // Neither the daemon nor the TUI exists yet.
        None => {
            eprintln!("dwso: not implemented");
            Ok(cli::error::ERROR)
        }
    }
}
