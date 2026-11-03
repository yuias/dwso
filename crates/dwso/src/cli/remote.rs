//! CLI routing: decides whether a command runs on the host that owns the config
//! directory (over the control pipe) or in this process, and prints the host's
//! reply the way the standalone handler would.
//!
//! [`classify`] is the only place that assigns a [`RemoteClass`] to a command;
//! its match has no wildcard arm, so a new subcommand forces a decision. A
//! command that needs the pipe probes it once, before anything is loaded: a
//! running host takes the command or refuses it, no host leaves it to the
//! standalone handler, and an unusable pipe is an error, never a fallback.

use super::error::{self, CliError, exit_code_for, exit_code_for_wait};
use super::handler_tasks::{
    header_from_arg, message_of, move_op_from_args, parse_status_arg, parse_task_id, unexpected,
};
use super::output;
use super::{
    BridgeAction, Commands, ConfigAction, DaemonAction, DebugAction, ExportAction, FolderAction,
    ImportAction, ScriptAction, TestAction,
};
use crate::ipc::client::{self, DaemonProbe};
use crate::ipc::protocol::{ControlRequest, ControlResponse, DaemonStatus, HeaderEdit, pipe_name};
use crate::paths::ConfigDir;
use std::time::{Duration, Instant};
use uuid::Uuid;

/// How long a routed request waits for the reply.
const REQUEST_TIMEOUT: Duration = Duration::from_secs(30);
/// Added to `wait`'s own timeout on the client side, so the host's timeout
/// reply arrives before the client gives up on the round trip.
const WAIT_EXTRA_TIMEOUT: Duration = Duration::from_secs(10);
/// How long `daemon stop` polls for the host to release the pipe.
const STOP_POLL_BUDGET: Duration = Duration::from_secs(10);
const STOP_POLL_INTERVAL: Duration = Duration::from_millis(200);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RemoteClass {
    /// Goes through the host when one is running, runs standalone otherwise.
    Routed,
    /// Never probes and always runs standalone: it only reads state that a host
    /// does not own exclusively (logs, history, the config file, export files).
    ReadOnly,
    /// Only meaningful against a host.
    RequiresDaemon,
    /// Would race the host's own writes to the queue or the config if it ran
    /// standalone next to it, and is not routed: refused while a host runs.
    RefuseWhileRunning,
}

