//! JSON-lines logging into `logs/app-YYYY-MM-DD.jsonl`.
//!
//! Each line has this shape:
//! `{"time":"<RFC3339 UTC>","level":"INFO","msg":"...","<field>":<value>}`.

use crate::paths::ConfigDir;
use anyhow::{Context, Result, bail};
use chrono::{DateTime, NaiveDate, SecondsFormat, Utc};
use serde_json::{Map, Value};
use std::fmt;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, PoisonError};
use tracing::field::{Field, Visit};
use tracing::{Event, Subscriber};
use tracing_subscriber::filter::LevelFilter;
use tracing_subscriber::fmt::format::Writer;
use tracing_subscriber::fmt::{FmtContext, FormatEvent, FormatFields, MakeWriter};
use tracing_subscriber::prelude::*;
use tracing_subscriber::registry::LookupSpan;

const FILE_PREFIX: &str = "app-";
const FILE_SUFFIX: &str = ".jsonl";

/// Source of the current time. It picks the daily file and stamps each line,
/// and tests replace it to cross midnight.
pub type Clock = Arc<dyn Fn() -> DateTime<Utc> + Send + Sync>;

/// Severity of a log line, ordered from least to most severe.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum LogLevel {
    Trace,
    Debug,
    Info,
    Warn,
    Error,
}

impl LogLevel {
    /// The name written to files.
    pub fn as_str(self) -> &'static str {
        match self {
            Self::Trace => "TRACE",
            Self::Debug => "DEBUG",
            Self::Info => "INFO",
            Self::Warn => "WARN",
            Self::Error => "ERROR",
        }
    }
}

/// One parsed log line.
#[derive(Clone, Debug, PartialEq)]
pub struct Entry {
    pub time: DateTime<Utc>,
    pub level: LogLevel,
    pub message: String,
    /// Every key other than `time`, `level`, and `msg`.
    pub attrs: Map<String, Value>,
}

/// Accepts `trace`, `debug`, `info`, `warn`/`warning`, and `error` in any case.
pub fn parse_level(s: &str) -> Result<LogLevel> {
    let s = s.trim();
    let level = match s.to_ascii_lowercase().as_str() {
        "trace" => LogLevel::Trace,
        "debug" => LogLevel::Debug,
        "info" => LogLevel::Info,
        "warn" | "warning" => LogLevel::Warn,
        "error" => LogLevel::Error,
        _ => bail!("unknown log level {s:?}"),
    };
    Ok(level)
}

/// Parses one line in the format that [`init`] writes. Any other text is an
/// error so that a caller can print such lines unchanged.
pub fn parse_line(line: &str) -> Result<Entry> {
    let mut attrs: Map<String, Value> =
        serde_json::from_str(line).context("parse log line: not a single JSON object")?;

    let Some(Value::String(time)) = attrs.remove("time") else {
        bail!("parse log line: missing \"time\"");
    };
    let time = DateTime::parse_from_rfc3339(&time)
        .context("parse log line: invalid time")?
        .with_timezone(&Utc);
    let Some(Value::String(level)) = attrs.remove("level") else {
        bail!("parse log line: missing \"level\"");
    };
    let level = parse_level(&level).context("parse log line")?;
    let Some(Value::String(message)) = attrs.remove("msg") else {
        bail!("parse log line: missing \"msg\"");
    };

    Ok(Entry {
        time,
        level,
        message,
        attrs,
    })
}

/// File name for the UTC day containing `t`.
pub fn file_name(t: DateTime<Utc>) -> String {
    day_file_name(t.date_naive())
}

fn day_file_name(day: NaiveDate) -> String {
    format!("{FILE_PREFIX}{}{FILE_SUFFIX}", day.format("%Y-%m-%d"))
}

