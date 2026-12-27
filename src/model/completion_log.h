#ifndef DWSO_MODEL_COMPLETION_LOG_H_
#define DWSO_MODEL_COMPLETION_LOG_H_

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "base/error.h"
#include "base/time.h"
#include "base/uuid.h"
#include "model/task.h"

namespace dwso {

// One line of the completion log. Every line has all ten keys, with null for an unset one.
struct CompletedEntry {
    Uuid id{};
    std::string url{};
    std::string filename{};
    std::string folder_id{};
    std::optional<uint64_t> size = std::nullopt;
    std::optional<Timestamp> started_at = std::nullopt;
    std::optional<Timestamp> completed_at = std::nullopt;
    std::optional<double> duration_secs = std::nullopt;  // set when both times are
    std::string status{};
    std::optional<std::string> error_message = std::nullopt;

    bool operator==(const CompletedEntry&) const = default;
};

// A finite float in the shortest digits without an exponent, with `.0` for a whole number.
std::string jsonFloat(double value);

CompletedEntry completedEntry(const DownloadTask& task);
std::string encodeCompleted(const CompletedEntry& entry);  // without the line feed
std::expected<CompletedEntry, Error> decodeCompleted(std::string_view line);

}  // namespace dwso

#endif  // DWSO_MODEL_COMPLETION_LOG_H_
