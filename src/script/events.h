#ifndef DWSO_SCRIPT_EVENTS_H_
#define DWSO_SCRIPT_EVENTS_H_

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "base/error.h"

// The events that scripts hear of, and the objects that their handlers get, which are passed to
// them as JSON.

namespace dwso {

enum class ScriptEvent { BeforeRequest, HeadersReceived, AuthRequired, Completed, Error, Progress };

// The event of a name that a script registers for, with the aliases. Nothing for any other name.
std::optional<ScriptEvent> scriptEventOf(std::string_view name);
// The first name of the event.
std::string_view scriptEventName(ScriptEvent event);

struct BeforeRequestEvent {
    std::string url{};
    std::map<std::string, std::string> headers{};
    std::optional<std::string> user_agent = std::nullopt;
    std::optional<std::string> download_id = std::nullopt;
};

struct HeadersReceivedEvent {
    std::string url{};
    long status = 0;
    std::map<std::string, std::string> headers{};
    std::optional<uint64_t> content_length = std::nullopt;
    std::optional<std::string> etag = std::nullopt;
    std::optional<std::string> last_modified = std::nullopt;
    std::optional<std::string> content_type = std::nullopt;
};

struct AuthRequiredEvent {
    std::string url{};
    std::optional<std::string> realm = std::nullopt;
    std::optional<std::string> username = std::nullopt;
    std::optional<std::string> password = std::nullopt;
};

struct CompletedEvent {
    std::string url{};
    std::string filename{};
    std::string save_path{};
    std::optional<std::string> new_filename = std::nullopt;
    std::optional<std::string> move_to_path = std::nullopt;
    uint64_t size = 0;
    std::optional<double> duration = std::nullopt;  // seconds
};

struct ErrorEvent {
    std::string url{};
    std::optional<std::string> filename = std::nullopt;
    std::string error{};
    uint32_t retry_count = 0;
    std::optional<long> status_code = std::nullopt;
};

struct ProgressEvent {
    std::string url{};
    std::string filename{};
    uint64_t downloaded = 0;
    std::optional<uint64_t> total = std::nullopt;
    std::optional<double> speed = std::nullopt;  // bytes per second
    std::optional<double> percentage = std::nullopt;
};

// The object as JSON, with the names that scripts see. What is unknown is null; only downloadId is left out.
std::string encodeEvent(const BeforeRequestEvent& event);
std::string encodeEvent(const HeadersReceivedEvent& event);
std::string encodeEvent(const AuthRequiredEvent& event);
std::string encodeEvent(const CompletedEvent& event);
std::string encodeEvent(const ErrorEvent& event);
std::string encodeEvent(const ProgressEvent& event);

// Takes over from `json`, the object after a handler, the members that a script may change; a change of any other one
// is ignored. After an error the event is unchanged.
std::expected<void, Error> applyChanges(std::string_view json, BeforeRequestEvent& event);
std::expected<void, Error> applyChanges(std::string_view json, AuthRequiredEvent& event);
std::expected<void, Error> applyChanges(std::string_view json, CompletedEvent& event);

// From 0 to 100; nothing when the total is unknown or 0.
std::optional<double> percentageOf(uint64_t downloaded, std::optional<uint64_t> total);

}  // namespace dwso

#endif  // DWSO_SCRIPT_EVENTS_H_
