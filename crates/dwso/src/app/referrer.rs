//! Referer header policy.

use serde::{Deserialize, Serialize};
use url::Url;

/// How the Referer header of a request is computed.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ReferrerPolicy {
    /// No Referer header.
    #[default]
    None,
    /// The URL being downloaded.
    SameAsUrl,
    /// The URL up to and including its last `/`.
    UrlPath,
    /// `scheme://host/`.
    UrlOrigin,
    /// The text in [`Referrer::custom`].
    Custom,
}

impl ReferrerPolicy {
    /// The next policy in the TUI's editing cycle. `Custom` is not part of the
    /// cycle; it is entered as text, and cycling away from it gives `None`.
    pub fn cycle_next(self) -> Self {
        match self {
            Self::None => Self::SameAsUrl,
            Self::SameAsUrl => Self::UrlPath,
            Self::UrlPath => Self::UrlOrigin,
            Self::UrlOrigin | Self::Custom => Self::None,
        }
    }

    /// The i18n message id of the policy's label.
    pub fn display_key(self) -> &'static str {
        match self {
            Self::None => "settings-referrer-none",
            Self::SameAsUrl => "settings-referrer-same-as-url",
            Self::UrlPath => "settings-referrer-url-path",
            Self::UrlOrigin => "settings-referrer-url-origin",
            Self::Custom => "settings-referrer-custom",
        }
    }
}

/// A referrer policy and, for `custom`, its text.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct Referrer {
    pub policy: ReferrerPolicy,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub custom: String,
}

impl Referrer {
    /// The Referer value for a download URL, or `None` when the policy sends
    /// none or needs a URL that does not parse or has no host.
    pub fn compute(&self, raw_url: &str) -> Option<String> {
        match self.policy {
            ReferrerPolicy::None => None,
            ReferrerPolicy::SameAsUrl => Some(raw_url.to_string()),
            ReferrerPolicy::UrlPath => {
                let url = parse_absolute(raw_url)?;
                let path = url.path();
                let parent = path.rfind('/').map_or("/", |i| &path[..=i]);
                Some(format!(
                    "{}://{}{}",
                    url.scheme(),
                    authority(&url, true),
                    parent
                ))
            }
            ReferrerPolicy::UrlOrigin => {
                let url = parse_absolute(raw_url)?;
                Some(format!("{}://{}/", url.scheme(), authority(&url, false)))
            }
            ReferrerPolicy::Custom => (!self.custom.is_empty()).then(|| self.custom.clone()),
        }
    }
}

fn parse_absolute(raw_url: &str) -> Option<Url> {
    Url::parse(raw_url).ok().filter(|u| u.host_str().is_some())
}

