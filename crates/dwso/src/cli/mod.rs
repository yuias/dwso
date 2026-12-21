use clap::{Parser, Subcommand};

pub mod bridge;
pub mod daemon;
pub mod error;
pub mod handler_misc;
pub mod handler_tasks;
pub mod output;
pub mod remote;

/// A `--header "Name: value"` argument. Holds the raw, unparsed/unvalidated
/// string (that happens in `handler_tasks::parse_header_arg`); this type only
/// exists so `{:?}` on the parsed `Cli` (used by the `-v` trace log in
/// `main`) never prints the value, which may be a secret such as a
/// `Cookie` or `Authorization` header. The name is kept visible since it is
/// useful for debugging and is not itself a secret.
#[derive(Clone, PartialEq, Eq)]
pub struct HeaderArg(pub String);

impl std::fmt::Debug for HeaderArg {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self.0.split_once(':') {
            Some((name, _)) => write!(f, "{}: <redacted>", name.trim()),
            None => write!(f, "<redacted>"),
        }
    }
}

impl std::str::FromStr for HeaderArg {
    type Err = std::convert::Infallible;
    fn from_str(s: &str) -> Result<Self, Self::Err> {
        Ok(HeaderArg(s.to_string()))
    }
}

impl std::ops::Deref for HeaderArg {
    type Target = str;
    fn deref(&self) -> &str {
        &self.0
    }
}

/// A `--referrer` argument. Same rationale as `HeaderArg`: a referrer URL
/// can itself carry a secret (a token in the query string, for example), so
/// `{:?}` never prints it.
#[derive(Clone, PartialEq, Eq)]
pub struct RedactedArg(pub String);

impl std::fmt::Debug for RedactedArg {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "<redacted>")
    }
}

impl std::str::FromStr for RedactedArg {
    type Err = std::convert::Infallible;
    fn from_str(s: &str) -> Result<Self, Self::Err> {
        Ok(RedactedArg(s.to_string()))
    }
}

impl std::ops::Deref for RedactedArg {
    type Target = str;
    fn deref(&self) -> &str {
        &self.0
    }
}

/// dwso - A classic-style download manager
#[derive(Parser, Debug)]
#[command(name = "dwso")]
#[command(version = concat!(env!("CARGO_PKG_VERSION"), " (", env!("GIT_HASH"), ")"))]
#[command(about, long_about = None)]
pub struct Cli {
    /// Override config directory path
    #[arg(long, global = true, value_name = "PATH", value_parser = non_empty_path)]
    pub config: Option<std::path::PathBuf>,

    /// Run as a background daemon for this config directory instead of
    /// launching the TUI. Only takes effect when no subcommand is given;
    /// other commands route to an already-running daemon automatically and
    /// ignore this flag.
    #[arg(long, global = true)]
    pub headless: bool,

    /// Launch the TUI. This is what runs when no subcommand and no other mode
    /// is given; the flag names it explicitly. Ignored when a subcommand is
    /// given.
    #[arg(long, global = true, conflicts_with = "headless")]
    pub tui: bool,

    /// Open the window. Not listed in the help while the window is unfinished.
    /// Ignored when a subcommand is given.
    #[arg(long, global = true, hide = true, conflicts_with_all = ["headless", "tui"])]
    pub gui: bool,

    /// Enable verbose logging (TRACE level)
    #[arg(short, long, global = true)]
    pub verbose: bool,

    /// Subcommand to execute
    #[command(subcommand)]
    pub command: Option<Commands>,
}

/// An empty `--config` would make `paths::resolve` fail on an empty path, so it
/// is a usage error instead.
fn non_empty_path(value: &str) -> Result<std::path::PathBuf, String> {
    if value.is_empty() {
        Err("the config directory path must not be empty".to_string())
    } else {
        Ok(std::path::PathBuf::from(value))
    }
}

/// What `import config` and `test reset-config` do with the current default
/// folder. Parsed as text, not as a clap enum: a value other than these two is
/// invalid input (exit 3), not a usage error (exit 2).
pub const DEFAULT_FOLDER_KEEP: &str = "keep";
pub const DEFAULT_FOLDER_REPLACE: &str = "replace";

