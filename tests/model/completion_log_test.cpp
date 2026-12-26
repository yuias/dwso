#include "model/completion_log.h"

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>

#include "base/time.h"
#include "base/uuid.h"
#include "model/task.h"

namespace dwso {
namespace {

constexpr std::string_view kId = "3f2b8a52-8f6c-4d41-9b7e-5c1d2a6e9f10";

Timestamp timeOf(std::string_view text) {
    const auto time = parseTimestamp(text);
    REQUIRE(time);
    return *time;
}

DownloadTask completedTask() {
    return {.id = *Uuid::parse(kId),
            .url = "https://example.com/file.zip",
            .filename = "file.zip",
            .save_path = "downloads",
            .folder_id = "default",
            .size = 1'024'000,
            .status = DownloadStatus::Completed,
            .created_at = timeOf("2026-03-04T09:00:00Z"),
            .started_at = timeOf("2026-03-04T10:00:00Z"),
            .completed_at = timeOf("2026-03-04T10:05:00Z")};
}

std::optional<double> durationBetween(std::string_view start, std::string_view end) {
    DownloadTask task = completedTask();
    task.started_at = timeOf(start);
    task.completed_at = timeOf(end);
    return completedEntry(task).duration_secs;
}

TEST_CASE("A completion entry is one line with ten keys") {
    const CompletedEntry entry = completedEntry(completedTask());
    CHECK(entry.duration_secs == 300.0);
    CHECK(entry.status == "completed");
    CHECK(encodeCompleted(entry) ==
          R"({"id":"3f2b8a52-8f6c-4d41-9b7e-5c1d2a6e9f10","url":"https://example.com/file.zip","filename":"file.zip",)"
          R"("folder_id":"default","size":1024000,"started_at":"2026-03-04T10:00:00Z",)"
          R"("completed_at":"2026-03-04T10:05:00Z","duration_secs":300.0,"status":"completed","error_message":null})");
}

TEST_CASE("The unset values of a completion entry are written as null") {
    DownloadTask task = completedTask();
    task.size = std::nullopt;
    task.started_at = std::nullopt;
    task.completed_at = std::nullopt;
    task.status = DownloadStatus::Error;
    task.error_message = "boom\n\x01";
    const std::string line = encodeCompleted(completedEntry(task));
    CHECK(line ==
          R"({"id":"3f2b8a52-8f6c-4d41-9b7e-5c1d2a6e9f10","url":"https://example.com/file.zip","filename":"file.zip",)"
          R"("folder_id":"default","size":null,"started_at":null,"completed_at":null,"duration_secs":null,)"
          R"("status":"error","error_message":"boom\n\u0001"})");
    CHECK(decodeCompleted(line) == completedEntry(task));
}

TEST_CASE("The status of a completion entry is the name of the status of the task") {
    DownloadTask task = completedTask();
    const struct {
        DownloadStatus status;
        std::string_view name;
    } cases[] = {{DownloadStatus::Pending, "pending"}, {DownloadStatus::Downloading, "downloading"},
                 {DownloadStatus::Paused, "paused"},   {DownloadStatus::Completed, "completed"},
                 {DownloadStatus::Error, "error"},     {DownloadStatus::Deleted, "deleted"}};
    for (const auto& [status, name] : cases) {
        task.status = status;
        CHECK(completedEntry(task).status == name);
    }
}

TEST_CASE("The duration is the difference in whole milliseconds, cut off towards zero") {
    CHECK(durationBetween("2026-01-01T00:00:00Z", "2026-01-01T00:00:00.250999999Z") == 0.25);
    CHECK(durationBetween("2026-01-01T00:00:00.999999Z", "2026-01-01T00:00:01Z") == 0.0);
    CHECK(durationBetween("2026-01-01T00:00:00.9Z", "2026-01-01T00:00:02.1Z") == 1.2);
    CHECK(durationBetween("2026-01-01T00:00:00.250999999Z", "2026-01-01T00:00:00Z") == -0.25);
    CHECK(durationBetween("2026-01-01T00:00:01Z", "2026-01-01T00:00:00.999999Z") == 0.0);
    // Further apart than 64 bits of nanoseconds can hold.
    CHECK(durationBetween("1678-01-01T00:00:00Z", "2261-01-01T00:00:00Z") == 18'397'670'400.0);
}

TEST_CASE("A duration is written with the shortest digits and without an exponent") {
    CompletedEntry entry = completedEntry(completedTask());
    const struct {
        double value;
        std::string_view text;
    } cases[] = {{0.0, "0.0"},   {0.25, "0.25"},           {0.001, "0.001"},
                 {-1.5, "-1.5"}, {1000000.0, "1000000.0"}, {18'397'670'400.0, "18397670400.0"}};
    for (const auto& [value, text] : cases) {
        entry.duration_secs = value;
        const std::string line = encodeCompleted(entry);
        CHECK(line.contains(R"("duration_secs":)" + std::string(text) + ","));
        CHECK(decodeCompleted(line) == entry);
    }
}

TEST_CASE("The unset values of a completion entry may be missing") {
    const auto entry =
            decodeCompleted(R"({"id":"3f2b8a52-8f6c-4d41-9b7e-5c1d2a6e9f10","url":"u","filename":"f","folder_id":"d",)"
                            R"("status":"completed","added":true})");
    REQUIRE(entry);
    CHECK(*entry ==
          CompletedEntry{
                  .id = *Uuid::parse(kId), .url = "u", .filename = "f", .folder_id = "d", .status = "completed"});
}

TEST_CASE("A line that does not fit is an error") {
    const std::string line = encodeCompleted(completedEntry(completedTask()));
    for (const std::string_view key : {"id", "url", "filename", "folder_id", "status"}) {
        INFO(key);
        std::string without = line;
        const size_t start = without.find("\"" + std::string(key) + "\":");
        without.replace(start + 1, 1, "_");  // an unknown key in its place
        const auto entry = decodeCompleted(without);
        REQUIRE_FALSE(entry);
        CHECK(entry.error().message.starts_with("parse completion entry: missing_key "));
    }
    CHECK_FALSE(decodeCompleted(line + "x"));
    CHECK_FALSE(decodeCompleted(line.substr(0, line.size() - 1)));
    CHECK_FALSE(decodeCompleted(""));
}

}  // namespace
}  // namespace dwso
