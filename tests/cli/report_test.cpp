#include "cli/report.h"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/uuid.h"
#include "cli/error.h"
#include "cli/report_json.h"
#include "model/completion_log.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/task.h"

namespace dwso {
namespace {

const std::string kId = "0b7e5c52-4a0e-4f7a-9d2b-3c1f9a6e8d10";
const std::string kOtherId = "1c8f6d63-5b1f-4a8b-ae3c-4d2a0b7f9e21";

DownloadTask task() {
    return {.id = Uuid::parse(kId).value(),
            .url = "https://example.com/a.bin",
            .filename = "a.bin",
            .save_path = "downloads",
            .folder_id = "folder-1",
            .created_at = parseTimestamp("2026-12-27T01:02:03Z").value()};
}

// A task with credentials and a header that is none.
DownloadTask taskWithSecrets() {
    DownloadTask with = task();
    with.headers = {{"Cookie", "sid=SECRET"}, {"Referer", "https://example.org/ref"}, {"X-Api-Key", "SECRET-KEY"}};
    return with;
}

Config configWithSecrets() {
    Config config = defaultConfig("downloads");
    config.folders["folder-1"] = {
            .name = "default",
            .save_path = "downloads",
            .default_headers = {{"Cookie", "sid=SECRET"}, {"X-Api-Key", "SECRET-KEY"}, {"X-Plain", "visible"}}};
    return config;
}

void checkMasked(const std::string& text) {
    INFO(text);
    CHECK_FALSE(text.contains("SECRET"));
    CHECK(text.contains("Cookie"));
    CHECK(text.contains("X-Api-Key"));
    CHECK(text.contains("<redacted>"));
}

TEST_CASE("The line of a list shows the percentage when the size is known and else the bytes") {
    DownloadTask a = task();
    a.downloaded = 512;
    CHECK(listText(std::vector{a}) == "⏸ " + kId + " [512 B] a.bin\n");
    a.size = 1024;
    a.status = DownloadStatus::Downloading;
    CHECK(listText(std::vector{a}) == "⬇ " + kId + " [50%] a.bin\n");
}

TEST_CASE("The status block shows no progress when nothing was downloaded") {
    const std::string text = statusText(task(), false);
    CHECK(text.contains("Status: Pending\n"));
    CHECK_FALSE(text.contains("Downloaded:"));
    CHECK_FALSE(text.contains("Progress:"));
}

TEST_CASE("The status block shows the size, the progress and the folder of a partial download") {
    DownloadTask a = task();
    a.size = 2048;
    a.downloaded = 1024;
    a.resume_supported = true;
    CHECK(statusText(a, true) == "ID: " + kId +
                                         "\nURL: https://example.com/a.bin\nFilename: a.bin\nFolder: folder-1\n"
                                         "Status: Pending\nSize: 2.00 KB\nDownloaded: 1.00 KB\nProgress: 50%\n"
                                         "Resume: Supported\nCreated: " +
                                         localTimeText(a.created_at) + "\n\n(from history)\n");
}

TEST_CASE("An empty list has a message and stays an array as JSON") {
    CHECK(listText({}) == "No downloads in queue.\n");
    CHECK(listJson({}) == "[]\n");
}

TEST_CASE("Only the values of sensitive headers are masked") {
    const DownloadTask masked = maskedTask(taskWithSecrets());
    CHECK(masked.headers.at("Cookie") == "<redacted>");
    CHECK(masked.headers.at("X-Api-Key") == "<redacted>");
    CHECK(masked.headers.at("Referer") == "https://example.org/ref");
}

TEST_CASE("The exit code of add follows what was queued and why not") {
    const AddedTask added{.id = Uuid::parse(kId).value(),
                          .url = "https://example.com/a",
                          .folder_id = "f",
                          .start_error = "could not start"};
    const auto code = [](std::vector<AddedTask> queued, std::vector<SkippedUrl> skipped) {
        return addReport({.added = std::move(queued), .skipped = std::move(skipped)}, false, false).code;
    };
    // A start that failed is only a warning: the task is queued.
    CHECK(code({added}, {{.url = "u", .reason = "duplicate"}}) == 0);
    CHECK(code({}, {{.url = "u", .reason = "invalid_url"}}) == 3);
    CHECK(code({}, {{.url = "u", .reason = "duplicate"}}) == 1);
    CHECK(code({}, {}) == 1);
}

TEST_CASE("Add names what was not started and not queued on standard error, in every form") {
    const response::Added reply{.added = {{.id = Uuid::parse(kId).value(),
                                           .url = "https://example.com/a",
                                           .folder_id = "f",
                                           .start_error = "no slot"}},
                                .skipped = {{.url = "https://example.com/b", .reason = "duplicate"},
                                            {.url = "c", .reason = "invalid_url"}}};
    const std::string errors =
            "Warning: could not start https://example.com/a: no slot\n"
            "Skipped duplicate URL: https://example.com/b\nSkipping invalid URL: c\n";
    CHECK(addReport(reply, false, false).output == "Added download: https://example.com/a (ID: " + kId + ")\n");
    CHECK(addReport(reply, true, false).output == kId + "\n");
    CHECK(addReport(reply, false, false).errors == errors);
    CHECK(addReport(reply, true, false).errors == errors);
    CHECK(addReport(reply, false, true).errors == errors);
}

TEST_CASE("The line of progress of start --wait is written over itself") {
    DownloadTask a = task();
    a.downloaded = 1024;
    CHECK(progressText(a) == "\rDownloaded: 1.00 KB   ");
    a.size = 4096;
    CHECK(progressText(a) == "\r[ 25%] 1.00 KB / 4.00 KB   ");
    CHECK(retryText(0) == "\nRetrying (attempt 1)...\n");
}

TEST_CASE("The warnings name each file that did not load") {
    CHECK(loadWarningText(std::nullopt, std::nullopt).empty());
    CHECK(loadWarningText("parse config.toml", std::nullopt) ==
          "Warning: parse config.toml\nUsing the default configuration; commands that save are refused until "
          "config.toml is fixed.\n");
    CHECK(loadWarningText(std::nullopt, "parse queue.json") ==
          "Warning: parse queue.json\nStarting with an empty queue; commands that save are refused until queue.json "
          "is fixed.\n");
}

TEST_CASE("Folders are listed by name and then by key") {
    Config config = defaultConfig("downloads");
    config.folders["b"] = {.name = "videos", .save_path = "v", .scripts_enabled = false, .max_concurrent = 2};
    config.folders["c"] = {.name = "default", .save_path = "d", .auto_start_downloads = true};
    config.folders["a"] = {.name = "videos", .save_path = "w"};
    CHECK(folderListText(config) ==
          "Folders (3 total)\n\n"
          "Name: default\n  ID: c\n  Path: d\n  Auto-Date Directory: false\n  Auto-Start: true\n\n"
          "Name: videos\n  ID: a\n  Path: w\n  Auto-Date Directory: false\n  Auto-Start: false\n\n"
          "Name: videos\n  ID: b\n  Path: v\n  Auto-Date Directory: false\n  Auto-Start: false\n"
          "  Scripts: disabled\n  Max Concurrent: 2\n\n");
}

TEST_CASE("The history shows the outcome, the folder, the duration and the error of each entry") {
    CHECK(historyText({}) == "No completion history found\n");
    const std::vector<CompletedEntry> entries = {
            {.filename = "a.bin", .folder_id = "f", .duration_secs = 10.0, .status = "completed"},
            {.filename = "b.bin", .folder_id = "g", .status = "error", .error_message = "HTTP 404"}};
    CHECK(historyText(entries) ==
          "Completion History (2 entries)\n\n✓ a.bin [f] 10.0s\n✗ b.bin [g] N/A\n  Error: HTTP 404\n");
}

TEST_CASE("The statistics give an average only when something was completed") {
    Statistics statistics{.total = 2, .pending = 1, .paused = 1, .total_bytes = 2048, .downloaded_bytes = 512};
    CHECK(statisticsText(statistics) ==
          "Download Statistics\n\nQueue:\n  Total: 2\n  Pending: 1\n  Downloading: 0\n  Paused: 1\n  Completed: 0\n"
          "  Error: 0\n\nBytes:\n  Total: 2.00 KB\n  Downloaded: 512 B\n\nHistory (all-time):\n  Completed: 0\n"
          "  Errors: 0\n");
    statistics.history_completed = 3;
    statistics.average_duration_secs = 2.5;
    CHECK(statisticsText(statistics).ends_with("  Completed: 3\n  Errors: 0\n  Avg Duration: 2.5s\n"));
}

TEST_CASE("The folder slots count the downloading tasks of each folder") {
    DownloadTask a = task();
    a.status = DownloadStatus::Downloading;
    DownloadTask b = task();
    b.id = Uuid::parse(kOtherId).value();
    CHECK(folderSlotsText(std::vector{a, b}) == "Folder Slot States\n\nFolder: folder-1 (Total: 2, Active: 1)\n  " +
                                                        kId + " - a.bin (Downloading)\n  " + kOtherId +
                                                        " - a.bin (Pending)\n\n");
}

TEST_CASE("The checks list their issues by number") {
    const std::vector<std::string> issues = {"one", "two"};
    CHECK(validationText({}) == "Validating Configuration...\n\n✓ Configuration is valid\n");
    CHECK(validationText(issues) ==
          "Validating Configuration...\n\n✗ Configuration has 2 issue(s):\n\n1. one\n2. two\n");
    CHECK(queueCheckText(3, {}) == "Queue Integrity Check\n\nTotal Tasks: 3\n\n✓ Queue is valid\n");
    CHECK(queueCheckText(3, issues) ==
          "Queue Integrity Check\n\nTotal Tasks: 3\n\n✗ Found 2 issue(s):\n\n1. one\n2. two\n");
}

TEST_CASE("The status block shows no header") { CHECK_FALSE(statusText(taskWithSecrets(), false).contains("SECRET")); }

TEST_CASE("list --json masks the credentials of headers") { checkMasked(listJson(std::vector{taskWithSecrets()})); }

TEST_CASE("status --json masks the credentials of headers unless they are asked for") {
    checkMasked(taskJson(taskWithSecrets(), false));
    const std::string shown = taskJson(taskWithSecrets(), true);
    CHECK(shown.contains("sid=SECRET"));
    CHECK(shown.contains("SECRET-KEY"));
}

TEST_CASE("wait --json masks the credentials of headers") {
    checkMasked(waitedJson({.outcome = WaitOutcome::Completed, .task = taskWithSecrets()}));
}

TEST_CASE("modify masks the credentials of headers") { checkMasked(modifiedText(taskWithSecrets())); }

TEST_CASE("debug task masks the credentials of headers") { checkMasked(debugTaskText(taskWithSecrets())); }

TEST_CASE("config show masks the credentials of the headers of folders") {
    checkMasked(configText(configWithSecrets()).value());
}

TEST_CASE("config show --json masks the credentials of the headers of folders") {
    checkMasked(configJson(configWithSecrets()));
}

TEST_CASE("folder show masks the credentials of headers") {
    checkMasked(folderShowText(configWithSecrets().folders.at("folder-1")));
}

TEST_CASE("folder show --json masks the credentials of headers") {
    checkMasked(folderJson("folder-1", configWithSecrets().folders.at("folder-1")));
}

TEST_CASE("Replies and ends of a wait have their exit codes") {
    CHECK(exitCodeFor(ErrorCode::NotFound) == 2);
    CHECK(exitCodeFor(ErrorCode::InvalidInput) == 3);
    CHECK(exitCodeFor(ErrorCode::Unsupported) == 1);
    CHECK(exitCodeFor(ErrorCode::Internal) == 1);
    CHECK(exitCodeFor(WaitOutcome::Completed) == 0);
    CHECK(exitCodeFor(WaitOutcome::Failed) == 6);
    CHECK(exitCodeFor(WaitOutcome::Paused) == 7);
    CHECK(exitCodeFor(WaitOutcome::Removed) == 2);
    CHECK(exitCodeFor(WaitOutcome::Timeout) == 8);
}

}  // namespace
}  // namespace dwso