/// Path of the newest app log file in the logs directory, if there is one. The
/// date in the name sorts chronologically, so the greatest name is the newest.
pub fn current_file(dir: &ConfigDir) -> io::Result<Option<PathBuf>> {
    let logs = dir.logs_dir();
    let entries = match fs::read_dir(&logs) {
        Ok(entries) => entries,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(e),
    };
    let mut newest: Option<String> = None;
    for entry in entries {
        let entry = entry?;
        let name = entry.file_name().to_string_lossy().into_owned();
        if name.starts_with(FILE_PREFIX)
            && name.ends_with(FILE_SUFFIX)
            && !entry.file_type()?.is_dir()
            && newest.as_ref().is_none_or(|n| name > *n)
        {
            newest = Some(name);
        }
    }
    Ok(newest.map(|name| logs.join(name)))
}

struct DailyFileInner {
    dir: PathBuf,
    clock: Clock,
    current: Mutex<Option<(NaiveDate, File)>>,
}

/// Appends to `app-YYYY-MM-DD.jsonl` and reopens when the UTC day changes, so
/// a long-running daemon switches files at midnight UTC. Clones share one
/// file handle; each write is a single append under a lock, so lines from
/// different threads do not interleave.
#[derive(Clone)]
pub struct DailyFile(Arc<DailyFileInner>);

impl DailyFile {
    /// Creates `dir` if needed and opens today's file now, so a failure shows
    /// up at start-up instead of silently dropping every later line.
    pub fn new(dir: PathBuf, clock: Clock) -> io::Result<Self> {
        fs::create_dir_all(&dir)?;
        let file = Self(Arc::new(DailyFileInner {
            dir,
            clock,
            current: Mutex::new(None),
        }));
        file.0.write(&[])?;
        Ok(file)
    }
}

impl DailyFileInner {
    fn write(&self, buf: &[u8]) -> io::Result<usize> {
        let now = (self.clock)();
        let day = now.date_naive();
        let mut current = self.current.lock().unwrap_or_else(PoisonError::into_inner);
        let file = match &mut *current {
            Some((open_day, file)) if *open_day == day => file,
            slot => {
                let opened = open_append(&self.dir.join(file_name(now)))?;
                &mut slot.insert((day, opened)).1
            }
        };
        file.write_all(buf)?;
        Ok(buf.len())
    }
}

fn open_append(path: &Path) -> io::Result<File> {
    OpenOptions::new().create(true).append(true).open(path)
}

impl Write for DailyFile {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        self.0.write(buf)
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

impl MakeWriter<'_> for DailyFile {
    type Writer = DailyFile;

    fn make_writer(&self) -> Self::Writer {
        self.clone()
    }
}

/// Event format that writes slog-style JSON lines. Event fields other than
/// `message` become top-level keys; span fields are not written.
pub struct SlogJson {
    clock: Clock,
}

impl<S, N> FormatEvent<S, N> for SlogJson
where
    S: Subscriber + for<'a> LookupSpan<'a>,
    N: for<'a> FormatFields<'a> + 'static,
{
    fn format_event(
        &self,
        _ctx: &FmtContext<'_, S, N>,
        mut writer: Writer<'_>,
        event: &Event<'_>,
    ) -> fmt::Result {
        writer.write_str(&render_line((self.clock)(), event))
    }
}

/// Collects an event's fields; `message` is kept apart because it becomes `msg`.
#[derive(Default)]
struct FieldVisitor {
    message: String,
    fields: Vec<(&'static str, Value)>,
}

impl FieldVisitor {
    fn text(&mut self, field: &Field, text: String) {
        if field.name() == "message" {
            self.message = text;
        } else {
            self.fields.push((field.name(), Value::String(text)));
        }
    }
}

impl Visit for FieldVisitor {
    fn record_debug(&mut self, field: &Field, value: &dyn fmt::Debug) {
        self.text(field, format!("{value:?}"));
    }

    fn record_str(&mut self, field: &Field, value: &str) {
        self.text(field, value.to_owned());
    }

