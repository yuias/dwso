#include "model/completion_log.h"

#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "base/error.h"
#include "base/time.h"
#include "base/uuid.h"
#include "model/json.h"
#include "model/task.h"

namespace dwso {

// See the same namespace in queue_file.cpp.
namespace wire {

// CompletedEntry as it is written: glaze writes a whole float without `.0`, so the duration is made here.
struct Completed {
    Uuid id{};
    std::string_view url{};
    std::string_view filename{};
    std::string_view folder_id{};
    std::optional<uint64_t> size = std::nullopt;
    std::optional<Timestamp> started_at = std::nullopt;
    std::optional<Timestamp> completed_at = std::nullopt;
    std::optional<glz::raw_json> duration_secs = std::nullopt;
    std::string_view status{};
    std::optional<std::string> error_message = std::nullopt;
};

}  // namespace wire

namespace {

std::string_view statusText(DownloadStatus status) {
    switch (status) {
        case DownloadStatus::Pending: return "pending";
        case DownloadStatus::Downloading: return "downloading";
        case DownloadStatus::Paused: return "paused";
        case DownloadStatus::Completed: return "completed";
        case DownloadStatus::Error: return "error";
        case DownloadStatus::Deleted: return "deleted";
    }
    return "";
}

// The difference in whole milliseconds, cut off towards zero. The times come from a file
// and can be further apart than 64 bits of nanoseconds hold, so the seconds are subtracted on their own.
int64_t millisecondsBetween(Timestamp start, Timestamp end) {
    using std::chrono::floor;
    using std::chrono::seconds;
    const auto whole = floor<seconds>(end) - floor<seconds>(start);
    const int64_t rest = ((end - floor<seconds>(end)) - (start - floor<seconds>(start))).count();
    int64_t result = whole.count() * 1000 + rest / 1'000'000;
    const int64_t below = rest % 1'000'000;
    if (result > 0 && below < 0) --result;
    if (result < 0 && below > 0) ++result;
    return result;
}

// The shortest digits without an exponent, with `.0` for a whole number.
std::string floatText(double value) {
    std::array<char, 64> buffer{};
    const auto end = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, std::chars_format::fixed).ptr;
    std::string text(buffer.data(), end);
    if (!text.contains('.')) text += ".0";
    return text;
}

}  // namespace

CompletedEntry completedEntry(const DownloadTask& task) {
    std::optional<double> duration;
    if (task.started_at && task.completed_at) {
        duration = static_cast<double>(millisecondsBetween(*task.started_at, *task.completed_at)) / 1000.0;
    }
    return {.id = task.id,
            .url = task.url,
            .filename = task.filename,
            .folder_id = task.folder_id,
            .size = task.size,
            .started_at = task.started_at,
            .completed_at = task.completed_at,
            .duration_secs = duration,
            .status = std::string(statusText(task.status)),
            .error_message = task.error_message};
}

std::string encodeCompleted(const CompletedEntry& entry) {
    wire::Completed line{.id = entry.id,
                         .url = entry.url,
                         .filename = entry.filename,
                         .folder_id = entry.folder_id,
                         .size = entry.size,
                         .started_at = entry.started_at,
                         .completed_at = entry.completed_at,
                         .status = entry.status,
                         .error_message = entry.error_message};
    if (entry.duration_secs) line.duration_secs = glz::raw_json{floatText(*entry.duration_secs)};
    // Writing to a string has no error to report here.
    return glz::write<json::kCompactWithNulls>(line).value();
}

std::expected<CompletedEntry, Error> decodeCompleted(std::string_view line) {
    return json::read<CompletedEntry>(line, "completion entry");
}

}  // namespace dwso
