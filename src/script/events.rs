use serde::{Deserialize, Serialize};
use std::collections::HashMap;

/// Hook event types that scripts can listen to
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum HookEvent {
    /// Before HTTP request is sent - can modify URL, headers, user-agent
    BeforeRequest,
    /// After receiving response headers - can inspect status, headers
    HeadersReceived,
    /// When authentication is required - can provide credentials
    AuthRequired,
    /// After download completes successfully - can rename/move file
    Completed,
    /// When error occurs - can handle errors and implement retry logic
    ErrorOccurred,
    /// Download progress updates
    Progress,
}

impl HookEvent {
    /// Parse event name from string (JavaScript event names)
    pub fn parse(s: &str) -> Option<Self> {
        match s {
            "beforeRequest" | "onBeforeRequest" => Some(Self::BeforeRequest),
            "headersReceived" | "onHeadersReceived" => Some(Self::HeadersReceived),
            "authRequired" | "onAuthRequired" => Some(Self::AuthRequired),
            "completed" | "complete" | "onCompleted" => Some(Self::Completed),
            "error" | "errorOccurred" | "onErrorOccurred" => Some(Self::ErrorOccurred),
            "progress" | "onProgress" => Some(Self::Progress),
            _ => None,
        }
    }

    /// Get the canonical event name for JavaScript
    pub fn name(&self) -> &'static str {
        match self {
            Self::BeforeRequest => "beforeRequest",
            Self::HeadersReceived => "headersReceived",
            Self::AuthRequired => "authRequired",
            Self::Completed => "completed",
            Self::ErrorOccurred => "error",
            Self::Progress => "progress",
        }
    }

    /// Check if this event requires synchronous execution
    pub fn is_sync(&self) -> bool {
        matches!(
            self,
            Self::BeforeRequest | Self::HeadersReceived | Self::AuthRequired | Self::Completed
        )
    }
}

/// Trait for event context objects that can be passed to JavaScript
pub trait EventContext: Serialize + for<'de> Deserialize<'de> {
    /// Get the event type this context is for
    fn event_type() -> HookEvent;

    /// Convert to JSON value for passing to JavaScript
    fn to_json(&self) -> Result<serde_json::Value, serde_json::Error> {
        serde_json::to_value(self)
    }

    /// Create from JSON value (after JavaScript modification)
    fn from_json(value: serde_json::Value) -> Result<Self, serde_json::Error>
    where
        Self: Sized,
    {
        serde_json::from_value(value)
    }
}

/// Context for beforeRequest hook
/// JavaScript can modify: url, headers, user_agent
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct BeforeRequestContext {
    /// Download URL (modifiable)
    pub url: String,
    /// HTTP headers (modifiable)
    #[serde(default)]
    pub headers: HashMap<String, String>,
    /// User agent string (modifiable)
    pub user_agent: Option<String>,
    /// Download ID (read-only)
    #[serde(skip_serializing_if = "Option::is_none")]
    pub download_id: Option<String>,
}

impl EventContext for BeforeRequestContext {
    fn event_type() -> HookEvent {
        HookEvent::BeforeRequest
    }
}

/// Context for headersReceived hook
/// All fields are read-only
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct HeadersReceivedContext {
    /// Original request URL
    pub url: String,
    /// HTTP status code
    pub status: u16,
    /// Response headers
    pub headers: HashMap<String, String>,
    /// Content length if known
    pub content_length: Option<u64>,
    /// ETag if present
    pub etag: Option<String>,
    /// Last-Modified if present
    pub last_modified: Option<String>,
    /// Content-Type if present
    pub content_type: Option<String>,
}

impl EventContext for HeadersReceivedContext {
    fn event_type() -> HookEvent {
        HookEvent::HeadersReceived
    }
}

/// Context for authRequired hook
/// JavaScript can provide: username, password
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AuthRequiredContext {
    /// URL requiring authentication
    pub url: String,
    /// Authentication realm
    pub realm: Option<String>,
    /// Username (modifiable)
    pub username: Option<String>,
    /// Password (modifiable)
    pub password: Option<String>,
}

