/// HTTP error category for user-facing messages
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HttpErrorCategory {
    Network,   // Connection errors (no status code)
    Client,    // 4xx errors
    Server,    // 5xx errors
    Auth,      // 401, 403
    RateLimit, // 429
}

/// Enriched HTTP error information
#[derive(Debug, Clone)]
pub struct HttpErrorInfo {
    pub status_code: Option<u16>,
    pub category: HttpErrorCategory,
    pub description: String,
    pub suggestion: String,
    pub is_retryable: bool,
}

impl HttpErrorInfo {
    /// Create from HTTP status code
    pub fn from_status(status: u16) -> Self {
        match status {
            400 => Self {
                status_code: Some(400),
                category: HttpErrorCategory::Client,
                description: "Bad Request".to_string(),
                suggestion: "The URL or request format is invalid. Check the download URL."
                    .to_string(),
                is_retryable: false,
            },
            401 => Self {
                status_code: Some(401),
                category: HttpErrorCategory::Auth,
                description: "Unauthorized".to_string(),
                suggestion:
                    "Authentication required. Use authRequired hook to provide credentials."
                        .to_string(),
                is_retryable: false,
            },
            403 => Self {
                status_code: Some(403),
                category: HttpErrorCategory::Auth,
                description: "Forbidden".to_string(),
                suggestion: "Access denied. Try a different User-Agent or check permissions."
                    .to_string(),
                is_retryable: false,
            },
            404 => Self {
                status_code: Some(404),
                category: HttpErrorCategory::Client,
                description: "Not Found".to_string(),
                suggestion: "The file no longer exists at this URL.".to_string(),
                is_retryable: false,
            },
            410 => Self {
                status_code: Some(410),
                category: HttpErrorCategory::Client,
                description: "Gone".to_string(),
                suggestion: "The file has been permanently removed.".to_string(),
                is_retryable: false,
            },
            429 => Self {
                status_code: Some(429),
                category: HttpErrorCategory::RateLimit,
                description: "Too Many Requests".to_string(),
                suggestion: "Rate limited. Retry will happen automatically with delay.".to_string(),
                is_retryable: true,
            },
            500 => Self {
                status_code: Some(500),
                category: HttpErrorCategory::Server,
                description: "Internal Server Error".to_string(),
                suggestion: "Server-side issue. Retry may succeed.".to_string(),
                is_retryable: true,
            },
            502 => Self {
                status_code: Some(502),
                category: HttpErrorCategory::Server,
                description: "Bad Gateway".to_string(),
                suggestion: "Server connection issue. Retry may succeed.".to_string(),
                is_retryable: true,
            },
            503 => Self {
                status_code: Some(503),
                category: HttpErrorCategory::Server,
                description: "Service Unavailable".to_string(),
                suggestion: "Server temporarily unavailable. Retry will happen automatically."
                    .to_string(),
                is_retryable: true,
            },
            504 => Self {
                status_code: Some(504),
                category: HttpErrorCategory::Server,
                description: "Gateway Timeout".to_string(),
                suggestion: "Server response timeout. Retry may succeed.".to_string(),
                is_retryable: true,
            },
            // Generic fallbacks
            _ if (400..500).contains(&status) => Self {
                status_code: Some(status),
                category: HttpErrorCategory::Client,
                description: format!("Client Error ({})", status),
                suggestion: "Check the request details and URL.".to_string(),
                is_retryable: false,
            },
            _ if status >= 500 => Self {
                status_code: Some(status),
                category: HttpErrorCategory::Server,
                description: format!("Server Error ({})", status),
                suggestion: "Server-side issue. Retry may help.".to_string(),
                is_retryable: true,
            },
            _ => Self {
                status_code: Some(status),
                category: HttpErrorCategory::Client,
                description: format!("HTTP Error ({})", status),
                suggestion: "Unknown error. Check logs for details.".to_string(),
                is_retryable: false,
            },
        }
    }

    /// Create for network errors (no status code)
    pub fn network_error(message: &str) -> Self {
        Self {
            status_code: None,
            category: HttpErrorCategory::Network,
            description: "Network Error".to_string(),
            suggestion: format!(
                "Connection failed: {}. Check network connectivity.",
                message
            ),
            is_retryable: true,
        }
    }

    /// Format for display
    pub fn format(&self) -> String {
        if let Some(code) = self.status_code {
            format!("HTTP {} - {}", code, self.description)
        } else {
            self.description.clone()
        }
    }

    /// Get category icon emoji
    pub fn category_icon(&self) -> &str {
        match self.category {
            HttpErrorCategory::Network => "🌐",
            HttpErrorCategory::Client => "❌",
            HttpErrorCategory::Server => "⚠️",
            HttpErrorCategory::Auth => "🔒",
            HttpErrorCategory::RateLimit => "⏱️",
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn from_status_classifies_known_and_generic_statuses() {
        use HttpErrorCategory::*;
        let cases = [
            (400, Client, "HTTP 400 - Bad Request", false),
            (401, Auth, "HTTP 401 - Unauthorized", false),
            (403, Auth, "HTTP 403 - Forbidden", false),
            (404, Client, "HTTP 404 - Not Found", false),
            (410, Client, "HTTP 410 - Gone", false),
            (429, RateLimit, "HTTP 429 - Too Many Requests", true),
            (500, Server, "HTTP 500 - Internal Server Error", true),
            (502, Server, "HTTP 502 - Bad Gateway", true),
            (503, Server, "HTTP 503 - Service Unavailable", true),
            (504, Server, "HTTP 504 - Gateway Timeout", true),
            (418, Client, "HTTP 418 - Client Error (418)", false),
            (599, Server, "HTTP 599 - Server Error (599)", true),
            (302, Client, "HTTP 302 - HTTP Error (302)", false),
        ];
        for (status, category, text, retryable) in cases {
            let info = HttpErrorInfo::from_status(status);
            assert_eq!(info.status_code, Some(status));
            assert_eq!(info.category, category, "{status}");
            assert_eq!(info.format(), text);
            assert_eq!(info.is_retryable, retryable, "{status}");
            assert!(!info.suggestion.is_empty(), "{status}");
        }
    }

    #[test]
    fn network_error_has_no_status_and_is_retryable() {
        let info = HttpErrorInfo::network_error("connection refused");
        assert_eq!(info.status_code, None);
        assert_eq!(info.category, HttpErrorCategory::Network);
        assert_eq!(info.format(), "Network Error");
        assert!(info.is_retryable);
        assert!(info.suggestion.contains("connection refused"));
    }

    #[test]
    fn every_category_has_an_icon() {
        let icons: Vec<_> = [
            HttpErrorCategory::Network,
            HttpErrorCategory::Client,
            HttpErrorCategory::Server,
            HttpErrorCategory::Auth,
            HttpErrorCategory::RateLimit,
        ]
        .into_iter()
        .map(|category| {
            HttpErrorInfo {
                category,
                ..HttpErrorInfo::network_error("")
            }
            .category_icon()
            .to_string()
        })
        .collect();
        assert!(icons.iter().all(|icon| !icon.is_empty()));
        let mut unique = icons.clone();
        unique.sort();
        unique.dedup();
        assert_eq!(unique.len(), icons.len());
    }
}