    fn record_error(&mut self, field: &Field, value: &(dyn std::error::Error + 'static)) {
        self.text(field, value.to_string());
    }

    fn record_i64(&mut self, field: &Field, value: i64) {
        self.fields.push((field.name(), value.into()));
    }

    fn record_u64(&mut self, field: &Field, value: u64) {
        self.fields.push((field.name(), value.into()));
    }

    fn record_bool(&mut self, field: &Field, value: bool) {
        self.fields.push((field.name(), value.into()));
    }

    fn record_f64(&mut self, field: &Field, value: f64) {
        // JSON has no NaN or infinity.
        let value = serde_json::Number::from_f64(value)
            .map_or_else(|| Value::String(value.to_string()), Value::Number);
        self.fields.push((field.name(), value));
    }
}

/// One complete line, including the trailing newline.
fn render_line(now: DateTime<Utc>, event: &Event<'_>) -> String {
    let mut visitor = FieldVisitor::default();
    event.record(&mut visitor);

    let time = Value::String(now.to_rfc3339_opts(SecondsFormat::AutoSi, true));
    let msg = Value::String(visitor.message);
    let level = event.metadata().level().as_str();
    // `Value`'s Display is compact JSON, which also does the string escaping.
    let mut line = format!(r#"{{"time":{time},"level":"{level}","msg":{msg}"#);
    for (name, value) in visitor.fields {
        line.push(',');
        line.push_str(&Value::String(name.to_owned()).to_string());
        line.push(':');
        line.push_str(&value.to_string());
    }
    line.push_str("}\n");
    line
}

/// INFO by default, TRACE with `-v`.
fn level_filter(verbose: bool) -> LevelFilter {
    if verbose {
        LevelFilter::TRACE
    } else {
        LevelFilter::INFO
    }
}

fn subscriber(file: DailyFile, clock: Clock, verbose: bool) -> impl Subscriber + Send + Sync {
    tracing_subscriber::registry().with(
        tracing_subscriber::fmt::layer()
            .event_format(SlogJson { clock })
            .with_writer(file)
            .with_filter(level_filter(verbose)),
    )
}

/// Installs the file logger as the global subscriber and a panic hook that logs
/// panics. Call it once per process.
pub fn init(dir: &ConfigDir, verbose: bool) -> Result<()> {
    let clock: Clock = Arc::new(Utc::now);
    let file = DailyFile::new(dir.logs_dir(), clock.clone()).context("open log file")?;
    tracing::subscriber::set_global_default(subscriber(file, clock, verbose))
        .context("install logger")?;
    // The graphics crates report through the `log` crate. Their lower levels
    // tell about every frame.
    tracing_log::LogTracer::builder()
        .with_max_level(tracing_log::log::LevelFilter::Warn)
        .init()
        .context("connect the log crate")?;

    // Panics otherwise only reach stderr, which the TUI's alternate screen hides.
    let default_hook = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        tracing::error!(
            thread = std::thread::current().name().unwrap_or("<unnamed>"),
            panic = %info,
            stack = %std::backtrace::Backtrace::force_capture(),
            "panic"
        );
        default_hook(info);
    }));
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::paths::{Lookup, resolve};
    use chrono::TimeZone;
    use pretty_assertions::assert_eq;
    use tempfile::TempDir;
    use tracing::callsite::{Callsite, Identifier};
    use tracing::field::{FieldSet, Value as TracingValue};
    use tracing::metadata::Kind;
    use tracing::subscriber::Interest;
    use tracing::{Dispatch, Level, Metadata};

