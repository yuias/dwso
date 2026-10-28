use super::{DownloadEvent, DownloadManager};
use crate::app::config::Config;
use crate::app::settings;
use crate::download::completion_log;
use crate::download::folder_queue::FolderQueue;
use crate::download::http_client::HttpClient;
use crate::download::task::{DownloadStatus, DownloadTask};
use crate::file::metadata::apply_last_modified;
use crate::file::naming::sanitize_filename;
use crate::script::executor::ScriptRequest;
use crate::script::loader::effective_script_files;
use crate::script::sender::send_script_request;
use anyhow::Result;
use std::collections::HashMap;
use std::sync::{Arc, mpsc};

/// Target name for a completion script's `newFilename`, or `None` when the
/// rename must not happen: the user chose the name when adding, and that
/// choice wins over a script. Scripts are untrusted, so the result is
/// sanitized to a bare file name that cannot escape the download directory.
fn script_rename_target(task: &DownloadTask, new_name: &str) -> Option<String> {
    if task.user_filename.is_some() {
        return None;
    }
    let safe_name = sanitize_filename(new_name);
    (!safe_name.is_empty()).then_some(safe_name)
}

impl DownloadManager {
    /// Request headers for `task`: its user agent, the policy Referer, and its
    /// own headers.
    fn request_headers(
        task: &DownloadTask,
        policy_referer: Option<&str>,
    ) -> Result<reqwest::header::HeaderMap> {
        let custom: HashMap<String, String> = task.headers.clone().into_iter().collect();
        HttpClient::build_headers(task.user_agent.as_deref(), policy_referer, &custom)
    }

    /// Encode Basic authentication credentials
    fn encode_basic_auth(username: &str, password: &str) -> String {
        use base64::{Engine as _, engine::general_purpose::STANDARD};
        let credentials = format!("{}:{}", username, password);
        format!("Basic {}", STANDARD.encode(credentials.as_bytes()))
    }