const DEFAULT_FOLDER_HELP: &str = "What to do with the current default folder: \"keep\" carries its entry (key and settings) into the new configuration, dropping a folder named \"default\" with another key and, when the new configuration has the same key, using the current settings; \"replace\" writes the new content as is, so the next start creates a new default folder under a new key and the queued downloads of the old one lose their folder. When the current config.toml does not load, \"keep\" behaves like \"replace\"";

/// CLI commands
#[derive(Subcommand, Debug)]
pub enum Commands {
    /// Add a new download
    Add {
        /// URL to download
        url: String,

        /// Folder ID to assign (defaults to the "default" folder when
        /// omitted). Create additional folders with `dwso folder create`.
        #[arg(long)]
        folder: Option<String>,

        /// Set the Referer header. Overrides any `Referer` header set via
        /// --header, regardless of the order the flags were given in.
        #[arg(long)]
        referrer: Option<RedactedArg>,

        /// Add a header as "Name: value" (repeatable). When the same name is
        /// given more than once, case-insensitively, the last value wins.
        #[arg(long = "header", value_name = "K:V")]
        header: Vec<HeaderArg>,

        /// Start the download right away instead of waiting on the folder's
        /// auto-start setting (requires a running daemon)
        #[arg(long)]
        immediate: bool,

        /// Print only the new task IDs, one per line
        #[arg(short = 'q', long, group = "add_output")]
        quiet: bool,

        /// Print the result as JSON
        #[arg(long, group = "add_output")]
        json: bool,

        /// Treat [n-m] in URLs literally instead of expanding it
        #[arg(long)]
        no_expand: bool,
    },

    /// List all downloads
    List {
        /// Output as JSON
        #[arg(long)]
        json: bool,

        /// Filter by status, comma-separated (pending,downloading,paused,completed,error,deleted)
        #[arg(long)]
        status: Option<String>,

        /// Filter by folder ID or display name
        #[arg(long)]
        folder: Option<String>,
    },

    /// Start a download
    Start {
        /// Download ID (UUID)
        id: String,

        /// Wait for the download to reach a final status before exiting,
        /// printing progress along the way. Like `wait`, the exit code
        /// reports the outcome, though this can never time out: 0
        /// completed, 2 removed, 6 failed, 7 paused. Without a running
        /// daemon, this process exits right after starting the download and
        /// would kill it immediately, so standalone `start` refuses to run
        /// without --wait and leaves the task untouched (exit code 5); pass
        /// --wait or run a daemon (`dwso --headless`).
        #[arg(long)]
        wait: bool,
    },

    /// Pause a download
    Pause {
        /// Download ID (UUID)
        id: String,
    },

    /// Remove a download
    Remove {
        /// Download ID (UUID)
        id: String,
    },

    /// Show download status
    Status {
        /// Download ID (UUID)
        id: String,

        /// Output as JSON
        #[arg(long)]
        json: bool,

        /// Show every header value, including credentials such as
        /// Authorization and Cookie
        #[arg(long)]
        show_secrets: bool,
    },

    /// Manage configuration
    Config {
        /// Configuration action
        #[command(subcommand)]
        action: ConfigAction,
    },

    /// Display application logs
    Logs {
        /// Follow log output (tail -f mode)
        #[arg(long, short)]
        follow: bool,

        /// Filter by log level (error, warn, info, debug, trace)
        #[arg(long)]
        level: Option<String>,

        /// Number of lines to show (default: 50)
        #[arg(long, short = 'n')]
        lines: Option<usize>,
    },

    /// Show download completion history
    History {
        /// Show only today's completions
        #[arg(long)]
        today: bool,

        /// Filter by folder ID
        #[arg(long)]
        folder: Option<String>,

        /// Output as JSON
        #[arg(long)]
        json: bool,
    },

    /// Show download statistics
    Stats {
        /// Filter by folder ID
        #[arg(long)]
        folder: Option<String>,

        /// Output as JSON
        #[arg(long)]
        json: bool,
    },

