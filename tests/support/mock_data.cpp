#include "support/mock_data.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/uuid.h"
#include "contract/translator.h"
#include "model/task.h"

namespace dwso {
namespace {

constexpr double kKib = 1024;
constexpr double kMib = 1024 * kKib;
constexpr double kGib = 1024 * kMib;

// Whole bytes of a size that the page writes with a unit.
uint64_t bytes(double amount, double unit) { return static_cast<uint64_t>(std::llround(amount * unit)); }

Uuid idOf(int number) {
    Uuid id;
    id.bytes[14] = static_cast<uint8_t>(number >> 8);
    id.bytes[15] = static_cast<uint8_t>(number);
    return id;
}

Row row(int number, std::string name, DownloadStatus status, std::optional<uint64_t> size, uint64_t downloaded) {
    Row out;
    out.id = idOf(number);
    out.url = "https://example.com/" + name;
    out.name = std::move(name);
    out.status = status;
    out.size = size;
    out.downloaded = downloaded;
    if (status == DownloadStatus::Error) out.retries = 3;
    return out;
}

// The speed is the average since the start, as the engine tells it, so a row agrees with itself and the speeds add up
// to the one of the status bar.
Row running(int number, std::string name, uint64_t size, uint64_t downloaded, uint64_t elapsed, uint64_t remaining) {
    Row out = row(number, std::move(name), DownloadStatus::Downloading, size, downloaded);
    out.in_flight = true;
    out.elapsed = elapsed;
    out.remaining = remaining;
    out.speed = static_cast<double>(downloaded) / static_cast<double>(elapsed);
    return out;
}

Row finished(int number, std::string name, DownloadStatus status, uint64_t size, uint64_t downloaded,
             std::optional<uint64_t> elapsed = std::nullopt) {
    Row out = row(number, std::move(name), status, size, downloaded);
    out.elapsed = elapsed;
    return out;
}

const std::shared_ptr<const Translator>& english() {
    static const auto translator = std::make_shared<const Translator>("en", LocaleOverrides{});
    return translator;
}

// A line of the log at a time of the local day, so that it reads the same in every time zone.
LogEntry line(LogLevel level, int hour, int minute, int second, std::string message) {
    using std::chrono::December;
    const std::chrono::sys_days day = std::chrono::year{2026} / December / 21;
    const Timestamp as_utc =
            day + std::chrono::hours(hour) + std::chrono::minutes(minute) + std::chrono::seconds(second);
    return {.timestamp = as_utc - localOffset(as_utc), .level = level, .message = std::move(message)};
}

}  // namespace

Snapshot emptyMockSnapshot() {
    Snapshot snapshot;
    snapshot.folders = {
            {.id = "k1", .name = "Movies", .save_path = R"(\\example-nas\media\Movies)"},
            {.id = "k2", .name = "Music", .save_path = R"(\\example-nas\media\Music)"},
            {.id = "k3", .name = "default", .save_path = R"(\\example-nas\media\Downloads)", .is_default = true}};
    snapshot.limit = 3;
    snapshot.gui.font_size = 12;
    snapshot.translator = english();
    return snapshot;
}

Snapshot mockSnapshot() {
    using enum DownloadStatus;
    Snapshot snapshot = emptyMockSnapshot();
    snapshot.folders[0].rows = {
            running(100,
                    "【公式配信】2026年度 全国高等学校総合体育大会 男子バスケットボール決勝 "
                    "ハイライト映像（字幕付き・完全版）_最終修正版_v3.mp4",
                    bytes(1.84, kGib), bytes(322.50, kMib), 195, 944),
            running(101, "documentary-s01e03-2160p.mkv", bytes(4.20, kGib), bytes(1.02, kGib), 552, 1720),
            running(102, "lecture-recording-2026-11.mp4", bytes(412.70, kMib), bytes(301.40, kMib), 170, 62),
            row(103, "concert-2025-live-1080p.mp4", Pending, std::nullopt, 0),
            row(104, "short-film-directors-cut.mp4", Pending, std::nullopt, 0),
            row(105, "family-trip-2025.mov", Paused, bytes(2.10, kGib), bytes(640.0, kMib)),
            row(106, "sample-video-4k.mkv", Error, std::nullopt, 0)};
    snapshot.folders[1].rows = {row(200, "album-2024-lossless.zip", Pending, std::nullopt, 0),
                                row(201, "podcast-episode-212.mp3", Paused, bytes(58.30, kMib), bytes(12.10, kMib))};
    snapshot.folders[2].rows = {row(300, "setup-1.2.0-x64.exe", Pending, std::nullopt, 0),
                                row(301, "scans-2026-03.zip", Paused, bytes(210.0, kMib), bytes(96.0, kMib)),
                                row(302, "broken-link.iso", Error, std::nullopt, 0)};
    snapshot.history = {
            finished(400, "notes.pdf", Completed, bytes(18.40, kMib), bytes(18.40, kMib), 11),
            finished(401, "Blender-4.5.2-windows-x64.msi", Completed, bytes(312.40, kMib), bytes(312.40, kMib), 125),
            finished(402, "FirefoxSetup.exe", Completed, bytes(56.20, kMib), bytes(56.20, kMib), 6),
            finished(403, "old-installer-1.9.1.exe", Deleted, bytes(74.20, kMib), bytes(14.80, kMib)),
            finished(404, "holiday-photos-2025.zip", Deleted, bytes(865.30, kMib), bytes(761.40, kMib))};
    // The status bar of the page offers to undo two deletions.
    snapshot.undo_batches = 2;
    snapshot.active = true;
    return snapshot;
}

Config mockConfig() {
    Config config = defaultConfig(R"(\\example-nas\media\Downloads)");
    config.download.max_concurrent_per_folder = 3;
    config.gui.font_size = 12;
    for (const FolderEntry& folder : emptyMockSnapshot().folders) {
        config.folders[folder.id] = {.name = folder.name, .save_path = folder.save_path};
    }
    config.scripts.files = {{"rename-by-date.js", false}};
    Folder& music = config.folders["k2"];
    music.auto_date_directory = true;
    music.scripts_enabled = false;
    music.default_headers = {{"Accept-Language", "en-US"}};
    Folder& downloads = config.folders["k3"];
    downloads.auto_start_downloads = true;
    downloads.prevent_duplicate_url = true;
    downloads.scripts_enabled = true;
    downloads.script_files = {{"notify-done.js", false}};
    downloads.max_concurrent = 2;
    downloads.referrer = Referrer{.policy = ReferrerPolicy::Custom, .custom = "https://example.com/"};
    downloads.default_headers = {{"Accept-Language", "en-US"}, {"Cookie", "sid=7f3a9c0b51d2e8a4"}};
    return config;
}

std::vector<std::string> mockScriptFiles() { return {"add-referer.js", "notify-done.js", "rename-by-date.js"}; }

FocusedTask mockFocus(const Row& row) {
    using enum LogLevel;
    FocusedTask focus;
    DownloadTask& task = focus.task;
    task.id = row.id;
    task.url = row.url;
    task.filename = row.name;
    task.status = row.status;
    task.size = row.size;
    task.downloaded = row.downloaded;
    // The record counts the failed attempts, the first one too.
    task.retry_count = row.status == DownloadStatus::Error ? row.retries + 1 : row.retries;
    // Without a start a download that is Downloading still waits for a slot.
    if (row.status == DownloadStatus::Downloading && !row.waiting) task.started_at = Timestamp{};
    focus.directory = R"(\\example-nas\media\Downloads)";

    if (row.name == "sample-video-4k.mkv") {
        task.url = "https://cdn.example.com/videos/sample-video-4k.mkv";
        focus.directory = R"(\\example-nas\media\Movies)";
        task.headers = {{"Referer", "https://example.com/watch"}, {"Cookie", "sid=7f3a9c0b51d2e8a4"}};
        task.error_message = "HTTP 404 - Not Found";
        task.last_status_code = 404;
        // As the engine writes it with the default settings: three retries, after 5, 10 and 20 seconds. Each attempt
        // is a fresh one because the empty file of the last one was removed.
        task.logs = {line(Info, 14, 2, 4, "Download task created in folder 'Movies'"),
                     line(Info, 14, 2, 4, "Starting download: " + task.url)};
        int second = 6;
        for (int attempt = 1; attempt <= 4; ++attempt) {
            task.logs.push_back(line(Info, 14, 2, second, "Server info: size=unknown, resume=false"));
            task.logs.push_back(line(Info, 14, 2, second, "Starting fresh download"));
            task.logs.push_back(line(Error, 14, 2, second,
                                     std::format("Download failed (attempt {}): HTTP 404 - Not Found", attempt)));
            if (attempt == 4) break;
            const int wait = 5 << (attempt - 1);
            task.logs.push_back(line(Info, 14, 2, second, std::format("Retrying in {} seconds...", wait)));
            second += wait;
        }
        task.logs.push_back(line(Error, 14, 2, second, "Max retries (3) exceeded"));
    } else if (row.name == "notes.pdf") {
        task.url = "https://example.com/notes.pdf";
        task.headers = {{"Referer", "https://example.com/docs"}, {"Accept-Language", "en-US"}};
        task.logs = {line(Info, 14, 11, 3, "Download task created in folder 'default'"),
                     line(Info, 14, 11, 5, "Starting download: " + task.url),
                     line(Info, 14, 11, 5, "Server info: size=19293798 bytes, resume=true"),
                     line(Info, 14, 11, 5, "Filename from server: notes.pdf"),
                     line(Info, 14, 11, 5, "Starting fresh download"),
                     line(Info, 14, 11, 16, "Download completed successfully: notes.pdf")};
    }
    task.save_path = focus.directory;
    return focus;
}

}  // namespace dwso
