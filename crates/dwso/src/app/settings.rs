//! The effective settings of one task: task, then folder, then application.

use crate::app::config::{Config, Download, Folder};
use crate::app::referrer::Referrer;
use crate::download::task::DownloadTask;
use std::collections::BTreeMap;
use std::path::PathBuf;

/// The configuration that applies to one task after the inheritance chain
/// task > folder > application.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ResolvedSettings {
    pub save_path: PathBuf,
    pub user_agent: String,
    pub headers: BTreeMap<String, String>,
    pub max_concurrent: u32,
    pub scripts_enabled: bool,
    pub retry_count: u32,
    pub referrer: Referrer,
}

/// Computes the settings for `task`, which belongs to `folder_id`. A folder id
/// that is not in the configuration resolves against the application-wide
/// values.
pub fn resolve(config: &Config, folder_id: &str, task: &DownloadTask) -> ResolvedSettings {
    let folder = config.folders.get(folder_id);
    let download = &config.download;

    let user_agent = task
        .user_agent
        .as_ref()
        .or_else(|| folder.and_then(|f| f.user_agent.as_ref()))
        .unwrap_or(&download.user_agent)
        .clone();

    let mut headers = folder
        .map(|f| f.default_headers.clone())
        .unwrap_or_default();
    headers.extend(task.headers.clone());

    let max_concurrent = folder_limit(download, folder);

    let referrer = folder
        .and_then(|f| f.referrer.clone())
        .unwrap_or_else(|| download.referrer.clone());

    ResolvedSettings {
        save_path: resolve_save_path(config, folder, task),
        user_agent,
        headers,
        max_concurrent,
        scripts_enabled: config.scripts.enabled
            && folder.and_then(|f| f.scripts_enabled).unwrap_or(true),
        retry_count: download.retry_count,
        referrer,
    }
}

/// How many downloads of one folder may run at the same time: the folder's own
/// limit, then the application-wide per-folder limit, then the global one.
/// `None` stands for a folder that is not in the configuration.
pub fn folder_limit(download: &Download, folder: Option<&Folder>) -> u32 {
    folder
        .and_then(|f| f.max_concurrent)
        .or(download.max_concurrent_per_folder)
        .unwrap_or(download.max_concurrent)
}

/// The task's own save path when it differs from both the folder path and the
/// application default, which is what a script or a manual change leaves.
/// Otherwise the folder path, with a `YYYYMMDD` subdirectory taken from the
/// task's creation date in local time when the folder asks for one.
fn resolve_save_path(config: &Config, folder: Option<&Folder>, task: &DownloadTask) -> PathBuf {
    let default_directory = &config.download.default_directory;
    let base = folder.map_or(default_directory, |f| &f.save_path);
    if task.save_path != *base && task.save_path != *default_directory {
        return task.save_path.clone();
    }
    match folder {
        Some(f) if f.auto_date_directory => {
            let date = task.created_at.with_timezone(&chrono::Local);
            base.join(date.format("%Y%m%d").to_string())
        }
        _ => base.clone(),
    }
}