    /// Debug and diagnostic commands
    Debug {
        /// Debug action
        #[command(subcommand)]
        action: DebugAction,
    },

    /// Manage scripts
    Script {
        /// Script action
        #[command(subcommand)]
        action: ScriptAction,
    },

    /// Manage folders
    Folder {
        /// Folder action
        #[command(subcommand)]
        action: FolderAction,
    },

    /// Start all downloads
    ///
    /// Standalone `start-all` has no --wait to keep the process alive, so it
    /// refuses to run without a daemon and leaves every task untouched (exit
    /// code 5); run a daemon (`dwso --headless`) first.
    StartAll {
        /// Filter by folder ID
        #[arg(long)]
        folder: Option<String>,
    },

    /// Pause all downloads
    PauseAll {
        /// Filter by folder ID
        #[arg(long)]
        folder: Option<String>,
    },

    /// Wait for a download to reach a final status; the exit code reports it
    /// (0 completed, 2 removed, 6 failed, 7 paused, 8 timed out)
    Wait {
        /// Download ID (UUID)
        id: String,

        /// Give up waiting after this many seconds and exit with the timeout code
        #[arg(long)]
        timeout: Option<u64>,

        /// Print the result as JSON
        #[arg(long)]
        json: bool,
    },

    /// Clear downloads by status
    ///
    /// Refused while a daemon is running for this config directory; stop
    /// the daemon first (`dwso daemon stop`).
    Clear {
        /// Comma-separated status list (completed,error,paused,pending)
        #[arg(long)]
        status: String,

        /// Filter by folder ID
        #[arg(long)]
        folder: Option<String>,
    },

    /// Batch add downloads from file
    ///
    /// Refused while a daemon is running for this config directory.
    BatchAdd {
        /// File containing URLs (one per line)
        file: String,

        /// Folder ID to assign
        #[arg(long)]
        folder: Option<String>,

        /// Treat [n-m] in URLs literally instead of expanding it
        #[arg(long)]
        no_expand: bool,
    },

    /// Change a queued download's referrer/headers
    #[command(group(
        clap::ArgGroup::new("modify_edit").multiple(true).required(true)
    ))]
    Modify {
        /// Download ID (UUID)
        id: String,

        /// Set the Referer header. Overrides any `Referer` header set via
        /// --header, regardless of the order the flags were given in.
        #[arg(long, group = "modify_edit")]
        referrer: Option<RedactedArg>,

        /// Remove the Referer header
        #[arg(long, group = "modify_edit", conflicts_with = "referrer")]
        clear_referrer: bool,

        /// Add or replace a header as "Name: value" (repeatable,
        /// case-insensitive replace)
        #[arg(long = "header", value_name = "K:V", group = "modify_edit")]
        header: Vec<HeaderArg>,

        /// Remove a header by name, case-insensitive (repeatable); removals
        /// are applied last, after --referrer/--header/--clear-referrer
        #[arg(long = "remove-header", value_name = "K", group = "modify_edit")]
        remove_header: Vec<String>,
    },

    /// Set download priority
    ///
    /// Routed to a running daemon for this config directory, so it also
    /// works while one is running.
    Priority {
        /// Download ID (UUID)
        id: String,

        /// Priority value (0-255, higher = more priority)
        #[arg(long)]
        set: u8,
    },

    /// Move download in queue or to another folder
    ///
    /// Routed to a running daemon for this config directory, so it also
    /// works while one is running.
    Move {
        /// Download ID (UUID)
        id: String,

        // The four move operations are mutually exclusive; the `move_op` group
        // (ArgGroup, multiple = false by default) makes clap reject more than
        // one at parse time.
        /// Move to top of queue
        #[arg(long, group = "move_op")]
        to_top: bool,

        /// Move to bottom of queue
        #[arg(long, group = "move_op")]
        to_bottom: bool,

        /// Move before another download
        #[arg(long, group = "move_op")]
        before: Option<String>,

        /// Move to different folder
        #[arg(long, group = "move_op")]
        folder: Option<String>,
    },

    /// Export data
    Export {
        /// Export action
        #[command(subcommand)]
        action: ExportAction,
    },

    /// Import data
    Import {
        /// Import action
        #[command(subcommand)]
        action: ImportAction,
    },

    /// Test utilities
    Test {
        /// Test action
        #[command(subcommand)]
        action: TestAction,
    },

    /// Manage the Chrome Native Messaging bridge (Windows only)
    Bridge {
        /// Bridge action
        #[command(subcommand)]
        action: BridgeAction,
    },

    /// Control a running daemon for this config directory
    Daemon {
        /// Daemon action
        #[command(subcommand)]
        action: DaemonAction,
    },
}

