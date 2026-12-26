#ifndef DWSO_MODEL_MESSAGES_H_
#define DWSO_MODEL_MESSAGES_H_

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "base/uuid.h"
#include "model/task.h"

// The messages of the control pipe. The names and the order of the members are those of the keys on the wire.

namespace dwso {

inline constexpr uint32_t kProtocolVersion = 1;

struct Header {
    std::string name{};
    std::string value{};

    bool operator==(const Header&) const = default;
};

struct HeaderEdit {
    std::optional<std::string> referrer = std::nullopt;
    bool clear_referrer = false;
    std::vector<Header> set_headers{};
    std::vector<std::string> remove_headers{};

    bool operator==(const HeaderEdit&) const = default;
};

// Where a `move` request puts its task.
namespace move_op {

struct ToTop {
    bool operator==(const ToTop&) const = default;
};
struct ToBottom {
    bool operator==(const ToBottom&) const = default;
};
struct Before {
    Uuid id{};
    bool operator==(const Before&) const = default;
};
struct Folder {
    std::string folder{};
    bool operator==(const Folder&) const = default;
};

}  // namespace move_op

using MoveOp = std::variant<move_op::ToTop, move_op::ToBottom, move_op::Before, move_op::Folder>;

namespace request {

struct Ping {
    bool operator==(const Ping&) const = default;
};
struct Status {
    bool operator==(const Status&) const = default;
};
struct Shutdown {
    bool operator==(const Shutdown&) const = default;
};
struct Add {
    std::string url{};
    std::optional<std::string> folder = std::nullopt;
    std::optional<std::string> referrer = std::nullopt;
    std::vector<Header> headers{};
    bool immediate = false;  // starts the new tasks at once
    bool no_expand = false;  // takes `[n-m]` in the URL literally
    bool operator==(const Add&) const = default;
};
struct List {
    std::vector<DownloadStatus> statuses{};
    std::optional<std::string> folder = std::nullopt;
    bool operator==(const List&) const = default;
};
struct Get {
    Uuid id{};
    bool operator==(const Get&) const = default;
};
struct Start {
    Uuid id{};
    bool operator==(const Start&) const = default;
};
struct Pause {
    Uuid id{};
    bool operator==(const Pause&) const = default;
};
struct Remove {
    Uuid id{};
    bool operator==(const Remove&) const = default;
};
struct StartAll {
    std::optional<std::string> folder = std::nullopt;
    bool operator==(const StartAll&) const = default;
};
struct PauseAll {
    std::optional<std::string> folder = std::nullopt;
    bool operator==(const PauseAll&) const = default;
};
struct Modify {
    Uuid id{};
    HeaderEdit edit{};
    bool operator==(const Modify&) const = default;
};
struct Wait {
    Uuid id{};
    std::optional<uint64_t> timeout_secs = std::nullopt;
    bool operator==(const Wait&) const = default;
};
struct ReloadScripts {
    bool operator==(const ReloadScripts&) const = default;
};
struct SetScriptEnabled {
    std::string name{};
    bool enabled = false;
    bool operator==(const SetScriptEnabled&) const = default;
};
struct Move {
    Uuid id{};
    MoveOp op{};
    bool operator==(const Move&) const = default;
};
struct Priority {
    Uuid id{};
    int32_t priority = 0;
    bool operator==(const Priority&) const = default;
};
struct ConfigGet {
    std::string key{};
    bool operator==(const ConfigGet&) const = default;
};
struct ConfigSet {
    std::string key{};
    std::string value{};
    bool operator==(const ConfigSet&) const = default;
};

}  // namespace request

using Request =
        std::variant<request::Ping, request::Status, request::Shutdown, request::Add, request::List, request::Get,
                     request::Start, request::Pause, request::Remove, request::StartAll, request::PauseAll,
                     request::Modify, request::Wait, request::ReloadScripts, request::SetScriptEnabled, request::Move,
                     request::Priority, request::ConfigGet, request::ConfigSet>;

// One task created by an `add` request.
struct AddedTask {
    Uuid id{};
    std::string url{};
    std::string folder_id{};
    bool started = false;
    std::optional<std::string> start_error = std::nullopt;

    bool operator==(const AddedTask&) const = default;
};

// A URL that an `add` request did not queue.
struct SkippedUrl {
    std::string url{};
    std::string reason{};  // `invalid_url` or `duplicate`

    bool operator==(const SkippedUrl&) const = default;
};

struct DaemonStatus {
    uint32_t pid = 0;
    std::string version{};
    uint32_t protocol = kProtocolVersion;
    uint64_t uptime_secs = 0;
    std::string pipe_name{};
    std::string config_dir{};
    bool scripts_active = false;
    uint64_t pending = 0;
    uint64_t downloading = 0;
    uint64_t paused = 0;
    uint64_t error = 0;
    uint64_t history = 0;

    bool operator==(const DaemonStatus&) const = default;
};

enum class WaitOutcome { Completed, Failed, Paused, Removed, Timeout };

enum class ErrorCode { NotFound, InvalidInput, Unsupported, Internal };

namespace response {

struct Pong {
    uint32_t protocol = kProtocolVersion;
    uint32_t pid = 0;
    std::string version{};
    bool operator==(const Pong&) const = default;
};
struct Status {
    DaemonStatus status{};
    bool operator==(const Status&) const = default;
};
struct Ok {
    std::string message{};
    bool operator==(const Ok&) const = default;
};
struct Added {
    std::vector<AddedTask> added{};
    std::vector<SkippedUrl> skipped{};
    bool operator==(const Added&) const = default;
};
struct Tasks {
    std::vector<DownloadTask> tasks{};
    bool operator==(const Tasks&) const = default;
};
struct Task {
    DownloadTask task{};
    bool in_history = false;
    bool operator==(const Task&) const = default;
};
struct Waited {
    WaitOutcome outcome = WaitOutcome::Completed;
    std::optional<DownloadTask> task = std::nullopt;
    bool operator==(const Waited&) const = default;
};
struct Value {
    std::string value{};
    bool operator==(const Value&) const = default;
};
struct Error {
    ErrorCode code = ErrorCode::Internal;
    std::string message{};
    bool operator==(const Error&) const = default;
};

}  // namespace response

using Response = std::variant<response::Pong, response::Status, response::Ok, response::Added, response::Tasks,
                              response::Task, response::Waited, response::Value, response::Error>;

}  // namespace dwso

#endif  // DWSO_MODEL_MESSAGES_H_