impl EventContext for AuthRequiredContext {
    fn event_type() -> HookEvent {
        HookEvent::AuthRequired
    }
}

/// Context for completed hook
/// JavaScript can modify: new_filename, move_to_path
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CompletedContext {
    /// Original URL
    pub url: String,
    /// Current filename
    pub filename: String,
    /// Current save path (directory)
    pub save_path: String,
    /// New filename if renaming (modifiable)
    pub new_filename: Option<String>,
    /// Target directory if moving (modifiable). Created if missing; a relative
    /// path is resolved against `save_path`.
    pub move_to_path: Option<String>,
    /// Download size in bytes
    pub size: u64,
    /// Download duration in seconds
    pub duration: Option<f64>,
}

impl EventContext for CompletedContext {
    fn event_type() -> HookEvent {
        HookEvent::Completed
    }
}

/// Context for error hook
/// All fields are read-only
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ErrorContext {
    /// Original URL
    pub url: String,
    /// Filename if known
    pub filename: Option<String>,
    /// Error message
    pub error: String,
    /// Retry count
    pub retry_count: u32,
    /// HTTP status code if applicable
    pub status_code: Option<u16>,
}

impl EventContext for ErrorContext {
    fn event_type() -> HookEvent {
        HookEvent::ErrorOccurred
    }
}

/// Context for progress hook
/// All fields are read-only
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ProgressContext {
    /// Original URL
    pub url: String,
    /// Filename
    pub filename: String,
    /// Downloaded bytes
    pub downloaded: u64,
    /// Total bytes (if known)
    pub total: Option<u64>,
    /// Download speed in bytes/sec
    pub speed: Option<f64>,
    /// Progress percentage (0-100); None when the total is unknown or zero
    pub percentage: Option<f32>,
}

impl ProgressContext {
    /// Percentage 0-100, or None when the total is unknown or zero.
    pub fn compute_percentage(downloaded: u64, total: Option<u64>) -> Option<f32> {
        match total {
            Some(t) if t > 0 => Some(((downloaded as f64 / t as f64) * 100.0).min(100.0) as f32),
            _ => None,
        }
    }
}