/// Daemon control actions, sent over the control pipe.
#[derive(Subcommand, Debug)]
pub enum DaemonAction {
    /// Check whether a daemon is running for this config directory
    Ping,

    /// Show daemon status (pid, uptime, queue counts)
    Status {
        /// Output as JSON
        #[arg(long)]
        json: bool,
    },

    /// Ask a running daemon to shut down
    Stop,
}

/// Configuration actions
#[derive(Subcommand, Debug)]
pub enum ConfigAction {
    /// Get a configuration value
    Get {
        /// Configuration key (e.g., download.max_concurrent)
        key: String,
    },

    /// Set a configuration value
    ///
    /// Routed to a running daemon for this config directory, so it also
    /// works while one is running. Only a fixed set of dotted keys is
    /// settable this way (`config get` reports "Unknown configuration
    /// key" for anything else); some settings (e.g.
    /// `download.claim_wait_ms`) are edited by hand in the config file instead.
    Set {
        /// Configuration key (e.g., download.max_concurrent)
        key: String,

        /// Configuration value
        value: String,
    },

    /// Show all configuration
    Show {
        /// Output as JSON
        #[arg(long)]
        json: bool,
    },
}

/// Debug and diagnostic actions
#[derive(Subcommand, Debug)]
pub enum DebugAction {
    /// Show download manager internal state
    ManagerState {
        /// Output as JSON
        #[arg(long)]
        json: bool,
    },

    /// Show active folder and slot states
    FolderSlots {
        /// Output as JSON
        #[arg(long)]
        json: bool,
    },

    /// Show detailed task information
    Task {
        /// Download ID (UUID)
        id: String,

        /// Output as JSON
        #[arg(long)]
        json: bool,
    },

    /// Validate configuration
    ValidateConfig,

    /// Check queue integrity
    CheckQueue {
        /// Output as JSON
        #[arg(long)]
        json: bool,
    },
}

/// Script management actions
#[derive(Subcommand, Debug)]
pub enum ScriptAction {
    /// List all scripts
    List {
        /// Show only enabled scripts
        #[arg(long)]
        enabled_only: bool,

        /// Output as JSON
        #[arg(long)]
        json: bool,
    },

    /// Enable a script
    Enable {
        /// Script filename (e.g., twitter_referer.js)
        name: String,
    },

    /// Disable a script
    Disable {
        /// Script filename (e.g., twitter_referer.js)
        name: String,
    },

    /// Test a script (dry run)
    Test {
        /// Script filename to test
        name: String,

        /// Event to trigger (beforeRequest, headersReceived, completed,
        /// error, progress). Only "beforeRequest" runs the handler and
        /// shows the modified context; the others print a note that they
        /// are not yet supported for testing.
        #[arg(long)]
        event: String,

        /// URL for test context
        #[arg(long)]
        url: String,
    },

    /// Reload all scripts
    ///
    /// Runs against a daemon for this config directory when one is
    /// running (start one with `dwso --headless`); otherwise prints a
    /// notice that there is nothing to reload.
    Reload,
}

/// Folder management actions
#[derive(Subcommand, Debug)]
pub enum FolderAction {
    /// List all folders
    List {
        /// Output as JSON
        #[arg(long)]
        json: bool,
    },

    /// Create a new folder
    ///
    /// Refused while a daemon is running for this config directory.
    Create {
        /// Folder ID
        id: String,

        /// Save path for downloads
        #[arg(long)]
        path: String,

        /// Auto-start downloads
        #[arg(long)]
        auto_start: bool,
    },