impl ResolvedSettings {
    /// The Referer to send for `raw_url` under the resolved policy. A Referer
    /// header set on the task wins (matched without regard to case), so no
    /// policy value is returned then.
    pub fn policy_referer(
        &self,
        task_headers: &BTreeMap<String, String>,
        raw_url: &str,
    ) -> Option<String> {
        if task_headers
            .keys()
            .any(|name| name.eq_ignore_ascii_case("referer"))
        {
            return None;
        }
        self.referrer.compute(raw_url)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::app::referrer::ReferrerPolicy;
    use chrono::{TimeZone, Utc};
    use pretty_assertions::assert_eq;

    const URL: &str = "https://example.com/images/photo.jpg";

    fn config() -> Config {
        let mut cfg = Config::default();
        cfg.download.default_directory = PathBuf::from("/data/dl");
        cfg.download.user_agent = "AppAgent/1.0".into();
        cfg.download.retry_count = 5;
        cfg.download.max_concurrent = 10;
        cfg
    }

    fn folder(save_path: &str) -> Folder {
        Folder {
            name: "f".into(),
            save_path: PathBuf::from(save_path),
            ..Folder::default()
        }
    }

    fn task(save_path: &str) -> DownloadTask {
        DownloadTask::new(URL.into(), PathBuf::from(save_path))
    }

    fn referrer(policy: ReferrerPolicy) -> Referrer {
        Referrer {
            policy,
            custom: String::new(),
        }
    }

    #[test]
    fn user_agent_and_scalars_follow_task_then_folder_then_app() {
        let mut cfg = config();
        let mut with_agent = folder("/data/f");
        with_agent.user_agent = Some("FolderAgent/1.0".into());
        cfg.folders.insert("agent".into(), with_agent);
        cfg.folders.insert("plain".into(), folder("/data/p"));

        let mut t = task("/data/f");
        assert_eq!(resolve(&cfg, "agent", &t).user_agent, "FolderAgent/1.0");
        t.user_agent = Some("TaskAgent/1.0".into());
        assert_eq!(resolve(&cfg, "agent", &t).user_agent, "TaskAgent/1.0");

        // A folder without an override, and a folder id that does not exist,
        // both use the application values.
        let t = task("/data/p");
        for id in ["plain", "missing"] {
            let r = resolve(&cfg, id, &t);
            assert_eq!(r.user_agent, "AppAgent/1.0", "{id}");
            assert_eq!(r.retry_count, 5, "{id}");
            assert_eq!(r.referrer, Referrer::default(), "{id}");
        }
    }

    #[test]
    fn headers_merge_with_the_task_winning() {
        let mut cfg = config();
        let mut f = folder("/data/f");
        f.default_headers = BTreeMap::from([
            ("referer".to_string(), "https://folder.example/".to_string()),
            ("x-custom".to_string(), "folder-value".to_string()),
        ]);
        cfg.folders.insert("f".into(), f);

        let mut t = task("/data/f");
        t.headers
            .insert("referer".into(), "https://task.example/".into());
        let r = resolve(&cfg, "f", &t);
        assert_eq!(
            r.headers,
            BTreeMap::from([
                ("referer".to_string(), "https://task.example/".to_string()),
                ("x-custom".to_string(), "folder-value".to_string()),
            ])
        );
        assert!(
            resolve(&cfg, "missing", &task("/data/f"))
                .headers
                .is_empty()
        );
    }

    #[test]
    fn max_concurrent_prefers_folder_then_per_folder_then_global() {
        let mut cfg = config();
        let mut own = folder("/data/a");
        own.max_concurrent = Some(2);
        cfg.folders.insert("own".into(), own);
        cfg.folders.insert("inherit".into(), folder("/data/b"));
        let t = task("/data/a");

        assert_eq!(resolve(&cfg, "inherit", &t).max_concurrent, 10);
        cfg.download.max_concurrent_per_folder = Some(5);
        assert_eq!(resolve(&cfg, "inherit", &t).max_concurrent, 5);
        assert_eq!(resolve(&cfg, "missing", &t).max_concurrent, 5);
        assert_eq!(resolve(&cfg, "own", &t).max_concurrent, 2);
    }

    #[test]
    fn scripts_are_on_only_when_app_and_folder_allow_them() {
        let mut cfg = config();
        let mut off = folder("/data/a");
        off.scripts_enabled = Some(false);
        let mut on = folder("/data/b");
        on.scripts_enabled = Some(true);
        cfg.folders.insert("off".into(), off);
        cfg.folders.insert("on".into(), on);
        cfg.folders.insert("inherit".into(), folder("/data/c"));
        let t = task("/data/a");

        let enabled = |cfg: &Config, id: &str| resolve(cfg, id, &t).scripts_enabled;
        assert!(enabled(&cfg, "on"));
        assert!(enabled(&cfg, "inherit"));
        assert!(enabled(&cfg, "missing"));
        assert!(!enabled(&cfg, "off"));

        // A folder cannot switch scripts on under disabled app scripts.
        cfg.scripts.enabled = false;
        assert!(!enabled(&cfg, "on"));
        assert!(!enabled(&cfg, "inherit"));
    }

    #[test]
    fn save_path_uses_the_folder_unless_the_task_has_its_own() {
        let mut cfg = config();
        cfg.folders.insert("f".into(), folder("/data/f"));

        // The folder path or the application default both mean "not
        // overridden" and resolve to the folder path.
        for path in ["/data/f", "/data/f/", "/data/dl"] {
            assert_eq!(
                resolve(&cfg, "f", &task(path)).save_path,
                PathBuf::from("/data/f"),
                "{path}"
            );
        }
        // A path that is neither was set on purpose and is kept.
        assert_eq!(
            resolve(&cfg, "f", &task("/data/elsewhere")).save_path,
            PathBuf::from("/data/elsewhere")
        );
        // An unknown folder resolves to the application default.
        assert_eq!(
            resolve(&cfg, "missing", &task("/data/dl")).save_path,
            PathBuf::from("/data/dl")
        );
    }

    #[test]
    fn auto_date_directory_uses_the_creation_date_in_local_time() {
        let mut cfg = config();
        let mut dated = folder("/data/f");
        dated.auto_date_directory = true;
        cfg.folders.insert("f".into(), dated);

        let mut t = task("/data/dl");
        t.created_at = Utc.with_ymd_and_hms(2024, 3, 5, 12, 0, 0).unwrap();
        let local = t.created_at.with_timezone(&chrono::Local);
        let want = PathBuf::from("/data/f").join(local.format("%Y%m%d").to_string());

        let got = resolve(&cfg, "f", &t).save_path;
        assert_eq!(got, want);
        let dir = got.file_name().unwrap().to_string_lossy().into_owned();
        assert!(dir.starts_with("2024030"), "{dir}");

        // A path the task set itself is not rewritten.
        let mut own = task("/data/elsewhere");
        own.created_at = t.created_at;
        assert_eq!(
            resolve(&cfg, "f", &own).save_path,
            PathBuf::from("/data/elsewhere")
        );
    }

    #[test]
    fn referrer_policy_comes_from_folder_then_app_and_a_task_header_wins() {
        let mut cfg = config();
        cfg.download.referrer = referrer(ReferrerPolicy::SameAsUrl);
        let mut own = folder("/data/f");
        own.referrer = Some(referrer(ReferrerPolicy::UrlOrigin));
        // A default header named Referer does not suppress the policy; only a
        // header on the task itself does.
        own.default_headers
            .insert("Referer".into(), "https://folder.example/".into());
        cfg.folders.insert("own".into(), own);
        cfg.folders.insert("inherit".into(), folder("/data/g"));
        let t = task("/data/f");

        let own = resolve(&cfg, "own", &t);
        assert_eq!(own.referrer.policy, ReferrerPolicy::UrlOrigin);
        assert_eq!(
            own.policy_referer(&t.headers, URL).as_deref(),
            Some("https://example.com/")
        );
        let inherit = resolve(&cfg, "inherit", &t);
        assert_eq!(inherit.referrer.policy, ReferrerPolicy::SameAsUrl);
        assert_eq!(
            inherit.policy_referer(&t.headers, URL).as_deref(),
            Some(URL)
        );

        for name in ["Referer", "referer", "REFERER"] {
            let headers = BTreeMap::from([(name.to_string(), "https://task.example/".to_string())]);
            assert_eq!(own.policy_referer(&headers, URL), None, "{name}");
        }
        // Other headers do not.
        let headers = BTreeMap::from([("X-Referer-Id".to_string(), "1".to_string())]);
        assert!(own.policy_referer(&headers, URL).is_some());
    }
}