/// Exhaustive; no wildcard arm.
pub fn classify(cmd: &Commands) -> RemoteClass {
    match cmd {
        Commands::Add { .. }
        | Commands::List { .. }
        | Commands::Start { .. }
        | Commands::Pause { .. }
        | Commands::Remove { .. }
        | Commands::Status { .. }
        | Commands::StartAll { .. }
        | Commands::PauseAll { .. }
        | Commands::Modify { .. }
        | Commands::Priority { .. }
        | Commands::Move { .. }
        // Standalone `wait` exists (it reports a task that is already final and
        // exits 5 otherwise), so it falls back instead of needing a host.
        | Commands::Wait { .. } => RemoteClass::Routed,

        Commands::Config { action } => match action {
            ConfigAction::Get { .. } | ConfigAction::Show { .. } => RemoteClass::ReadOnly,
            ConfigAction::Set { .. } => RemoteClass::Routed,
        },
        Commands::Logs { .. } | Commands::History { .. } | Commands::Stats { .. } => {
            RemoteClass::ReadOnly
        }
        Commands::Debug { action } => match action {
            DebugAction::ManagerState { .. }
            | DebugAction::FolderSlots { .. }
            | DebugAction::Task { .. }
            | DebugAction::ValidateConfig
            | DebugAction::CheckQueue { .. } => RemoteClass::ReadOnly,
        },
        Commands::Script { action } => match action {
            ScriptAction::List { .. } | ScriptAction::Test { .. } => RemoteClass::ReadOnly,
            ScriptAction::Reload
            | ScriptAction::Enable { .. }
            | ScriptAction::Disable { .. } => RemoteClass::Routed,
        },
        Commands::Folder { action } => match action {
            FolderAction::List { .. } | FolderAction::Show { .. } => RemoteClass::ReadOnly,
            FolderAction::Create { .. }
            | FolderAction::Config { .. }
            | FolderAction::Delete { .. } => RemoteClass::RefuseWhileRunning,
        },
        Commands::Clear { .. } | Commands::BatchAdd { .. } => RemoteClass::RefuseWhileRunning,
        Commands::Export { action } => match action {
            ExportAction::Queue { .. } | ExportAction::Config { .. } => RemoteClass::ReadOnly,
        },
        Commands::Import { action } => match action {
            ImportAction::Queue { .. } | ImportAction::Config { .. } => {
                RemoteClass::RefuseWhileRunning
            }
        },
        Commands::Test { action } => match action {
            TestAction::GenerateTasks { .. }
            | TestAction::ResetQueue
            | TestAction::ResetConfig { .. } => RemoteClass::RefuseWhileRunning,
        },
        Commands::Bridge { action } => match action {
            BridgeAction::Install { .. } | BridgeAction::Uninstall | BridgeAction::Status => {
                RemoteClass::ReadOnly
            }
        },
        Commands::Daemon { action } => match action {
            DaemonAction::Ping | DaemonAction::Status { .. } | DaemonAction::Stop => {
                RemoteClass::RequiresDaemon
            }
        },
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RouteDecision {
    /// A host answered the command, or it was refused: exit with this code.
    Handled(i32),
    /// No host is in the way; run the standalone handler.
    Standalone,
}

/// Routes one command. A read-only command never probes. Any other command
/// probes the pipe once: a host that answers takes the command (or refuses it),
/// no host means standalone (`daemon` commands have no standalone form and exit
/// 5), and a pipe that exists but does not answer exits 5 instead of falling
/// back, since a standalone write could race a host that is starting up or
/// shutting down.
///
/// A host may start between the probe and a standalone write; closing that
/// window would need a lock shared with the host, which is not worth it for a
/// command-line tool.
pub async fn route(cmd: &Commands, dir: &ConfigDir, pipe_env: Option<&str>) -> RouteDecision {
    let class = classify(cmd);
    if class == RemoteClass::ReadOnly {
        return RouteDecision::Standalone;
    }
    let pipe = match pipe_name(dir, pipe_env) {
        Ok(pipe) => pipe,
        Err(e) => {
            eprintln!("Error: daemon unreachable: {e}");
            return RouteDecision::Handled(error::HOST_UNREACHABLE);
        }
    };

    match client::probe(&pipe).await {
        DaemonProbe::Unreachable(detail) => {
            eprintln!("Error: daemon unreachable: {detail}");
            RouteDecision::Handled(error::HOST_UNREACHABLE)
        }
        DaemonProbe::NotRunning if class == RemoteClass::RequiresDaemon => {
            eprintln!("Error: dwso is not running");
            RouteDecision::Handled(error::HOST_UNREACHABLE)
        }
        DaemonProbe::NotRunning => RouteDecision::Standalone,
        DaemonProbe::Running { pid, .. } if class == RemoteClass::RefuseWhileRunning => {
            eprintln!(
                "Error: dwso is running (pid {pid}) for this config directory; stop it first with `dwso daemon stop`"
            );
            RouteDecision::Handled(error::ALREADY_RUNNING)
        }
        DaemonProbe::Running { .. } => {
            let code = send_and_render(cmd, &pipe).await.unwrap_or_else(|e| {
                eprintln!("Error: {}", e.message);
                e.code
            });
            RouteDecision::Handled(code)
        }
    }
}

/// Sends one request. An error reply keeps its own exit code; a transport
/// failure (including a failed owner check) means the host is required but
/// unreachable.
async fn call(
    pipe: &str,
    req: ControlRequest,
    timeout: Option<Duration>,
) -> Result<ControlResponse, CliError> {
    match client::send(pipe, &req, timeout).await {
        Ok(ControlResponse::Error { code, message }) => {
            Err(CliError::new(exit_code_for(code), message))
        }
        Ok(resp) => Ok(resp),
        Err(e) => Err(CliError::new(error::HOST_UNREACHABLE, format!("{e:#}"))),
    }
}

/// Sends a request whose `ok` message is the whole output.
async fn call_ok(pipe: &str, req: ControlRequest) -> Result<i32, CliError> {
    let message = message_of(call(pipe, req, Some(REQUEST_TIMEOUT)).await?)?;
    println!("{message}");
    Ok(error::SUCCESS)
}

/// Sends the request that `cmd` maps to and prints the reply. Only reached once
/// a probe found a host.
async fn send_and_render(cmd: &Commands, pipe: &str) -> Result<i32, CliError> {
    match cmd {
        Commands::Add {
            url,
            folder,
            referrer,
            header,
            immediate,
            quiet,
            json,
            no_expand,
        } => {
            let headers = header
                .iter()
                .map(header_from_arg)
                .collect::<Result<Vec<_>, _>>()?;
            // The URL travels unexpanded: the host expands ranges itself, so one
            // request can still report a result per URL.
            let req = ControlRequest::Add {
                url: url.clone(),
                folder: folder.clone(),
                referrer: referrer.as_ref().map(|r| r.0.clone()),
                headers,
                immediate: *immediate,
                no_expand: *no_expand,
            };
            match call(pipe, req, Some(REQUEST_TIMEOUT)).await? {
                ControlResponse::Added { added, skipped } => {
                    Ok(output::render_added(&added, &skipped, *quiet, *json))
                }
                other => Err(unexpected(other)),
            }
        }
        Commands::List {
            json,
            status,
            folder,
        } => {
            let statuses = parse_status_arg(status.as_deref())
                .map_err(|e| CliError::invalid_input(e.to_string()))?;
            let req = ControlRequest::List {
                statuses,
                folder: folder.clone(),
            };
            match call(pipe, req, Some(REQUEST_TIMEOUT)).await? {
                ControlResponse::Tasks { tasks } => {
                    output::render_tasks(tasks, *json);
                    Ok(error::SUCCESS)
                }
                other => Err(unexpected(other)),
            }
        }
        Commands::Status {
            id,
            json,
            show_secrets,
        } => {
            let id = parse_task_id(id)?;
            match call(pipe, ControlRequest::Get { id }, Some(REQUEST_TIMEOUT)).await? {
                ControlResponse::Task { task, in_history } => {
                    output::render_task(task, in_history, *json, *show_secrets);
                    Ok(error::SUCCESS)
                }
                other => Err(unexpected(other)),
            }
        }
        Commands::Start { id, wait } => {
            let id = parse_task_id(id)?;
            call_ok(pipe, ControlRequest::Start { id }).await?;
            if *wait {
                // `start --wait` has no `--timeout`: it waits without a limit.
                send_wait(pipe, id, None, false).await
            } else {
                Ok(error::SUCCESS)
            }
        }
        Commands::Wait { id, timeout, json } => {
            send_wait(pipe, parse_task_id(id)?, *timeout, *json).await
        }
        Commands::Pause { id } => {
            call_ok(
                pipe,
                ControlRequest::Pause {
                    id: parse_task_id(id)?,
                },
            )
            .await
        }
        Commands::Remove { id } => {
            call_ok(
                pipe,
                ControlRequest::Remove {
                    id: parse_task_id(id)?,
                },
            )
            .await
        }
        Commands::StartAll { folder } => {
            call_ok(
                pipe,
                ControlRequest::StartAll {
                    folder: folder.clone(),
                },
            )
            .await
        }
        Commands::PauseAll { folder } => {
            call_ok(
                pipe,
                ControlRequest::PauseAll {
                    folder: folder.clone(),
                },
            )
            .await
        }
        Commands::Modify {
            id,
            referrer,
            clear_referrer,
            header,
            remove_header,
        } => {
            let id = parse_task_id(id)?;
            let edit = HeaderEdit {
                referrer: referrer.as_ref().map(|r| r.0.clone()),
                clear_referrer: *clear_referrer,
                set_headers: header
                    .iter()
                    .map(header_from_arg)
                    .collect::<Result<Vec<_>, _>>()?,
                remove_headers: remove_header.clone(),
            };
            match call(
                pipe,
                ControlRequest::Modify { id, edit },
                Some(REQUEST_TIMEOUT),
            )
            .await?
            {
                ControlResponse::Task { task, .. } => {
                    output::render_modified(task);
                    Ok(error::SUCCESS)
                }
                other => Err(unexpected(other)),
            }
        }
        Commands::Priority { id, set } => {
            call_ok(
                pipe,
                ControlRequest::Priority {
                    id: parse_task_id(id)?,
                    priority: i32::from(*set),
                },
            )
            .await
        }
        Commands::Move {
            id,
            to_top,
            to_bottom,
            before,
            folder,
        } => {
            let id = parse_task_id(id)?;
            let op = move_op_from_args(*to_top, *to_bottom, before.as_deref(), folder.as_deref())?;
            call_ok(pipe, ControlRequest::Move { id, op }).await
        }
        Commands::Config {
            action: ConfigAction::Set { key, value },
        } => {
            call_ok(
                pipe,
                ControlRequest::ConfigSet {
                    key: key.clone(),
                    value: value.clone(),
                },
            )
            .await
        }
        Commands::Script {
            action: ScriptAction::Reload,
        } => call_ok(pipe, ControlRequest::ReloadScripts).await,
        Commands::Script {
            action: ScriptAction::Enable { name },
        } => {
            call_ok(
                pipe,
                ControlRequest::SetScriptEnabled {
                    name: name.clone(),
                    enabled: true,
                },
            )
            .await
        }
        Commands::Script {
            action: ScriptAction::Disable { name },
        } => {
            call_ok(
                pipe,
                ControlRequest::SetScriptEnabled {
                    name: name.clone(),
                    enabled: false,
                },
            )
            .await
        }
        Commands::Daemon {
            action: DaemonAction::Ping,
        } => match call(pipe, ControlRequest::Ping, Some(REQUEST_TIMEOUT)).await? {
            ControlResponse::Pong { protocol, pid, .. } => {
                println!("dwso daemon running (pid {pid}, protocol {protocol})");
                Ok(error::SUCCESS)
            }
            other => Err(unexpected(other)),
        },
        Commands::Daemon {
            action: DaemonAction::Status { json },
        } => match call(pipe, ControlRequest::Status, Some(REQUEST_TIMEOUT)).await? {
            ControlResponse::Status { status } => {
                print_daemon_status(&status, *json);
                Ok(error::SUCCESS)
            }
            other => Err(unexpected(other)),
        },
        Commands::Daemon {
            action: DaemonAction::Stop,
        } => stop_daemon(pipe).await,
        _ => Err(CliError::new(
            error::ERROR,
            "this command is not routed to the daemon",
        )),
    }
}

/// Sends a `wait` request. `timeout_secs` is the host-side limit; the client
/// allows a little longer so the host's `timeout` reply can arrive, and waits
/// without a limit when there is none.
async fn send_wait(
    pipe: &str,
    id: Uuid,
    timeout_secs: Option<u64>,
    json: bool,
) -> Result<i32, CliError> {
    let client_timeout =
        timeout_secs.map(|secs| Duration::from_secs(secs).saturating_add(WAIT_EXTRA_TIMEOUT));
    let req = ControlRequest::Wait { id, timeout_secs };
    match call(pipe, req, client_timeout).await? {
        ControlResponse::Waited { outcome, task } => {
            output::render_waited(outcome, task, json);
            Ok(exit_code_for_wait(outcome))
        }
        other => Err(unexpected(other)),
    }
}

/// `daemon stop`: sends `shutdown`, then polls until the pipe is gone. The host
/// answers before it stops, so a probe right after the reply can still find it.
async fn stop_daemon(pipe: &str) -> Result<i32, CliError> {
    let deadline = Instant::now() + STOP_POLL_BUDGET;

    match call(pipe, ControlRequest::Shutdown, Some(REQUEST_TIMEOUT)).await {
        Ok(resp) => {
            message_of(resp)?;
        }
        Err(e) => {
            // A racing second `daemon stop` can find the host gone before it
            // answers; one more probe tells that apart from a real failure.
            if matches!(client::probe(pipe).await, DaemonProbe::NotRunning) {
                println!("dwso daemon stopped");
                return Ok(error::SUCCESS);
            }
            return Err(e);
        }
    }

    loop {
        let remaining = deadline.saturating_duration_since(Instant::now());
        // A probe that outlasts the budget counts as "still running".
        let probe = tokio::time::timeout(remaining, client::probe(pipe)).await;
        if matches!(probe, Ok(DaemonProbe::NotRunning)) {
            println!("dwso daemon stopped");
            return Ok(error::SUCCESS);
        }
        if Instant::now() >= deadline {
            return Err(CliError::new(
                error::TIMEOUT,
                "timed out waiting for the daemon to stop",
            ));
        }
        tokio::time::sleep(STOP_POLL_INTERVAL).await;
    }
}

fn print_daemon_status(status: &DaemonStatus, json: bool) {
    if json {
        match serde_json::to_string_pretty(status) {
            Ok(s) => println!("{s}"),
            Err(e) => eprintln!("failed to format daemon status: {e}"),
        }
        return;
    }
    println!("pid: {}", status.pid);
    println!("version: {}", status.version);
    println!("protocol: {}", status.protocol);
    println!("uptime_secs: {}", status.uptime_secs);
    println!("pipe: {}", status.pipe_name);
    println!("config_dir: {}", status.config_dir);
    println!("scripts_active: {}", status.scripts_active);
    println!("pending: {}", status.pending);
    println!("downloading: {}", status.downloading);
    println!("paused: {}", status.paused);
    println!("error: {}", status.error);
    println!("history: {}", status.history);
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::paths::{Lookup, resolve};
    use tempfile::TempDir;

    fn list() -> Commands {
        Commands::List {
            json: false,
            status: None,
            folder: None,
        }
    }

    fn env() -> (TempDir, ConfigDir) {
        let tmp = TempDir::new().unwrap();
        let dir = resolve(&Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        })
        .unwrap();
        (tmp, dir)
    }

    fn unique_pipe() -> String {
        format!(r"\\.\pipe\dwso-test-{}", Uuid::new_v4())
    }

    #[test]
    fn classify_smoke() {
        assert_eq!(classify(&list()), RemoteClass::Routed);
        assert_eq!(
            classify(&Commands::Logs {
                follow: false,
                level: None,
                lines: None
            }),
            RemoteClass::ReadOnly
        );
        assert_eq!(
            classify(&Commands::Clear {
                status: "completed".to_string(),
                folder: None
            }),
            RemoteClass::RefuseWhileRunning
        );
        assert_eq!(
            classify(&Commands::Daemon {
                action: DaemonAction::Ping
            }),
            RemoteClass::RequiresDaemon
        );
        assert_eq!(
            classify(&Commands::Add {
                url: "https://example.com".to_string(),
                folder: None,
                referrer: None,
                header: vec![],
                immediate: false,
                quiet: false,
                json: false,
                no_expand: false,
            }),
            RemoteClass::Routed
        );
        for wait in [false, true] {
            assert_eq!(
                classify(&Commands::Start {
                    id: "x".to_string(),
                    wait
                }),
                RemoteClass::Routed
            );
        }
        // Standalone `wait` exists, so it needs no host.
        assert_eq!(
            classify(&Commands::Wait {
                id: "x".to_string(),
                timeout: None,
                json: false
            }),
            RemoteClass::Routed
        );
        assert_eq!(
            classify(&Commands::Priority {
                id: "x".to_string(),
                set: 5
            }),
            RemoteClass::Routed
        );
        assert_eq!(
            classify(&Commands::Move {
                id: "x".to_string(),
                to_top: true,
                to_bottom: false,
                before: None,
                folder: None,
            }),
            RemoteClass::Routed
        );
        assert_eq!(
            classify(&Commands::Config {
                action: ConfigAction::Set {
                    key: "download.max_concurrent".to_string(),
                    value: "3".to_string(),
                },
            }),
            RemoteClass::Routed
        );
        assert_eq!(
            classify(&Commands::Config {
                action: ConfigAction::Get {
                    key: "download.max_concurrent".to_string(),
                },
            }),
            RemoteClass::ReadOnly
        );
        assert_eq!(
            classify(&Commands::Bridge {
                action: BridgeAction::Status
            }),
            RemoteClass::ReadOnly
        );
    }

    #[tokio::test]
    async fn without_a_host_routed_commands_run_standalone_and_daemon_commands_exit_5() {
        let (_tmp, dir) = env();
        let pipe = unique_pipe();

        assert_eq!(
            route(&list(), &dir, Some(&pipe)).await,
            RouteDecision::Standalone
        );
        let clear = Commands::Clear {
            status: "completed".to_string(),
            folder: None,
        };
        assert_eq!(
            route(&clear, &dir, Some(&pipe)).await,
            RouteDecision::Standalone
        );
        let stop = Commands::Daemon {
            action: DaemonAction::Stop,
        };
        assert_eq!(
            route(&stop, &dir, Some(&pipe)).await,
            RouteDecision::Handled(error::HOST_UNREACHABLE)
        );
    }

    #[tokio::test]
    async fn an_invalid_pipe_name_blocks_routed_commands_but_not_read_only_ones() {
        let (_tmp, dir) = env();

        assert_eq!(
            route(&list(), &dir, Some("not-a-pipe-name")).await,
            RouteDecision::Handled(error::HOST_UNREACHABLE)
        );
        let show = Commands::Config {
            action: ConfigAction::Show { json: false },
        };
        assert_eq!(
            route(&show, &dir, Some("not-a-pipe-name")).await,
            RouteDecision::Standalone
        );
    }
}