    /// Show folder settings
    Show {
        /// Folder ID
        id: String,

        /// Output as JSON
        #[arg(long)]
        json: bool,
    },

    /// Update folder configuration
    ///
    /// Refused while a daemon is running for this config directory.
    Config {
        /// Folder ID
        id: String,

        /// Configuration key=value (e.g., max_concurrent=5)
        #[arg(long)]
        set: String,
    },

    /// Delete a folder and its downloads
    ///
    /// Files already saved stay on disk. Refused while a daemon is running
    /// for this config directory.
    Delete {
        /// Folder ID
        id: String,
    },
}

/// Export actions
#[derive(Subcommand, Debug)]
pub enum ExportAction {
    /// Export queue to file
    Queue {
        /// Output file path
        #[arg(long)]
        output: String,
    },

    /// Export configuration to file
    Config {
        /// Output file path
        #[arg(long)]
        output: String,
    },
}

/// Import actions
#[derive(Subcommand, Debug)]
pub enum ImportAction {
    /// Import queue from file
    ///
    /// Refused while a daemon is running for this config directory.
    Queue {
        /// Input file path
        #[arg(long)]
        input: String,
    },

    /// Import configuration from file
    ///
    /// Refused while a daemon is running for this config directory.
    Config {
        /// Input file path
        #[arg(long)]
        input: String,

        #[arg(long, value_name = "keep|replace", default_value = DEFAULT_FOLDER_KEEP, help = DEFAULT_FOLDER_HELP)]
        default_folder: String,
    },
}

/// Bridge management actions (Chrome Native Messaging host)
#[derive(Subcommand, Debug)]
pub enum BridgeAction {
    /// Install the Native Messaging host manifest and registry entry
    Install {
        /// Allowed Chrome extension IDs (repeatable). Each becomes
        /// `chrome-extension://<ID>/` in the manifest's `allowed_origins`.
        ///
        /// Required: without an ID the host would accept messages from any
        /// extension.
        #[arg(long = "extension-id", value_name = "ID", required = true)]
        extension_ids: Vec<String>,

        /// Override the path to dwso-bridge.exe.
        /// Defaults to `<dwso.exe directory>/dwso-bridge.exe`.
        #[arg(long, value_name = "PATH")]
        bridge_path: Option<std::path::PathBuf>,
    },

    /// Remove the Native Messaging host manifest and registry entry
    Uninstall,

    /// Show the currently installed bridge configuration
    Status,
}

/// Test utility actions
#[derive(Subcommand, Debug)]
pub enum TestAction {
    /// Generate test download tasks
    ///
    /// Refused while a daemon is running for this config directory.
    GenerateTasks {
        /// Number of tasks to generate
        #[arg(long)]
        count: usize,

        /// Folder ID for generated tasks
        #[arg(long)]
        folder: Option<String>,
    },

    /// Reset queue (delete all downloads)
    ///
    /// Refused while a daemon is running for this config directory.
    ResetQueue,

    /// Reset configuration to defaults
    ///
    /// Refused while a daemon is running for this config directory.
    ResetConfig {
        #[arg(long, value_name = "keep|replace", default_value = DEFAULT_FOLDER_KEEP, help = DEFAULT_FOLDER_HELP)]
        default_folder: String,
    },
}