    /// Builds a `Dispatch` over the real subscriber and sends it an event built
    /// by hand. This calls `enabled` and `event` directly, so no global or
    /// thread-local default subscriber is involved and tests running in
    /// parallel cannot interfere (the `tracing` macros consult process-wide
    /// callsite caches).
    macro_rules! emit {
        ($dispatch:expr, $level:expr, $msg:expr $(, $name:literal = $value:expr)* $(,)?) => {{
            struct TestCallsite;
            static CALLSITE: TestCallsite = TestCallsite;
            static META: Metadata<'static> = Metadata::new(
                "test event",
                "dwso::test",
                $level,
                None,
                None,
                None,
                FieldSet::new(&["message" $(, $name)*], Identifier(&CALLSITE)),
                Kind::EVENT,
            );
            impl Callsite for TestCallsite {
                fn set_interest(&self, _: Interest) {}
                fn metadata(&self) -> &Metadata<'_> {
                    &META
                }
            }
            let fields = META.fields();
            let values = [
                (&fields.field("message").unwrap(), Some(&$msg as &dyn TracingValue)),
                $((&fields.field($name).unwrap(), Some(&$value as &dyn TracingValue)),)*
            ];
            let value_set = fields.value_set(&values);
            if $dispatch.enabled(&META) {
                $dispatch.event(&Event::new(&META, &value_set));
            }
        }};
    }

    fn at(s: &str) -> DateTime<Utc> {
        DateTime::parse_from_rfc3339(s).unwrap().with_timezone(&Utc)
    }

    fn config_dir() -> (TempDir, ConfigDir) {
        let tmp = TempDir::new().unwrap();
        let dir = resolve(&Lookup {
            cli_override: Some(tmp.path()),
            ..Lookup::default()
        })
        .unwrap();
        (tmp, dir)
    }

    fn fixed_clock(t: &Arc<Mutex<DateTime<Utc>>>) -> Clock {
        let t = t.clone();
        Arc::new(move || *t.lock().unwrap())
    }

    fn dispatch(dir: &ConfigDir, clock: Clock, verbose: bool) -> Dispatch {
        let file = DailyFile::new(dir.logs_dir(), clock.clone()).unwrap();
        Dispatch::new(subscriber(file, clock, verbose))
    }

    fn read_lines(path: &Path) -> Vec<String> {
        fs::read_to_string(path)
            .unwrap()
            .lines()
            .map(str::to_owned)
            .collect()
    }

    #[test]
    fn line_has_time_level_msg_and_top_level_fields() {
        let (_tmp, dir) = config_dir();
        let now = Arc::new(Mutex::new(at("2026-03-04T23:00:00.5Z")));
        let d = dispatch(&dir, fixed_clock(&now), false);

        emit!(
            d,
            Level::INFO,
            "hello",
            "folder" = "movies",
            "count" = 3_i64,
            "ok" = true
        );

        let lines = read_lines(&dir.logs_dir().join("app-2026-03-04.jsonl"));
        assert_eq!(lines.len(), 1, "{lines:?}");
        assert_eq!(
            lines[0],
            r#"{"time":"2026-03-04T23:00:00.500Z","level":"INFO","msg":"hello","folder":"movies","count":3,"ok":true}"#
        );
        let e = parse_line(&lines[0]).unwrap();
        assert_eq!(e.level, LogLevel::Info);
        assert_eq!(e.message, "hello");
        assert_eq!(e.time, at("2026-03-04T23:00:00.5Z"));
        assert_eq!(e.attrs["folder"], "movies");
        assert_eq!(e.attrs["count"], 3);
        assert_eq!(e.attrs["ok"], true);
        assert_eq!(e.attrs.len(), 3);
    }

    #[test]
    fn awkward_values_stay_valid_json() {
        let (_tmp, dir) = config_dir();
        let now = Arc::new(Mutex::new(at("2026-03-04T00:00:00Z")));
        let d = dispatch(&dir, fixed_clock(&now), false);

        emit!(
            d,
            Level::ERROR,
            "quote \" and\nnewline",
            "nan" = f64::NAN,
            "ratio" = 0.5_f64,
            "big" = u64::MAX
        );

        let lines = read_lines(&dir.logs_dir().join("app-2026-03-04.jsonl"));
        assert_eq!(lines.len(), 1, "{lines:?}");
        let e = parse_line(&lines[0]).unwrap();
        assert_eq!(e.level, LogLevel::Error);
        assert_eq!(e.message, "quote \" and\nnewline");
        assert_eq!(e.attrs["nan"], "NaN");
        assert_eq!(e.attrs["ratio"], 0.5);
        assert_eq!(e.attrs["big"], u64::MAX);
    }

    #[test]
    fn info_by_default_trace_only_with_verbose() {
        for (verbose, want) in [
            (false, vec!["INFO", "WARN"]),
            (true, vec!["TRACE", "DEBUG", "INFO", "WARN"]),
        ] {
            let (_tmp, dir) = config_dir();
            let now = Arc::new(Mutex::new(at("2026-03-04T10:00:00Z")));
            let d = dispatch(&dir, fixed_clock(&now), verbose);

            emit!(d, Level::TRACE, "t");
            emit!(d, Level::DEBUG, "d");
            emit!(d, Level::INFO, "i");
            emit!(d, Level::WARN, "w");

            let lines = read_lines(&dir.logs_dir().join("app-2026-03-04.jsonl"));
            let levels: Vec<_> = lines
                .iter()
                .map(|l| parse_line(l).unwrap().level.as_str())
                .collect();
            assert_eq!(levels, want, "verbose = {verbose}");
        }
        assert_eq!(level_filter(false), LevelFilter::INFO);
        assert_eq!(level_filter(true), LevelFilter::TRACE);
    }

    #[test]
    fn crossing_utc_midnight_switches_file() {
        let (_tmp, dir) = config_dir();
        let now = Arc::new(Mutex::new(at("2026-03-04T23:59:00Z")));
        let d = dispatch(&dir, fixed_clock(&now), false);

        emit!(d, Level::INFO, "before midnight");
        *now.lock().unwrap() = at("2026-03-05T00:01:00Z");
        emit!(d, Level::INFO, "after midnight");
        emit!(d, Level::INFO, "after midnight again");

        let first = read_lines(&dir.logs_dir().join("app-2026-03-04.jsonl"));
        let second = read_lines(&dir.logs_dir().join("app-2026-03-05.jsonl"));
        assert_eq!(first.len(), 1, "{first:?}");
        assert_eq!(second.len(), 2, "{second:?}");
        assert_eq!(parse_line(&second[0]).unwrap().message, "after midnight");

        let current = current_file(&dir).unwrap().unwrap();
        assert_eq!(current.file_name().unwrap(), "app-2026-03-05.jsonl");
    }

    #[test]
    fn file_name_uses_the_utc_day() {
        // 02:00 on the 5th in UTC+9 is still the 4th in UTC.
        let t = DateTime::parse_from_rfc3339("2026-03-05T02:00:00+09:00").unwrap();
        assert_eq!(file_name(t.with_timezone(&Utc)), "app-2026-03-04.jsonl");
        let t = Utc.with_ymd_and_hms(2026, 1, 2, 0, 0, 0).unwrap();
        assert_eq!(file_name(t), "app-2026-01-02.jsonl");
    }

    #[test]
    fn concurrent_writes_do_not_interleave() {
        let (_tmp, dir) = config_dir();
        let now = Arc::new(Mutex::new(at("2026-03-04T10:00:00Z")));
        let file = DailyFile::new(dir.logs_dir(), fixed_clock(&now)).unwrap();
        const WORKERS: usize = 8;
        const EACH: usize = 200;

        std::thread::scope(|s| {
            for w in 0..WORKERS {
                let mut file = file.make_writer();
                s.spawn(move || {
                    for i in 0..EACH {
                        let line =
                            format!(r#"{{"worker":{w},"i":{i},"pad":"{}"}}"#, "x".repeat(300));
                        file.write_all(format!("{line}\n").as_bytes()).unwrap();
                    }
                });
            }
        });

        let lines = read_lines(&dir.logs_dir().join("app-2026-03-04.jsonl"));
        assert_eq!(lines.len(), WORKERS * EACH);
        for line in &lines {
            serde_json::from_str::<Value>(line).unwrap();
        }
    }

    #[test]
    fn new_creates_the_logs_directory_and_todays_file() {
        let (_tmp, dir) = config_dir();
        assert!(!dir.logs_dir().exists());
        let now = Arc::new(Mutex::new(at("2026-03-04T10:00:00Z")));
        DailyFile::new(dir.logs_dir(), fixed_clock(&now)).unwrap();
        assert!(dir.logs_dir().join("app-2026-03-04.jsonl").is_file());
    }

    #[test]
    fn current_file_picks_the_newest_app_log() {
        let (_tmp, dir) = config_dir();
        assert_eq!(current_file(&dir).unwrap(), None, "no logs directory");

        fs::create_dir_all(dir.logs_dir()).unwrap();
        assert_eq!(current_file(&dir).unwrap(), None, "empty logs directory");

        for name in [
            "app-2026-03-04.jsonl",
            "app-2026-03-05.jsonl",
            "app-2026-03-03.jsonl",
            "zz-other.jsonl",
            "app-2026-04-01.txt",
        ] {
            fs::write(dir.logs_dir().join(name), "").unwrap();
        }
        fs::create_dir(dir.logs_dir().join("app-2026-12-31.jsonl")).unwrap();
        assert_eq!(
            current_file(&dir).unwrap(),
            Some(dir.logs_dir().join("app-2026-03-05.jsonl"))
        );
    }

    #[test]
    fn parse_line_reads_fractional_seconds_and_nested_attrs() {
        let e = parse_line(
            r#"{"time":"2026-01-02T03:04:05.123456789Z","level":"WARN","msg":"x","k":1}"#,
        )
        .unwrap();
        assert_eq!(
            e.time,
            Utc.with_ymd_and_hms(2026, 1, 2, 3, 4, 5).unwrap()
                + chrono::Duration::nanoseconds(123_456_789)
        );
        assert_eq!(e.level, LogLevel::Warn);
        assert_eq!(e.message, "x");
        assert_eq!(e.attrs.len(), 1);
        assert_eq!(e.attrs["k"], 1);

        let e = parse_line(
            r#"{"time":"2026-03-04T10:11:12.5Z","level":"INFO","msg":"slow","g":{"a":"b"}}"#,
        )
        .unwrap();
        assert_eq!(e.attrs["g"]["a"], "b");
    }

    #[test]
    fn parse_line_rejects_other_text() {
        for bad in [
            "",
            "plain text",
            "[1]",
            "null",
            r#"{"level":"INFO","msg":"x"}"#,
            r#"{"time":"2026-03-04T10:11:12Z","level":"LOUD","msg":"x"}"#,
            r#"{"time":"2026-03-04T10:11:12Z","level":"INFO"}"#,
            r#"{"time":"yesterday","level":"INFO","msg":"x"}"#,
            r#"{"time":"2026-03-04T10:11:12Z","level":"INFO","msg":"x"} trailing"#,
        ] {
            assert!(parse_line(bad).is_err(), "parsed {bad:?}");
        }
    }

    #[test]
    fn parse_level_accepts_names_in_any_case() {
        for (input, want) in [
            ("trace", LogLevel::Trace),
            ("TRACE", LogLevel::Trace),
            ("debug", LogLevel::Debug),
            ("Info", LogLevel::Info),
            ("warn", LogLevel::Warn),
            ("warning", LogLevel::Warn),
            ("ERROR", LogLevel::Error),
        ] {
            assert_eq!(parse_level(input).unwrap(), want, "{input}");
        }
        assert!(parse_level("loud").is_err());
        assert!(LogLevel::Trace < LogLevel::Debug && LogLevel::Warn < LogLevel::Error);
        assert_eq!(LogLevel::Trace.as_str(), "TRACE");
    }
}