    pub(super) async fn download_task(
        &self,
        mut task: DownloadTask,
        http_client: &HttpClient,
        queue: FolderQueue,
        script_sender: Option<mpsc::Sender<ScriptRequest>>,
        config: Arc<tokio::sync::RwLock<Config>>,
        is_resuming: bool,
    ) -> Result<DownloadTask> {
        let event_tx = self.event_tx.clone();
        // Effective script files (application + folder override) and the
        // resolved settings, read once under one lock.
        let (effective_script_files, resolved) = {
            let cfg = config.read().await;
            (
                effective_script_files(&cfg, &task.folder_id),
                settings::resolve(&cfg, &task.folder_id, &task),
            )
        };

        // Referer from the resolved policy (folder > app), unless the task
        // already carries a Referer header.
        let policy_referer = resolved.policy_referer(&task.headers, &task.url);

        // Build headers
        let headers = Self::request_headers(&task, policy_referer.as_deref())?;

        // Get download info. Always resolved from `task.url` (the original
        // URL), never a cached redirect target, so an expired signed URL
        // (e.g. a time-limited CDN link behind a 302) is re-resolved on every
        // attempt instead of being reused past its expiry.
        let mut info = http_client.get_info(&task.url, &headers).await?;

        // Snapshot the values this task resumed with (if any) before they are
        // overwritten below, so a resume can tell whether the resource changed
        // since the attempt that produced the on-disk partial file.
        let previous_etag = task.etag.clone();
        let previous_last_modified = task.last_modified.clone();
        let previous_size = task.size;

        // Update task with server info
        task.size = info.size;
        task.resume_supported = info.resume_supported;
        task.etag = info.etag.clone();
        task.last_modified = info.last_modified.clone();
        task.last_status_code = Some(info.status);

        // Log server info
        let size_str = info
            .size
            .map(|s| format!("{} bytes", s))
            .unwrap_or("unknown".to_string());
        task.log_info(format!(
            "Server info: size={}, resume={}",
            size_str, info.resume_supported
        ));

        // Use filename from Content-Disposition if available (highest
        // priority) -- but only on a non-resuming attempt. Resuming keeps
        // whatever filename is already stored: it may carry a unique-name
        // suffix from an earlier attempt's dedup (see below), and
        // re-deriving it from the server/redirect here on every attempt
        // would silently discard that dedup and point the resume at an
        // unrelated file that happens to have the original name.
        if !is_resuming {
            if let Some(ref user_filename) = task.user_filename {
                // Re-based on every fresh start: the stored `filename` may
                // carry a dedupe suffix that was only valid in a directory
                // the task has since left. Sanitized here as well because a
                // queue.json can hold any value, and the name is joined onto
                // the save directory.
                task.filename = sanitize_filename(user_filename);
                task.log_info(format!("Filename chosen by user: {}", task.filename));
            } else if let Some(server_filename) = info.filename {
                task.filename = sanitize_filename(&server_filename);
                task.log_info(format!("Filename from server: {}", task.filename));
            } else if let Some(ref final_url) = info.final_url {
                // Fallback: extract filename from redirect destination URL
                if final_url != &task.url {
                    let redirect_filename = final_url
                        .rsplit('/')
                        .next()
                        .unwrap_or("")
                        .split('?')
                        .next()
                        .unwrap_or("");
                    if !redirect_filename.is_empty() {
                        let sanitized = sanitize_filename(redirect_filename);
                        task.log_info(format!(
                            "Filename from redirect: {} -> {}",
                            task.filename, sanitized
                        ));
                        task.filename = sanitized;
                    }
                }
            }
        }

        queue.update(task.clone()).await;

        // Hook Point: authRequired - Handle authentication if needed
        if info.auth_required {
            task.log_info(format!(
                "Authentication required (HTTP {}): realm={}",
                info.status,
                info.auth_realm.as_deref().unwrap_or("unknown")
            ));

            if let Some(ref sender) = script_sender {
                // Trust boundary note: scripts loaded from the user-controlled
                // scripts directory (see ScriptLoader, which skips symlinks and
                // caps size) may supply credentials for a download. We never
                // surface *existing* credentials to scripts — username/password
                // are sent as None — so a script can only inject, not read,
                // credentials. Gating injection per-script would require a
                // permissions config; deferred intentionally.
                let ctx = crate::script::events::AuthRequiredContext {
                    url: task.url.clone(),
                    realm: info.auth_realm.clone(),
                    username: None,
                    password: None,
                };

                let effective_files = effective_script_files.clone();

                // Send request and await response
                match send_script_request(sender, move |response_tx| ScriptRequest::AuthRequired {
                    ctx,
                    effective_script_files: effective_files,
                    response: response_tx,
                })
                .await
                {
                    Ok((modified_ctx, Ok(()))) => {
                        // Check if script provided credentials
                        if let (Some(username), Some(password)) =
                            (modified_ctx.username, modified_ctx.password)
                        {
                            // Encode and add Authorization header
                            let auth_header = Self::encode_basic_auth(&username, &password);
                            task.headers
                                .insert("Authorization".to_string(), auth_header);
                            task.log_info(
                                "Authentication credentials provided by script".to_string(),
                            );

                            // Retry get_info with auth
                            let headers = Self::request_headers(&task, policy_referer.as_deref())?;

                            let retry_info = http_client.get_info(&task.url, &headers).await?;

                            if retry_info.auth_required {
                                task.log_error(
                                    "Authentication failed (credentials rejected)".to_string(),
                                );
                                return Err(anyhow::anyhow!(
                                    "Authentication failed: Invalid credentials"
                                ));
                            }

                            // Success! Update task with new info
                            task.size = retry_info.size;
                            task.resume_supported = retry_info.resume_supported;
                            task.etag = retry_info.etag.clone();
                            task.last_modified = retry_info.last_modified.clone();
                            task.last_status_code = Some(retry_info.status);
                            task.log_info("Authentication successful".to_string());

                            // Update info for downstream code
                            info = retry_info;
                        } else {
                            task.log_warn(
                                "authRequired hook executed but no credentials provided"
                                    .to_string(),
                            );
                            return Err(anyhow::anyhow!(
                                "Authentication required (HTTP {}) but no credentials provided",
                                info.status
                            ));
                        }
                    }
                    Ok((_, Err(e))) => {
                        tracing::error!("authRequired hook error: {}", e);
                        return Err(anyhow::anyhow!("authRequired hook failed: {}", e));
                    }
                    Err(e) => {
                        tracing::error!("authRequired error: {}", e);
                        return Err(anyhow::anyhow!("authRequired error: {}", e));
                    }
                }
            } else {
                // No script sender - cannot handle auth
                task.log_error("Authentication required but scripting is disabled".to_string());
                return Err(anyhow::anyhow!(
                    "Authentication required (HTTP {}) but scripting is disabled",
                    info.status
                ));
            }

            queue.update(task.clone()).await;
        }

        // Hook Point 2: headersReceived - Inspect server response
        if let Some(ref sender) = script_sender {
            let ctx = crate::script::events::HeadersReceivedContext {
                url: task.url.clone(),
                status: info.status,
                headers: info.headers.clone(),
                content_length: info.size,
                etag: info.etag.clone(),
                last_modified: info.last_modified.clone(),
                content_type: info.content_type.clone(),
            };

            let effective_files = effective_script_files.clone();

            // Send request and await response
            match send_script_request(sender, move |response_tx| ScriptRequest::HeadersReceived {
                ctx,
                effective_script_files: effective_files,
                response: response_tx,
            })
            .await
            {
                Ok(Ok(())) => {
                    task.log_info("headersReceived hook executed".to_string());
                }
                Ok(Err(e)) => {
                    tracing::error!("headersReceived hook error: {}", e);
                }
                Err(e) => {
                    tracing::error!("headersReceived error: {}", e);
                }
            }
        }

        // Resolve settings (applies auto-date directory, etc.). The task may have
        // changed since the first resolve, so this one runs again.
        let resolved_save_path = {
            let cfg = config.read().await;
            settings::resolve(&cfg, &task.folder_id, &task).save_path
        };
        // Ensure directory exists (handles auto-date subdirectories)
        tokio::fs::create_dir_all(&resolved_save_path).await?;

        // A resume is only valid if the resource on the server is still the
        // one the on-disk partial file came from. Compare against the values
        // this task carried into this attempt (captured above, before they
        // were overwritten by the fresh `get_info` response): prefer etag,
        // fall back to size + last-modified when the server sends no etag.
        // With nothing to compare against (first ever attempt), treat it as
        // unchanged.
        let resource_changed = is_resuming
            && match &previous_etag {
                Some(prev) => info.etag.as_deref() != Some(prev.as_str()),
                None => {
                    previous_size.is_some()
                        && (info.size != previous_size
                            || info.last_modified != previous_last_modified)
                }
            };
        if resource_changed {
            task.log_warn(
                "Resource changed since the last attempt (etag/size/last-modified mismatch); \
                 restarting into the same file"
                    .to_string(),
            );
        }

        // Resume: for interrupted tasks (Paused/Error) or a retry that already
        // produced a partial file, with an existing partial file and an
        // unchanged resource. A single async `metadata` call avoids the
        // exists()+metadata() TOCTOU and the blocking std::fs call on the
        // runtime; any error (missing/unreadable) means "start fresh".
        let file_path = resolved_save_path.join(&task.filename);
        let resume_from = if is_resuming && task.resume_supported && !resource_changed {
            match tokio::fs::metadata(&file_path).await {
                Ok(meta) => Some(meta.len()),
                Err(_) => None,
            }
        } else {
            None
        };

        if let Some(offset) = resume_from {
            task.downloaded = offset;
            task.log_info(format!("Resuming download from {} bytes", offset));
            queue.update(task.clone()).await;
        } else if is_resuming {
            // A retry (or a manually resumed task) keeps its filename: no
            // resume is possible (unsupported, no partial file, or the
            // resource changed), so the file is truncated and rewritten from
            // scratch rather than diverted into a `[UnixTime]`-suffixed
            // sibling, which used to happen on every retry after a
            // mid-stream failure.
            task.downloaded = 0;
            task.log_info("Starting fresh download (same file)".to_string());
            queue.update(task.clone()).await;
        } else {
            // New download: ensure unique filename to avoid overwriting existing files
            let unique_name =
                crate::file::naming::ensure_unique_filename(&resolved_save_path, &task.filename);
            if unique_name != task.filename {
                task.log_info(format!(
                    "Filename conflict resolved: {} -> {}",
                    task.filename, unique_name
                ));
                task.filename = unique_name;
                queue.update(task.clone()).await;
            }
            task.log_info("Starting fresh download".to_string());
        }
        // From here, `task.filename` is verified to identify this task's own
        // file (deduped against unrelated files on a fresh start, kept
        // as-is on a resume): a later attempt may now safely treat itself as
        // resuming this one. Persisted so the retry loop's refresh (after a
        // failure) can see it even though this attempt itself may still
        // fail below.
        task.filename_settled = true;
        queue.update(task.clone()).await;
        let file_path = resolved_save_path.join(&task.filename);

        // Progress is delivered over a bounded channel to a single consumer
        // task, rather than spawning a task per update. The sync callback uses
        // `try_send`, so when the consumer is behind the update is dropped and
        // superseded by the next one (natural coalescing) — and the terminal
        // 100% update is never silently throttled away. The script progress
        // hook is rate-limited inside the consumer.
        let task_id = task.id;
        let task_url = task.url.clone();
        let queue_for_progress = queue.clone();
        let start_time = std::time::Instant::now();
        let script_sender_for_progress = script_sender.clone();
        let effective_script_files_for_progress = effective_script_files.clone();
        let event_tx_for_progress = event_tx.clone();

        let (prog_tx, mut prog_rx) = tokio::sync::mpsc::channel::<(u64, Option<u64>)>(4);

        let progress_consumer = tokio::spawn(async move {
            let mut last_script_ms: u64 = 0;
            let mut last_event_ms: u64 = 0;
            while let Some((downloaded, total)) = prog_rx.recv().await {
                let Some(mut task) = queue_for_progress.get_by_id(task_id).await else {
                    continue;
                };
                task.downloaded = downloaded;
                task.size = total.or(task.size);

                // Push a throttled progress event for subscribers.
                // Independent from the script-hook throttle below so the two can
                // evolve separately; ~200ms keeps a live display smooth without flooding.
                let now_ms = start_time.elapsed().as_millis() as u64;
                if now_ms.saturating_sub(last_event_ms) >= 200 {
                    last_event_ms = now_ms;
                    let elapsed = start_time.elapsed().as_secs_f64();
                    let speed = if elapsed > 0.0 {
                        downloaded as f64 / elapsed
                    } else {
                        0.0
                    };
                    let _ = event_tx_for_progress.send(DownloadEvent::Progress {
                        task_id,
                        downloaded,
                        total: task.size,
                        speed,
                    });
                }

                // Hook Point 5: progress - fire-and-forget, throttled to ~2/sec
                if let Some(ref sender) = script_sender_for_progress {
                    let elapsed_ms = start_time.elapsed().as_millis() as u64;
                    if elapsed_ms.saturating_sub(last_script_ms) >= 500 {
                        last_script_ms = elapsed_ms;
                        let elapsed = start_time.elapsed().as_secs_f64();
                        let speed_value = if elapsed > 0.0 {
                            downloaded as f64 / elapsed
                        } else {
                            0.0
                        };
                        let ctx = crate::script::events::ProgressContext {
                            url: task_url.clone(),
                            filename: task.filename.clone(),
                            downloaded,
                            total: task.size,
                            speed: Some(speed_value),
                            percentage: crate::script::events::ProgressContext::compute_percentage(
                                downloaded, task.size,
                            ),
                        };
                        let sender_clone = (*sender).clone();
                        let effective_files = effective_script_files_for_progress.clone();
                        tokio::task::spawn_blocking(move || {
                            if let Err(e) = sender_clone.send(ScriptRequest::Progress {
                                ctx,
                                effective_script_files: effective_files,
                            }) {
                                tracing::error!("Failed to send progress hook: {}", e);
                            }
                        });
                    }
                }

                queue_for_progress.update(task).await;
            }
        });

        let progress_callback = move |downloaded: u64, total: Option<u64>| {
            // Non-blocking: drop if the consumer is behind; the next update wins.
            let _ = prog_tx.try_send((downloaded, total));
        };

        // Rebuild headers to include any auth header from authRequired hook
        let headers = Self::request_headers(&task, policy_referer.as_deref())?;

        // On a genuine resume, validate the ranged GET against the same
        // version whose bytes are already on disk (the stored etag, or
        // last-modified when there is no etag), so a resource that changed
        // between the `get_info` above and this request still falls back to
        // a full 200 response instead of splicing mismatched ranges together.
        // A weak etag (`W/"..."`) is excluded: RFC 7233 requires strong
        // comparison for If-Range, so a weak etag there always fails the
        // precondition and the server would fall back to 200 on every
        // resume; last-modified (or no validator at all) is used instead.
        let if_range = if resume_from.is_some() {
            previous_etag
                .as_deref()
                .filter(|etag| !etag.starts_with("W/"))
                .or(previous_last_modified.as_deref())
        } else {
            None
        };

        // Perform download. Uses `task.url` (the original URL, never a
        // cached redirect target), matching the `get_info` call above.
        let download_result = http_client
            .download_to_file(
                &task.url,
                &file_path,
                &headers,
                resume_from,
                if_range,
                Some(progress_callback),
            )
            .await;

        // The callback (and its sender) is now dropped; drain the remaining
        // progress updates so the final `downloaded`/`size` are applied
        // before finalizing -- on error too (not just success), so a
        // concurrent reader of this task (the retry loop's refresh after
        // this attempt fails) observes a settled value instead of racing
        // the consumer's last update.
        let _ = progress_consumer.await;

        let download_info = download_result?;

        // Apply last modified time if available
        if let Some(ref last_modified) = download_info.last_modified {
            let _ = apply_last_modified(&file_path, Some(last_modified));
        }

        // Hook Point 3: completed - File operations after download
        if let Some(ref sender) = script_sender {
            // Calculate download duration
            let duration = task.started_at.map(|start| {
                let end = chrono::Utc::now();
                (end - start).num_milliseconds() as f64 / 1000.0
            });

            let ctx = crate::script::events::CompletedContext {
                url: task.url.clone(),
                filename: task.filename.clone(),
                save_path: task.save_path.to_string_lossy().to_string(),
                new_filename: None,
                move_to_path: None,
                size: task.size.unwrap_or(0),
                duration,
            };

            let effective_files = effective_script_files.clone();
            let file_path_for_ops = file_path.clone();

            // Send request and await response
            match send_script_request(sender, move |response_tx| ScriptRequest::Completed {
                ctx,
                effective_script_files: effective_files,
                response: response_tx,
            })
            .await
            {
                Ok((modified_ctx, Ok(()))) => {
                    let file_dir = file_path_for_ops
                        .parent()
                        .unwrap_or(&task.save_path)
                        .to_path_buf();

                    // Apply file rename if script set newFilename. Scripts are
                    // untrusted, so sanitize the name to a bare filename:
                    // sanitize_filename strips path separators and other unsafe
                    // characters, preventing the rename from escaping file_dir.
                    if let Some(new_name) = modified_ctx.new_filename {
                        match script_rename_target(&task, &new_name) {
                            // moveToPath below still applies: it changes the
                            // directory, not the name.
                            None if task.user_filename.is_some() => {
                                task.log_info(format!(
                                    "Script newFilename '{}' ignored: file name chosen by user",
                                    new_name
                                ));
                            }
                            None => {
                                task.log_warn(format!(
                                    "Script newFilename '{}' rejected (empty after sanitization)",
                                    new_name
                                ));
                            }
                            Some(safe_name) => {
                                // Check for collision with existing files before renaming
                                let final_name = crate::file::naming::ensure_unique_filename(
                                    &file_dir, &safe_name,
                                );
                                let new_path = file_dir.join(&final_name);
                                tracing::debug!(
                                    from = ?file_path_for_ops,
                                    to = ?new_path,
                                    "Renaming file by script"
                                );
                                if let Err(e) = std::fs::rename(&file_path_for_ops, &new_path) {
                                    tracing::error!(
                                        from = ?file_path_for_ops,
                                        to = ?new_path,
                                        "Failed to rename file: {}", e
                                    );
                                } else {
                                    task.filename = final_name;
                                    task.log_info("File renamed by script".to_string());
                                }
                            }
                        }
                    }

                    // Apply file move if script set moveToPath. The helper
                    // rejects `..` (scripts are untrusted), creates the
                    // directory, resolves relative paths against file_dir and
                    // picks a unique name instead of overwriting.
                    if let Some(new_dir_str) = modified_ctx.move_to_path {
                        match crate::file::relocate::move_into_dir(
                            &file_dir,
                            &task.filename,
                            &new_dir_str,
                        ) {
                            Ok(moved) => {
                                task.save_path = moved.dir;
                                task.filename = moved.filename;
                                task.log_info("File moved by script".to_string());
                            }
                            Err(e) => {
                                let msg =
                                    format!("Script moveToPath '{}' rejected: {}", new_dir_str, e);
                                tracing::warn!("{}", msg);
                                task.log_warn(msg);
                            }
                        }
                    }
                    task.log_info("completed hook executed".to_string());
                }
                Ok((_, Err(e))) => {
                    tracing::error!("completed hook error: {}", e);
                }
                Err(e) => {
                    tracing::error!("completed error: {}", e);
                }
            }
        }

        // Mark as completed. Use the actual bytes written rather than the
        // advertised size, so the record stays correct when the size was
        // unknown or the server rejected the Range and restarted from 0.
        task.status = DownloadStatus::Completed;
        task.completed_at = Some(chrono::Utc::now());
        task.downloaded = download_info.bytes_written;
        if task.size.is_none() {
            task.size = Some(download_info.bytes_written);
        }
        task.log_info(format!(
            "Download completed successfully: {}",
            task.filename
        ));

        // Append to completion log
        if let Err(e) =
            completion_log::append_completion(&self.config_dir, &task, chrono::Utc::now()).await
        {
            tracing::error!("Failed to append completion log: {}", e);
            // Continue anyway - don't fail download on log error
        }

        // Remove from queue (completed tasks are logged to completion log)
        queue.remove(task.id).await;

        // Persist queue to disk immediately so completed tasks are not
        // resurrected if the process exits before the next save.
        if let Err(e) = self.save_to_store().await {
            tracing::error!("Failed to persist queue after completion: {}", e);
        }

        tracing::debug!("Download completed and logged: {}", task.filename);

        Ok(task)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::download::manager::test_support::{
        TestEnv, USER_FILENAME_BODY, file_names_in, limits, mount_user_filename_server,
        start_and_wait_completed, test_manager, test_manager_with,
    };
    use crate::download::store;
    use crate::download::task::{DownloadStatus, DownloadTask};

    #[test]
    fn script_rename_applies_without_user_filename() {
        let task = DownloadTask::new("https://host/f.bin".to_string(), ".".into());
        assert_eq!(
            script_rename_target(&task, "script.bin"),
            Some("script.bin".to_string())
        );
        // Scripts are untrusted: the target is a bare, sanitized file name.
        assert_eq!(
            script_rename_target(&task, "../evil.bin"),
            Some(sanitize_filename("../evil.bin"))
        );
    }

    #[test]
    fn script_rename_skipped_for_user_filename() {
        let mut task = DownloadTask::new("https://host/f.bin".to_string(), ".".into());
        task.set_user_filename("mine.bin".to_string());
        assert_eq!(script_rename_target(&task, "script.bin"), None);
    }

    #[tokio::test]
    async fn user_filename_is_deduped_against_existing_file() {
        let mock_server = wiremock::MockServer::start().await;
        mount_user_filename_server(&mock_server, "/download", None).await;

        let temp_dir = tempfile::tempdir().unwrap();
        std::fs::write(temp_dir.path().join("mine.bin"), b"older file").unwrap();

        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 0));
        let mut task = DownloadTask::new(
            format!("{}/download", mock_server.uri()),
            temp_dir.path().to_path_buf(),
        );
        task.folder_id = "folder1".to_string();
        task.set_user_filename("mine.bin".to_string());
        let id = task.id;
        manager.add_download(task).await;