impl EventContext for ProgressContext {
    fn event_type() -> HookEvent {
        HookEvent::Progress
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn event_names_and_aliases() {
        assert_eq!(
            HookEvent::parse("beforeRequest"),
            Some(HookEvent::BeforeRequest)
        );
        assert_eq!(
            HookEvent::parse("onBeforeRequest"),
            Some(HookEvent::BeforeRequest)
        );
        assert_eq!(HookEvent::parse("completed"), Some(HookEvent::Completed));
        assert_eq!(HookEvent::parse("complete"), Some(HookEvent::Completed));
        assert_eq!(HookEvent::parse("invalid"), None);
        assert_eq!(HookEvent::BeforeRequest.name(), "beforeRequest");
        assert_eq!(HookEvent::Completed.name(), "completed");
    }

    #[test]
    fn only_the_waiting_hooks_are_sync() {
        assert!(HookEvent::BeforeRequest.is_sync());
        assert!(HookEvent::Completed.is_sync());
        assert!(!HookEvent::ErrorOccurred.is_sync());
        assert!(!HookEvent::Progress.is_sync());
    }

    #[test]
    fn compute_percentage_handles_known_and_unknown_totals() {
        assert_eq!(
            ProgressContext::compute_percentage(50, Some(200)),
            Some(25.0)
        );
        assert_eq!(ProgressContext::compute_percentage(0, Some(10)), Some(0.0));
        assert_eq!(ProgressContext::compute_percentage(10, None), None);
        assert_eq!(ProgressContext::compute_percentage(10, Some(0)), None);
        // Clamped when the server sends more than the advertised length.
        assert_eq!(
            ProgressContext::compute_percentage(300, Some(200)),
            Some(100.0)
        );
    }

    /// Every context uses the camelCase names scripts see and survives a trip
    /// through JSON.
    #[test]
    fn contexts_use_camel_case_and_round_trip() {
        let mut headers = HashMap::new();
        headers.insert("Referer".to_string(), "https://example.com".to_string());

        let ctx = BeforeRequestContext {
            url: "https://example.com/file.zip".to_string(),
            headers: headers.clone(),
            user_agent: Some("UA/1.0".to_string()),
            download_id: Some("test-id".to_string()),
        };
        let value = ctx.to_json().unwrap();
        assert_eq!(value["userAgent"], "UA/1.0");
        assert_eq!(value["downloadId"], "test-id");
        assert_eq!(value["headers"]["Referer"], "https://example.com");
        let back = BeforeRequestContext::from_json(value).unwrap();
        assert_eq!(back.url, ctx.url);
        assert_eq!(back.user_agent, ctx.user_agent);
        assert_eq!(back.download_id, ctx.download_id);

        // `downloadId` is omitted, not null, when unknown.
        let no_id = BeforeRequestContext {
            download_id: None,
            ..ctx
        };
        assert!(no_id.to_json().unwrap().get("downloadId").is_none());

        let ctx = HeadersReceivedContext {
            url: "https://example.com/file.zip".to_string(),
            status: 200,
            headers,
            content_length: Some(1024),
            etag: Some("\"abc123\"".to_string()),
            last_modified: None,
            content_type: Some("application/zip".to_string()),
        };
        let value = ctx.to_json().unwrap();
        assert_eq!(value["contentLength"], 1024);
        assert_eq!(value["contentType"], "application/zip");
        assert_eq!(value["lastModified"], json!(null));
        let back = HeadersReceivedContext::from_json(value).unwrap();
        assert_eq!(back.status, 200);
        assert_eq!(back.content_length, Some(1024));

        let ctx = AuthRequiredContext {
            url: "https://example.com/".to_string(),
            realm: Some("files".to_string()),
            username: None,
            password: None,
        };
        let value = ctx.to_json().unwrap();
        assert_eq!(value["username"], json!(null));
        let back = AuthRequiredContext::from_json(value).unwrap();
        assert_eq!(back.realm.as_deref(), Some("files"));

        let ctx = CompletedContext {
            url: "https://example.com/file.zip".to_string(),
            filename: "file.zip".to_string(),
            save_path: "/downloads".to_string(),
            new_filename: Some("renamed.zip".to_string()),
            move_to_path: Some("/archive".to_string()),
            size: 1024,
            duration: Some(5.5),
        };
        let value = ctx.to_json().unwrap();
        assert_eq!(value["savePath"], "/downloads");
        assert_eq!(value["newFilename"], "renamed.zip");
        assert_eq!(value["moveToPath"], "/archive");
        let back = CompletedContext::from_json(value).unwrap();
        assert_eq!(back.new_filename.as_deref(), Some("renamed.zip"));
        assert_eq!(back.move_to_path.as_deref(), Some("/archive"));

        let ctx = ErrorContext {
            url: "https://example.com/file.zip".to_string(),
            filename: Some("file.zip".to_string()),
            error: "Connection timeout".to_string(),
            retry_count: 2,
            status_code: Some(504),
        };
        let value = ctx.to_json().unwrap();
        assert_eq!(value["retryCount"], 2);
        assert_eq!(value["statusCode"], 504);
        let back = ErrorContext::from_json(value).unwrap();
        assert_eq!(back.error, "Connection timeout");
        assert_eq!(back.retry_count, 2);

        let ctx = ProgressContext {
            url: "https://example.com/file.zip".to_string(),
            filename: "file.zip".to_string(),
            downloaded: 512,
            total: Some(1024),
            speed: Some(1024.5),
            percentage: Some(50.0),
        };
        let value = ctx.to_json().unwrap();
        assert_eq!(value["downloaded"], 512);
        assert_eq!(value["percentage"], 50.0);
        let back = ProgressContext::from_json(value).unwrap();
        assert_eq!(back.speed, Some(1024.5));
    }
}