/// Runs a command that no running host took over. The handlers that are still
/// to be written report that and fail.
pub async fn handle_command(command: Commands, core: crate::app::bootstrap::Core) -> i32 {
    let command = match handler_tasks::handle(command, &core).await {
        Ok(code) => return code,
        Err(command) => command,
    };
    match handler_misc::handle(command, &core).await {
        Ok(code) => code,
        Err(_) => {
            eprintln!("dwso: not implemented");
            error::ERROR
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use clap::CommandFactory;

    /// Per runnable command: its name, one invocation that parses, and one
    /// that is rejected as a usage error.
    const COMMAND_CASES: &[(&str, &str, &str)] = &[
        ("", "", "--no-such-flag"),
        ("add", "add https://example.com/f", "add"),
        (
            "list",
            "list --json --status paused --folder f",
            "list extra",
        ),
        ("start", "start abc --wait", "start"),
        ("pause", "pause abc", "pause"),
        ("remove", "remove abc", "remove"),
        ("status", "status abc --json --show-secrets", "status"),
        (
            "config get",
            "config get download.max_concurrent",
            "config get",
        ),
        (
            "config set",
            "config set download.max_concurrent 3",
            "config set k",
        ),
        ("config show", "config show --json", "config show extra"),
        ("logs", "logs --level info -n 20", "logs -n -1"),
        (
            "history",
            "history --today --folder f --json",
            "history extra",
        ),
        ("stats", "stats --folder f --json", "stats extra"),
        (
            "debug manager-state",
            "debug manager-state --json",
            "debug manager-state extra",
        ),
        (
            "debug folder-slots",
            "debug folder-slots --json",
            "debug folder-slots extra",
        ),
        ("debug task", "debug task abc --json", "debug task"),
        (
            "debug validate-config",
            "debug validate-config",
            "debug validate-config extra",
        ),
        (
            "debug check-queue",
            "debug check-queue --json",
            "debug check-queue extra",
        ),
        (
            "script list",
            "script list --enabled-only --json",
            "script list extra",
        ),
        ("script enable", "script enable a.js", "script enable"),
        ("script disable", "script disable a.js", "script disable"),
        (
            "script test",
            "script test a.js --event beforeRequest --url https://example.com",
            "script test a.js --event beforeRequest",
        ),
        ("script reload", "script reload", "script reload extra"),
        ("folder list", "folder list --json", "folder list extra"),
        (
            "folder create",
            "folder create f --path dl --auto-start",
            "folder create f",
        ),
        ("folder show", "folder show f --json", "folder show"),
        (
            "folder config",
            "folder config f --set max_concurrent=5",
            "folder config f",
        ),
        ("folder delete", "folder delete f", "folder delete"),
        ("start-all", "start-all --folder f", "start-all extra"),
        ("pause-all", "pause-all --folder f", "pause-all extra"),
        (
            "wait",
            "wait abc --timeout 5 --json",
            "wait abc --timeout -1",
        ),
        (
            "clear",
            "clear --status completed,error --folder f",
            "clear",
        ),
        (
            "batch-add",
            "batch-add urls.txt --folder f --no-expand",
            "batch-add",
        ),
        (
            "modify",
            "modify abc --header X-A:b --remove-header X-B",
            "modify abc",
        ),
        (
            "priority",
            "priority abc --set 255",
            "priority abc --set 256",
        ),
        ("move", "move abc --to-top", "move abc --to-top --to-bottom"),
        (
            "export queue",
            "export queue --output q.json",
            "export queue",
        ),
        (
            "export config",
            "export config --output c.toml",
            "export config",
        ),
        (
            "import queue",
            "import queue --input q.json",
            "import queue",
        ),
        (
            "import config",
            "import config --input c.toml --default-folder replace",
            "import config",
        ),
        (
            "test generate-tasks",
            "test generate-tasks --count 3 --folder f",
            "test generate-tasks --count x",
        ),
        (
            "test reset-queue",
            "test reset-queue",
            "test reset-queue extra",
        ),
        (
            "test reset-config",
            "test reset-config --default-folder keep",
            "test reset-config extra",
        ),
        (
            "bridge install",
            "bridge install --extension-id abc --extension-id def --bridge-path b.exe",
            "bridge install",
        ),
        (
            "bridge uninstall",
            "bridge uninstall",
            "bridge uninstall extra",
        ),
        ("bridge status", "bridge status", "bridge status extra"),
        ("daemon ping", "daemon ping", "daemon ping extra"),
        (
            "daemon status",
            "daemon status --json",
            "daemon status extra",
        ),
        ("daemon stop", "daemon stop", "daemon stop extra"),
    ];

    fn parse(args: &str) -> Result<Cli, clap::Error> {
        Cli::try_parse_from(std::iter::once("dwso").chain(args.split_whitespace()))
    }

    #[test]
    fn every_command_parses_a_valid_invocation_and_rejects_an_invalid_one() {
        for (name, valid, invalid) in COMMAND_CASES {
            if !valid.is_empty() {
                parse(valid).unwrap_or_else(|e| panic!("{name}: valid {valid:?}: {e}"));
            }
            let err = parse(invalid)
                .err()
                .unwrap_or_else(|| panic!("{name}: invalid {invalid:?} was accepted"));
            assert_eq!(err.exit_code(), error::USAGE, "{name}: {invalid:?}");
        }
    }

    /// Fails when a command is added to the tree without a case above.
    #[test]
    fn command_cases_cover_the_tree() {
        fn walk(cmd: &clap::Command, path: &str, out: &mut Vec<String>) {
            let subs: Vec<_> = cmd
                .get_subcommands()
                .filter(|c| c.get_name() != "help")
                .collect();
            if subs.is_empty() || path.is_empty() {
                out.push(path.to_string());
            }
            for sub in subs {
                let name = sub.get_name();
                let path = if path.is_empty() {
                    name.to_string()
                } else {
                    format!("{path} {name}")
                };
                walk(sub, &path, out);
            }
        }
        let mut names = Vec::new();
        walk(&Cli::command(), "", &mut names);
        for name in names {
            assert!(
                COMMAND_CASES.iter().any(|(case, ..)| *case == name),
                "command {name:?} has no case in COMMAND_CASES"
            );
        }
    }

    #[test]
    fn empty_config_path_is_a_usage_error() {
        let err = Cli::try_parse_from(["dwso", "--config", "", "list"]).unwrap_err();
        assert_eq!(err.exit_code(), error::USAGE);
        assert!(err.to_string().contains("must not be empty"), "{err}");
        // As a global flag it is checked after the subcommand too.
        assert!(Cli::try_parse_from(["dwso", "list", "--config", ""]).is_err());
        let ok = Cli::try_parse_from(["dwso", "--config", "dir", "list"]).unwrap();
        assert_eq!(ok.config.as_deref(), Some(std::path::Path::new("dir")));
    }

    #[test]
    fn global_flags_work_before_and_after_the_subcommand() {
        let cli = parse("-v --headless").unwrap();
        assert!(cli.verbose && cli.headless && cli.command.is_none());
        let cli = parse("list -v").unwrap();
        assert!(cli.verbose && matches!(cli.command, Some(Commands::List { .. })));
    }

    #[test]
    fn version_text_has_the_version_and_the_build_hash() {
        let err = parse("--version").unwrap_err();
        assert_eq!(err.exit_code(), error::SUCCESS);
        assert_eq!(
            err.to_string().trim_end(),
            format!("dwso {} ({})", env!("CARGO_PKG_VERSION"), env!("GIT_HASH"))
        );
    }

    #[test]
    fn default_folder_defaults_to_keep_and_takes_any_text() {
        let Some(Commands::Import {
            action: ImportAction::Config { default_folder, .. },
        }) = parse("import config --input c.toml").unwrap().command
        else {
            panic!("not import config");
        };
        assert_eq!(default_folder, DEFAULT_FOLDER_KEEP);
        // A bad value is invalid input (exit 3) for the handler to report.
        assert!(parse("test reset-config --default-folder nonsense").is_ok());
    }

    #[test]
    fn conflicting_flags_are_usage_errors() {
        for args in [
            "add https://example.com/f -q --json",
            "modify abc --referrer x --clear-referrer",
            "move abc --to-top --folder f",
        ] {
            assert!(parse(args).is_err(), "{args}");
        }
    }

    // `-v` logs the parsed `Cli` with `{:?}`; a secret passed via
    // `--header`/`--referrer` must never reach that line.
    #[test]
    fn debug_format_redacts_header_and_referrer_values() {
        let cli = Cli::parse_from([
            "dwso",
            "add",
            "https://example.com/f",
            "--header",
            "Cookie: sid=SECRET",
            "--referrer",
            "https://example.org/SECRET-PATH",
        ]);
        let formatted = format!("{cli:?}");
        assert!(!formatted.contains("SECRET"), "formatted: {formatted}");
        // The header name is still visible; only the value is hidden.
        assert!(formatted.contains("Cookie"), "formatted: {formatted}");
    }
}