        start_and_wait_completed(&manager, id).await;

        assert_eq!(
            std::fs::read(temp_dir.path().join("mine.bin")).unwrap(),
            b"older file",
            "the pre-existing file must stay untouched"
        );
        // A completed task leaves the queue, so the final name is read from
        // the directory.
        let deduped: Vec<String> = file_names_in(temp_dir.path())
            .into_iter()
            .filter(|name| name != "mine.bin")
            .collect();
        assert_eq!(
            deduped.len(),
            1,
            "expected one deduped file, got {deduped:?}"
        );
        assert!(
            deduped[0].starts_with("mine[") && deduped[0].ends_with("].bin"),
            "expected a deduped name, got {}",
            deduped[0]
        );
        assert_eq!(
            std::fs::read(temp_dir.path().join(&deduped[0])).unwrap(),
            USER_FILENAME_BODY
        );
    }

    #[tokio::test]
    async fn user_filename_overrides_content_disposition() {
        let mock_server = wiremock::MockServer::start().await;
        mount_user_filename_server(
            &mock_server,
            "/download",
            Some("attachment; filename=\"server.bin\""),
        )
        .await;

        let temp_dir = tempfile::tempdir().unwrap();
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 0));
        let mut task = DownloadTask::new(
            format!("{}/download", mock_server.uri()),
            temp_dir.path().to_path_buf(),
        );
        task.folder_id = "folder1".to_string();
        task.set_user_filename("mine.bin".to_string());
        let id = task.id;
        manager.add_download(task).await;

        start_and_wait_completed(&manager, id).await;

        assert_eq!(file_names_in(temp_dir.path()), vec!["mine.bin".to_string()]);
        assert_eq!(
            std::fs::read(temp_dir.path().join("mine.bin")).unwrap(),
            USER_FILENAME_BODY
        );
    }

    #[tokio::test]
    async fn user_filename_overrides_redirect_name() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, ResponseTemplate};

        let mock_server = wiremock::MockServer::start().await;
        Mock::given(method("HEAD"))
            .and(path("/download"))
            .respond_with(ResponseTemplate::new(302).append_header("Location", "/other/name.bin"))
            .mount(&mock_server)
            .await;
        Mock::given(method("GET"))
            .and(path("/download"))
            .respond_with(ResponseTemplate::new(302).append_header("Location", "/other/name.bin"))
            .mount(&mock_server)
            .await;
        mount_user_filename_server(&mock_server, "/other/name.bin", None).await;

        let temp_dir = tempfile::tempdir().unwrap();
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 0));
        let mut task = DownloadTask::new(
            format!("{}/download", mock_server.uri()),
            temp_dir.path().to_path_buf(),
        );
        task.folder_id = "folder1".to_string();
        task.set_user_filename("mine.bin".to_string());
        let id = task.id;
        manager.add_download(task).await;

        start_and_wait_completed(&manager, id).await;

        assert_eq!(file_names_in(temp_dir.path()), vec!["mine.bin".to_string()]);
        assert_eq!(
            std::fs::read(temp_dir.path().join("mine.bin")).unwrap(),
            USER_FILENAME_BODY
        );
    }

    #[tokio::test]
    async fn user_filename_with_path_components_stays_in_save_dir() {
        let mock_server = wiremock::MockServer::start().await;
        mount_user_filename_server(&mock_server, "/download", None).await;

        let parent = tempfile::tempdir().unwrap();
        let save_dir = parent.path().join("save");
        std::fs::create_dir(&save_dir).unwrap();

        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 0));
        let mut task =
            DownloadTask::new(format!("{}/download", mock_server.uri()), save_dir.clone());
        task.folder_id = "folder1".to_string();
        // Set directly: a queue.toml can carry any value, so the download path
        // must not trust the field.
        task.user_filename = Some(format!("..{}escaped.bin", std::path::MAIN_SEPARATOR));
        let id = task.id;
        manager.add_download(task).await;

        start_and_wait_completed(&manager, id).await;

        assert_eq!(
            file_names_in(parent.path()),
            vec!["save".to_string()],
            "nothing may be written next to the save directory"
        );
        let saved = file_names_in(&save_dir);
        assert_eq!(
            saved.len(),
            1,
            "expected one file in the save dir, got {saved:?}"
        );
        assert!(
            saved[0].contains("escaped.bin"),
            "unexpected name {}",
            saved[0]
        );
    }

    /// Completion removes the task from the saved queue right away, appends
    /// to the completion log, and keeps the record in the history.
    #[tokio::test]
    async fn completion_saves_queue_without_task_and_writes_completion_log() {
        let mock_server = wiremock::MockServer::start().await;
        mount_user_filename_server(&mock_server, "/download", None).await;

        let temp_dir = tempfile::tempdir().unwrap();
        let env = TestEnv::new();
        let manager = test_manager(&env);
        let mut done = DownloadTask::new(
            format!("{}/download", mock_server.uri()),
            temp_dir.path().to_path_buf(),
        );
        done.folder_id = "folder1".to_string();
        let done_id = done.id;
        let mut waiting =
            DownloadTask::new("https://example.com/later.bin".to_string(), "/tmp".into());
        waiting.folder_id = "folder1".to_string();
        let waiting_id = waiting.id;
        manager.add_download(done).await;
        manager.add_download(waiting).await;
        manager.save_to_store().await.unwrap();
        assert_eq!(store::load(&env.dir).unwrap().len(), 2);

        start_and_wait_completed(&manager, done_id).await;

        let saved = store::load(&env.dir).unwrap();
        assert_eq!(
            saved.iter().map(|t| t.id).collect::<Vec<_>>(),
            vec![waiting_id]
        );

        let entry = manager
            .get_history_item(done_id)
            .await
            .expect("history entry");
        assert_eq!(entry.status, DownloadStatus::Completed);
        assert_eq!(entry.downloaded, USER_FILENAME_BODY.len() as u64);
        assert_eq!(entry.size, Some(USER_FILENAME_BODY.len() as u64));

        let log_files: Vec<_> = std::fs::read_dir(env.dir.logs_dir())
            .unwrap()
            .map(|e| e.unwrap().path())
            .filter(|p| {
                p.file_name()
                    .unwrap()
                    .to_string_lossy()
                    .starts_with("completed-")
            })
            .collect();
        assert_eq!(log_files.len(), 1);
        assert!(
            std::fs::read_to_string(&log_files[0])
                .unwrap()
                .contains(&done_id.to_string())
        );
    }

    /// The stored name carries a dedupe suffix that was only needed in the old
    /// directory; after a save path change the user's name is used again.
    #[tokio::test]
    async fn user_filename_rebased_after_change_save_path() {
        let mock_server = wiremock::MockServer::start().await;
        mount_user_filename_server(&mock_server, "/download", None).await;

        let old_dir = tempfile::tempdir().unwrap();
        let new_dir = tempfile::tempdir().unwrap();
        let env = TestEnv::new();
        let manager = test_manager_with(&env, limits(3, 3, 1, 3, 0));
        let mut task = DownloadTask::new(
            format!("{}/download", mock_server.uri()),
            old_dir.path().to_path_buf(),
        );
        task.folder_id = "folder1".to_string();
        task.filename = "mine[123].bin".to_string();
        task.user_filename = Some("mine.bin".to_string());
        let id = task.id;
        manager.add_download(task).await;

        manager
            .change_save_path(id, new_dir.path().to_path_buf())
            .await
            .expect("pending task accepts a new save path");

        start_and_wait_completed(&manager, id).await;

        assert_eq!(file_names_in(new_dir.path()), vec!["mine.bin".to_string()]);
        assert!(file_names_in(old_dir.path()).is_empty());
    }
}