/// Host, non-default port and optionally the user info. `Url::port` is `None`
/// for a scheme's default port, so `https://host:443/` and `https://host/`
/// give the same Referer.
fn authority(url: &Url, with_user: bool) -> String {
    let mut out = String::new();
    if with_user && (!url.username().is_empty() || url.password().is_some()) {
        out.push_str(url.username());
        if let Some(password) = url.password() {
            out.push(':');
            out.push_str(password);
        }
        out.push('@');
    }
    out.push_str(&url.host_str().unwrap_or_default().to_ascii_lowercase());
    if let Some(port) = url.port() {
        out.push(':');
        out.push_str(&port.to_string());
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use pretty_assertions::assert_eq;

    fn referrer(policy: ReferrerPolicy) -> Referrer {
        Referrer {
            policy,
            custom: String::new(),
        }
    }

    fn custom(text: &str) -> Referrer {
        Referrer {
            policy: ReferrerPolicy::Custom,
            custom: text.to_string(),
        }
    }

    #[test]
    fn compute_table() {
        const URL: &str = "https://example.com/images/photo.jpg";
        let cases: Vec<(&str, Referrer, &str, Option<&str>)> = vec![
            ("none", referrer(ReferrerPolicy::None), URL, None),
            ("zero value", Referrer::default(), URL, None),
            (
                "same as url",
                referrer(ReferrerPolicy::SameAsUrl),
                URL,
                Some(URL),
            ),
            (
                "url path",
                referrer(ReferrerPolicy::UrlPath),
                URL,
                Some("https://example.com/images/"),
            ),
            (
                "url origin",
                referrer(ReferrerPolicy::UrlOrigin),
                URL,
                Some("https://example.com/"),
            ),
            (
                "custom",
                custom("https://custom.ref/page"),
                URL,
                Some("https://custom.ref/page"),
            ),
            ("custom empty", custom(""), URL, None),
            (
                "origin keeps port",
                referrer(ReferrerPolicy::UrlOrigin),
                "https://example.com:8443/path/file.txt",
                Some("https://example.com:8443/"),
            ),
            (
                "origin drops default port",
                referrer(ReferrerPolicy::UrlOrigin),
                "https://example.com:443/path/file.txt",
                Some("https://example.com/"),
            ),
            (
                "origin lowercases host",
                referrer(ReferrerPolicy::UrlOrigin),
                "ftp://EXAMPLE.com/a/b.txt",
                Some("ftp://example.com/"),
            ),
            (
                "path without directory",
                referrer(ReferrerPolicy::UrlPath),
                "https://example.com/file.txt",
                Some("https://example.com/"),
            ),
            (
                "path with no path at all",
                referrer(ReferrerPolicy::UrlPath),
                "https://example.com",
                Some("https://example.com/"),
            ),
            (
                "path ignores query",
                referrer(ReferrerPolicy::UrlPath),
                "https://example.com/a/b?x=/y",
                Some("https://example.com/a/"),
            ),
            (
                "path keeps user info, origin drops it",
                referrer(ReferrerPolicy::UrlPath),
                "https://user:pw@example.com/a/b",
                Some("https://user:pw@example.com/a/"),
            ),
            (
                "origin drops user info",
                referrer(ReferrerPolicy::UrlOrigin),
                "https://user:pw@example.com/a/b",
                Some("https://example.com/"),
            ),
            (
                "ipv6 literal",
                referrer(ReferrerPolicy::UrlOrigin),
                "http://[::1]:8080/x",
                Some("http://[::1]:8080/"),
            ),
            (
                "invalid url origin",
                referrer(ReferrerPolicy::UrlOrigin),
                "not-a-url",
                None,
            ),
            (
                "invalid url path",
                referrer(ReferrerPolicy::UrlPath),
                "not-a-url",
                None,
            ),
            (
                "url without host",
                referrer(ReferrerPolicy::UrlOrigin),
                "mailto:someone@example.com",
                None,
            ),
        ];
        for (name, referrer, url, want) in cases {
            assert_eq!(
                referrer.compute(url).as_deref(),
                want,
                "{name}: compute({url})"
            );
        }
    }

    #[test]
    fn cycle_visits_every_simple_policy_and_leaves_custom() {
        let mut p = ReferrerPolicy::None;
        let mut seen = vec![p];
        for _ in 0..4 {
            p = p.cycle_next();
            seen.push(p);
        }
        assert_eq!(
            seen,
            [
                ReferrerPolicy::None,
                ReferrerPolicy::SameAsUrl,
                ReferrerPolicy::UrlPath,
                ReferrerPolicy::UrlOrigin,
                ReferrerPolicy::None,
            ]
        );
        assert_eq!(ReferrerPolicy::Custom.cycle_next(), ReferrerPolicy::None);
    }

    #[test]
    fn display_keys_are_distinct() {
        let keys: std::collections::BTreeSet<_> = [
            ReferrerPolicy::None,
            ReferrerPolicy::SameAsUrl,
            ReferrerPolicy::UrlPath,
            ReferrerPolicy::UrlOrigin,
            ReferrerPolicy::Custom,
        ]
        .into_iter()
        .map(ReferrerPolicy::display_key)
        .collect();
        assert_eq!(keys.len(), 5);
        assert!(keys.contains("settings-referrer-custom"));
    }

    #[test]
    fn toml_round_trip_and_defaults() {
        #[derive(Serialize, Deserialize, PartialEq, Debug)]
        struct Wrapper {
            referrer: Referrer,
        }
        for r in [
            referrer(ReferrerPolicy::None),
            referrer(ReferrerPolicy::SameAsUrl),
            referrer(ReferrerPolicy::UrlPath),
            referrer(ReferrerPolicy::UrlOrigin),
            custom("https://example.com"),
        ] {
            let w = Wrapper { referrer: r };
            let text = toml::to_string(&w).unwrap();
            assert_eq!(toml::from_str::<Wrapper>(&text).unwrap(), w, "{text}");
        }
        // An absent policy means none, and an empty custom text is not written.
        let w: Wrapper = toml::from_str("[referrer]\ncustom = \"x\"\n").unwrap();
        assert_eq!(w.referrer.policy, ReferrerPolicy::None);
        let text = toml::to_string(&Wrapper {
            referrer: Referrer::default(),
        })
        .unwrap();
        assert!(!text.contains("custom"), "{text}");
        // A policy name the enum does not know is a parse error.
        assert!(toml::from_str::<Wrapper>("[referrer]\npolicy = \"sometimes\"\n").is_err());
    }
}
