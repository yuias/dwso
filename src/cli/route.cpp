#include "cli/route.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "base/utf.h"
#include "base/uuid.h"
#include "cli/report.h"
#include "cli/report_json.h"
#include "model/header_rules.h"
#include "model/message_json.h"
#include "model/task.h"

namespace dwso {
namespace {

using std::chrono::milliseconds;

constexpr std::chrono::seconds kRequestLimit(30);
// Added to the time of `wait`, so that the daemon's reply that the time has run out arrives first.
constexpr std::chrono::seconds kWaitExtra(10);
// A longer time, which the clocks may not hold, is no limit.
constexpr uint64_t kLongestWait = 100ULL * 365 * 24 * 60 * 60;
constexpr std::chrono::seconds kStopLimit(10);

// One for each command, and none for all of them, so that a new command does not compile until its kind is chosen.
constexpr Route kindOf(const command::Add& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::BatchAdd& /*command*/) { return Route::Refused; }
constexpr Route kindOf(const command::List& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::Status& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::Start& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::Pause& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::Remove& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::StartAll& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::PauseAll& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::Wait& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::Modify& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::Priority& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::Move& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::Clear& /*command*/) { return Route::Refused; }
constexpr Route kindOf(const command::ConfigGet& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::ConfigSet& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::ConfigShow& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::FolderList& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::FolderShow& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::FolderCreate& /*command*/) { return Route::Refused; }
constexpr Route kindOf(const command::FolderConfig& /*command*/) { return Route::Refused; }
constexpr Route kindOf(const command::FolderDelete& /*command*/) { return Route::Refused; }
constexpr Route kindOf(const command::ExportQueue& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::ExportConfig& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::ImportQueue& /*command*/) { return Route::Refused; }
constexpr Route kindOf(const command::ImportConfig& /*command*/) { return Route::Refused; }
constexpr Route kindOf(const command::Logs& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::History& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::Stats& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::DebugManagerState& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::DebugFolderSlots& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::DebugTask& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::DebugValidateConfig& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::DebugCheckQueue& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::TestGenerateTasks& /*command*/) { return Route::Refused; }
constexpr Route kindOf(const command::TestResetQueue& /*command*/) { return Route::Refused; }
constexpr Route kindOf(const command::TestResetConfig& /*command*/) { return Route::Refused; }
constexpr Route kindOf(const command::BridgeInstall& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::BridgeUninstall& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::BridgeStatus& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::DaemonPing& /*command*/) { return Route::Daemon; }
constexpr Route kindOf(const command::DaemonStatus& /*command*/) { return Route::Daemon; }
constexpr Route kindOf(const command::DaemonStop& /*command*/) { return Route::Daemon; }
constexpr Route kindOf(const command::ScriptList& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::ScriptEnable& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::ScriptDisable& /*command*/) { return Route::Routed; }
constexpr Route kindOf(const command::ScriptTest& /*command*/) { return Route::Own; }
constexpr Route kindOf(const command::ScriptReload& /*command*/) { return Route::Routed; }

// The same for where it runs in this process.
constexpr Handler handlerFor(const command::Add& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::BatchAdd& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::List& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::Status& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::Start& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::Pause& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::Remove& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::StartAll& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::PauseAll& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::Wait& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::Modify& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::Priority& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::Move& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::Clear& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::ConfigGet& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::ConfigSet& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::ConfigShow& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::FolderList& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::FolderShow& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::FolderCreate& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::FolderConfig& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::FolderDelete& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::ExportQueue& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::ExportConfig& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::ImportQueue& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::ImportConfig& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::Logs& /*command*/) { return Handler::Logs; }
constexpr Handler handlerFor(const command::History& /*command*/) { return Handler::Logs; }
constexpr Handler handlerFor(const command::Stats& /*command*/) { return Handler::Logs; }
constexpr Handler handlerFor(const command::DebugManagerState& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::DebugFolderSlots& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::DebugTask& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::DebugValidateConfig& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::DebugCheckQueue& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::TestGenerateTasks& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::TestResetQueue& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::TestResetConfig& /*command*/) { return Handler::Files; }
constexpr Handler handlerFor(const command::BridgeInstall& /*command*/) { return Handler::Bridge; }
constexpr Handler handlerFor(const command::BridgeUninstall& /*command*/) { return Handler::Bridge; }
constexpr Handler handlerFor(const command::BridgeStatus& /*command*/) { return Handler::Bridge; }
constexpr Handler handlerFor(const command::DaemonPing& /*command*/) { return Handler::None; }
constexpr Handler handlerFor(const command::DaemonStatus& /*command*/) { return Handler::None; }
constexpr Handler handlerFor(const command::DaemonStop& /*command*/) { return Handler::None; }
constexpr Handler handlerFor(const command::ScriptList& /*command*/) { return Handler::Scripts; }
constexpr Handler handlerFor(const command::ScriptEnable& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::ScriptDisable& /*command*/) { return Handler::Downloads; }
constexpr Handler handlerFor(const command::ScriptTest& /*command*/) { return Handler::Scripts; }
constexpr Handler handlerFor(const command::ScriptReload& /*command*/) { return Handler::Scripts; }

// Whether it changes a file when it runs in this process. The same rule as above.
// Without a daemon `--immediate` is refused.
constexpr bool writesFor(const command::Add& command) { return !command.immediate; }
constexpr bool writesFor(const command::BatchAdd& /*command*/) { return true; }
constexpr bool writesFor(const command::List& /*command*/) { return false; }
constexpr bool writesFor(const command::Status& /*command*/) { return false; }
// Without a daemon only `start --wait` starts anything.
constexpr bool writesFor(const command::Start& command) { return command.wait; }
constexpr bool writesFor(const command::Pause& /*command*/) { return true; }
constexpr bool writesFor(const command::Remove& /*command*/) { return true; }
constexpr bool writesFor(const command::StartAll& /*command*/) { return false; }
constexpr bool writesFor(const command::PauseAll& /*command*/) { return true; }
constexpr bool writesFor(const command::Wait& /*command*/) { return false; }
constexpr bool writesFor(const command::Modify& /*command*/) { return true; }
constexpr bool writesFor(const command::Priority& /*command*/) { return true; }
constexpr bool writesFor(const command::Move& /*command*/) { return true; }
constexpr bool writesFor(const command::Clear& /*command*/) { return true; }
constexpr bool writesFor(const command::ConfigGet& /*command*/) { return false; }
constexpr bool writesFor(const command::ConfigSet& /*command*/) { return true; }
constexpr bool writesFor(const command::ConfigShow& /*command*/) { return false; }
constexpr bool writesFor(const command::FolderList& /*command*/) { return false; }
constexpr bool writesFor(const command::FolderShow& /*command*/) { return false; }
constexpr bool writesFor(const command::FolderCreate& /*command*/) { return true; }
constexpr bool writesFor(const command::FolderConfig& /*command*/) { return true; }
constexpr bool writesFor(const command::FolderDelete& /*command*/) { return true; }
constexpr bool writesFor(const command::ExportQueue& /*command*/) { return false; }
constexpr bool writesFor(const command::ExportConfig& /*command*/) { return false; }
constexpr bool writesFor(const command::ImportQueue& /*command*/) { return true; }
constexpr bool writesFor(const command::ImportConfig& /*command*/) { return true; }
constexpr bool writesFor(const command::Logs& /*command*/) { return false; }
constexpr bool writesFor(const command::History& /*command*/) { return false; }
constexpr bool writesFor(const command::Stats& /*command*/) { return false; }
constexpr bool writesFor(const command::DebugManagerState& /*command*/) { return false; }
constexpr bool writesFor(const command::DebugFolderSlots& /*command*/) { return false; }
constexpr bool writesFor(const command::DebugTask& /*command*/) { return false; }
constexpr bool writesFor(const command::DebugValidateConfig& /*command*/) { return false; }
constexpr bool writesFor(const command::DebugCheckQueue& /*command*/) { return false; }
constexpr bool writesFor(const command::TestGenerateTasks& /*command*/) { return true; }
constexpr bool writesFor(const command::TestResetQueue& /*command*/) { return true; }
constexpr bool writesFor(const command::TestResetConfig& /*command*/) { return true; }
constexpr bool writesFor(const command::BridgeInstall& /*command*/) { return false; }
constexpr bool writesFor(const command::BridgeUninstall& /*command*/) { return false; }
constexpr bool writesFor(const command::BridgeStatus& /*command*/) { return false; }
constexpr bool writesFor(const command::DaemonPing& /*command*/) { return false; }
constexpr bool writesFor(const command::DaemonStatus& /*command*/) { return false; }
constexpr bool writesFor(const command::DaemonStop& /*command*/) { return false; }
constexpr bool writesFor(const command::ScriptList& /*command*/) { return false; }
constexpr bool writesFor(const command::ScriptEnable& /*command*/) { return true; }
constexpr bool writesFor(const command::ScriptDisable& /*command*/) { return true; }
constexpr bool writesFor(const command::ScriptTest& /*command*/) { return false; }
constexpr bool writesFor(const command::ScriptReload& /*command*/) { return false; }

std::unexpected<CliError> invalidInput(std::string message) {
    return std::unexpected(CliError{.code = exit_code::kInvalidInput, .message = std::move(message)});
}

std::expected<Uuid, CliError> taskId(std::string_view text) {
    if (const std::optional<Uuid> id = Uuid::parse(text)) return *id;
    return invalidInput("Invalid UUID format");
}

// The values of `--header`, split at the first `:`. An error never repeats the argument, whose value can be a
// credential.
std::expected<std::vector<Header>, CliError> headersOf(const std::vector<std::string>& arguments) {
    std::vector<Header> headers;
    for (const std::string_view argument : arguments) {
        const size_t colon = argument.find(':');
        if (colon == std::string_view::npos) return invalidInput("invalid header: expected \"Name: value\"");
        const std::string_view name = trimWhiteSpace(argument.substr(0, colon));
        const std::string_view value = trimWhiteSpace(argument.substr(colon + 1));
        if (name.empty()) return invalidInput("invalid header: empty name");
        if (!isHeaderName(name)) return invalidInput("invalid header: name is not a valid HTTP header name");
        if (!isHeaderValue(value)) {
            return invalidInput("invalid header: value contains bytes not allowed in an HTTP header value");
        }
        headers.push_back({std::string(name), std::string(value)});
    }
    return headers;
}

// Of `list --status`: names separated by commas, in any case.
std::expected<std::vector<DownloadStatus>, CliError> statusesOf(const std::optional<std::string>& argument) {
    constexpr std::array<std::pair<std::string_view, DownloadStatus>, 6> kStatuses{{
            {"pending", DownloadStatus::Pending},
            {"downloading", DownloadStatus::Downloading},
            {"paused", DownloadStatus::Paused},
            {"completed", DownloadStatus::Completed},
            {"error", DownloadStatus::Error},
            {"deleted", DownloadStatus::Deleted},
    }};
    std::vector<DownloadStatus> statuses;
    if (!argument) return statuses;
    for (const auto part : std::views::split(*argument, ',')) {
        const std::string_view given = trimWhiteSpace(std::string_view(part));
        if (given.empty()) continue;
        std::string lower(given);
        for (char& c : lower) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        const auto found = std::ranges::find(kStatuses, lower, [](const auto& status) { return status.first; });
        if (found == kStatuses.end()) return invalidInput(std::format("unknown status '{}'", given));
        statuses.push_back(found->second);
    }
    return statuses;
}

std::expected<MoveOp, CliError> moveOf(const command::Move& command) {
    if (command.to_top) return move_op::ToTop{};
    if (command.to_bottom) return move_op::ToBottom{};
    if (command.before) {
        const std::optional<Uuid> before = Uuid::parse(*command.before);
        if (!before) return invalidInput("Invalid before UUID format");
        return move_op::Before{*before};
    }
    if (command.folder) return move_op::Folder{*command.folder};
    return invalidInput("Must specify one of: --to-top, --to-bottom, --before, --folder");
}

// The request of one kind for the task that the command names.
template <class T>
std::expected<Request, CliError> ofTask(const std::string& text) {
    return taskId(text).transform([](Uuid id) -> Request { return T{id}; });
}

std::expected<Request, CliError> build(const command::Add& command) {
    auto headers = headersOf(command.headers);
    if (!headers) return std::unexpected(headers.error());
    // The URL goes as it is typed: the daemon expands a range, and reports on each URL of it.
    return request::Add{.url = command.url,
                        .folder = command.folder,
                        .referrer = command.referrer,
                        .headers = std::move(*headers),
                        .immediate = command.immediate,
                        .no_expand = command.no_expand};
}

std::expected<Request, CliError> build(const command::List& command) {
    auto statuses = statusesOf(command.status);
    if (!statuses) return std::unexpected(statuses.error());
    return request::List{.statuses = std::move(*statuses), .folder = command.folder};
}

std::expected<Request, CliError> build(const command::Status& command) { return ofTask<request::Get>(command.id); }
std::expected<Request, CliError> build(const command::Start& command) { return ofTask<request::Start>(command.id); }
std::expected<Request, CliError> build(const command::Pause& command) { return ofTask<request::Pause>(command.id); }
std::expected<Request, CliError> build(const command::Remove& command) { return ofTask<request::Remove>(command.id); }

std::expected<Request, CliError> build(const command::StartAll& command) { return request::StartAll{command.folder}; }
std::expected<Request, CliError> build(const command::PauseAll& command) { return request::PauseAll{command.folder}; }

std::expected<Request, CliError> build(const command::Wait& command) {
    return taskId(command.id).transform([&command](Uuid id) -> Request {
        return request::Wait{.id = id, .timeout_secs = command.timeout};
    });
}

std::expected<Request, CliError> build(const command::Modify& command) {
    const auto id = taskId(command.id);
    if (!id) return std::unexpected(id.error());
    auto headers = headersOf(command.headers);
    if (!headers) return std::unexpected(headers.error());
    return request::Modify{.id = *id,
                           .edit = {.referrer = command.referrer,
                                    .clear_referrer = command.clear_referrer,
                                    .set_headers = std::move(*headers),
                                    .remove_headers = command.remove_headers}};
}

std::expected<Request, CliError> build(const command::Priority& command) {
    return taskId(command.id).transform([&command](Uuid id) -> Request {
        return request::Priority{.id = id, .priority = command.set};
    });
}

std::expected<Request, CliError> build(const command::Move& command) {
    const auto id = taskId(command.id);
    if (!id) return std::unexpected(id.error());
    auto op = moveOf(command);
    if (!op) return std::unexpected(op.error());
    return request::Move{.id = *id, .op = std::move(*op)};
}

std::expected<Request, CliError> build(const command::ConfigSet& command) {
    return request::ConfigSet{.key = command.key, .value = command.value};
}

std::expected<Request, CliError> build(const command::ScriptEnable& command) {
    return request::SetScriptEnabled{.name = command.name, .enabled = true};
}

std::expected<Request, CliError> build(const command::ScriptDisable& command) {
    return request::SetScriptEnabled{.name = command.name, .enabled = false};
}

std::expected<Request, CliError> build(const command::ScriptReload& /*command*/) { return request::ReloadScripts{}; }

std::expected<Request, CliError> build(const command::DaemonPing& /*command*/) { return request::Ping{}; }
std::expected<Request, CliError> build(const command::DaemonStatus& /*command*/) { return request::Status{}; }
std::expected<Request, CliError> build(const command::DaemonStop& /*command*/) { return request::Shutdown{}; }

std::optional<milliseconds> replyLimit(const Request& request) {
    const auto* wait = std::get_if<request::Wait>(&request);
    if (!wait) return kRequestLimit;
    if (!wait->timeout_secs || *wait->timeout_secs >= kLongestWait) return std::nullopt;
    return std::chrono::seconds(static_cast<std::chrono::seconds::rep>(*wait->timeout_secs)) + kWaitExtra;
}

// The reply of the daemon, or why there is none.
std::expected<Response, CliError> ask(const DaemonLink& daemon, const Request& request) {
    auto reply = daemon.send(request, replyLimit(request));
    if (!reply) {
        return std::unexpected(CliError{.code = exit_code::kUnreachable, .message = std::move(reply.error().message)});
    }
    return std::move(*reply);
}

int unexpectedReply(const Response& reply, const Streams& io) {
    return failed(io, {.message = std::format("unexpected reply: {}", responseType(reply))});
}

// Done when the name of the pipe is free, which the daemon gives up after its last save.
int stopDaemon(const DaemonLink& daemon, const Streams& io) {
    const auto deadline = daemon.now() + kStopLimit;
    const auto stopped = [&io] {
        io.out(daemonStoppedText());
        return exit_code::kSuccess;
    };
    const auto reply = ask(daemon, request::Shutdown{});
    if (!reply) {
        // It can have ended for another `daemon stop` before it answered this one.
        if (daemon.probe().kind == DaemonProbe::Kind::NotRunning) return stopped();
        return failed(io, reply.error());
    }
    if (const auto* error = std::get_if<response::Error>(&*reply)) {
        return failed(io, {.code = exitCodeFor(error->code), .message = error->message});
    }
    if (!std::holds_alternative<response::Ok>(*reply)) return unexpectedReply(*reply, io);
    while (daemon.probe().kind != DaemonProbe::Kind::NotRunning) {
        if (daemon.now() >= deadline) {
            return failed(io, {.code = exit_code::kTimeout, .message = "timed out waiting for the daemon to stop"});
        }
        daemon.pause();
    }
    return stopped();
}

int sendToDaemon(const Command& command, const DaemonLink& daemon, const Streams& io) {
    if (std::holds_alternative<command::DaemonStop>(command)) return stopDaemon(daemon, io);
    const auto request = requestFor(command);
    if (!request) return failed(io, request.error());
    const auto reply = ask(daemon, *request);
    if (!reply) return failed(io, reply.error());
    const int code = printReply(command, *reply, io);

    const auto* start = std::get_if<command::Start>(&command);
    if (!start || !start->wait || code != exit_code::kSuccess) return code;
    // `start --wait` has no time limit.
    return sendToDaemon(command::Wait{.id = start->id}, daemon, io);
}

}  // namespace

Route routeOf(const Command& command) {
    return std::visit([](const auto& body) { return kindOf(body); }, command);
}

Handler handlerOf(const Command& command) {
    return std::visit([](const auto& body) { return handlerFor(body); }, command);
}

std::expected<Request, CliError> requestFor(const Command& command) {
    return std::visit(
            [](const auto& body) -> std::expected<Request, CliError> {
                if constexpr (requires { build(body); }) {
                    return build(body);
                } else {
                    return std::unexpected(CliError{.message = "this command is not sent to the daemon"});
                }
            },
            command);
}

int printReply(const Command& command, const Response& reply, const Streams& io) {
    if (const auto* error = std::get_if<response::Error>(&reply)) {
        return failed(io, {.code = exitCodeFor(error->code), .message = error->message});
    }
    if (const auto* add = std::get_if<command::Add>(&command)) {
        const auto* added = std::get_if<response::Added>(&reply);
        if (!added) return unexpectedReply(reply, io);
        const AddText text = addReport(*added, add->quiet, add->json);
        io.out(text.output);
        io.err(text.errors);
        return text.code;
    }
    if (const auto* list = std::get_if<command::List>(&command)) {
        const auto* tasks = std::get_if<response::Tasks>(&reply);
        if (!tasks) return unexpectedReply(reply, io);
        io.out(list->json ? listJson(tasks->tasks) : listText(tasks->tasks));
        return exit_code::kSuccess;
    }
    if (const auto* status = std::get_if<command::Status>(&command)) {
        const auto* task = std::get_if<response::Task>(&reply);
        if (!task) return unexpectedReply(reply, io);
        io.out(status->json ? taskJson(task->task, status->show_secrets) : statusText(task->task, task->in_history));
        return exit_code::kSuccess;
    }
    if (std::holds_alternative<command::Modify>(command)) {
        const auto* task = std::get_if<response::Task>(&reply);
        if (!task) return unexpectedReply(reply, io);
        io.out(modifiedText(task->task));
        return exit_code::kSuccess;
    }
    if (const auto* wait = std::get_if<command::Wait>(&command)) {
        const auto* waited = std::get_if<response::Waited>(&reply);
        if (!waited) return unexpectedReply(reply, io);
        io.out(wait->json ? waitedJson(*waited) : waitedText(waited->outcome));
        return exitCodeFor(waited->outcome);
    }
    if (std::holds_alternative<command::DaemonPing>(command)) {
        const auto* pong = std::get_if<response::Pong>(&reply);
        if (!pong) return unexpectedReply(reply, io);
        io.out(pongText(*pong));
        return exit_code::kSuccess;
    }
    if (const auto* asked = std::get_if<command::DaemonStatus>(&command)) {
        const auto* status = std::get_if<response::Status>(&reply);
        if (!status) return unexpectedReply(reply, io);
        io.out(asked->json ? daemonStatusJson(status->status) : daemonStatusText(status->status));
        return exit_code::kSuccess;
    }
    const auto* ok = std::get_if<response::Ok>(&reply);
    if (!ok) return unexpectedReply(reply, io);
    io.out(ok->message + "\n");
    return exit_code::kSuccess;
}

int runCommand(const Command& command, const CommandContext& context) {
    const Route route = routeOf(command);
    if (route == Route::Own) return context.run_here(command);

    const auto unreachable = [&context](std::string_view why) {
        return failed(context.io,
                      {.code = exit_code::kUnreachable, .message = std::format("daemon unreachable: {}", why)});
    };
    if (!context.pipe_name) return unreachable(context.pipe_name.error().message);
    const DaemonLink daemon = context.connect(*context.pipe_name);
    // Before anything is loaded or looked at.
    DaemonProbe probe = daemon.probe();
    WriterHold hold;
    const bool writes = std::visit([](const auto& body) { return writesFor(body); }, command);
    if (probe.kind == DaemonProbe::Kind::NotRunning && route != Route::Daemon && writes) {
        auto taken = context.take_writer_lock(kWriterWait);
        if (!taken) return failed(context.io, writerLockFailed(taken.error()));
        hold = std::move(*taken);
        // A daemon holds the lock until it serves its pipe, so one that has started since the first probe is found now.
        probe = daemon.probe();
        if (probe.kind == DaemonProbe::Kind::NotRunning && !hold) return failed(context.io, writerBusy());
    }
    switch (probe.kind) {
        case DaemonProbe::Kind::Unreachable: return unreachable(probe.detail);
        case DaemonProbe::Kind::NotRunning:
            if (route != Route::Daemon) return context.run_here(command);
            return failed(context.io, {.code = exit_code::kUnreachable, .message = "dwso is not running"});
        case DaemonProbe::Kind::Running: break;
    }
    hold.reset();  // the daemon keeps the files from here on
    if (route == Route::Refused) {
        return failed(context.io,
                      {.code = exit_code::kAlreadyRunning,
                       .message = std::format("dwso is running (pid {}) for this config directory; stop it first with "
                                              "`dwso daemon stop`",
                                              probe.pid)});
    }
    return sendToDaemon(command, daemon, context.io);
}

}  // namespace dwso
