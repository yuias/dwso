#include "cli/task_commands.h"

#include <asio/awaitable.hpp>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/utf.h"
#include "base/uuid.h"
#include "cli/engine_access.h"
#include "cli/error.h"
#include "cli/report.h"
#include "cli/route.h"
#include "engine/downloads.h"
#include "engine/host.h"
#include "model/messages.h"
#include "model/settings.h"
#include "model/task.h"
#include "model/text.h"

namespace dwso {
namespace {

// Whether the command is one of those that this file runs.
bool onDownloads(const Command& command) {
    return std::holds_alternative<command::Add>(command) || std::holds_alternative<command::BatchAdd>(command) ||
           std::holds_alternative<command::List>(command) || std::holds_alternative<command::Status>(command) ||
           std::holds_alternative<command::Start>(command) || std::holds_alternative<command::Pause>(command) ||
           std::holds_alternative<command::Remove>(command) || std::holds_alternative<command::StartAll>(command) ||
           std::holds_alternative<command::PauseAll>(command) || std::holds_alternative<command::Wait>(command) ||
           std::holds_alternative<command::Modify>(command) || std::holds_alternative<command::Priority>(command) ||
           std::holds_alternative<command::Move>(command) || std::holds_alternative<command::ConfigSet>(command);
}

// What only a daemon can do, because this process ends with the command.
std::optional<CliError> needsDaemon(const Command& command) {
    if (const auto* add = std::get_if<command::Add>(&command); add && add->immediate) {
        return CliError{.code = exit_code::kInvalidInput, .message = "--immediate requires a running daemon"};
    }
    if (const auto* start = std::get_if<command::Start>(&command); start && !start->wait) {
        return CliError{.code = exit_code::kUnreachable,
                        .message = "standalone `start` needs --wait, or a running daemon (`dwso --headless`)"};
    }
    if (std::holds_alternative<command::StartAll>(command)) {
        return CliError{.code = exit_code::kUnreachable,
                        .message = "standalone `start-all` needs a running daemon (`dwso --headless`)"};
    }
    return std::nullopt;
}

// An engine of this process and the host that answers on it.
class OwnHost {
public:
    OwnHost(Engine& engine, const ConfigDir& dir, const Streams& io)
        : engine_(engine),
          io_(io),
          host_(engine, {.config_dir = dir,
                         .config_error = engine.loadReport().config_error,
                         .queue_error = engine.loadReport().queue_error,
                         .may_start = false}) {}

    int run(const Command& command, const std::function<void()>& pause, AppLog& log) {
        if (const std::optional<CliError> refused = needsDaemon(command)) return failed(io_, *refused);
        // Not a request that a daemon takes.
        if (const auto* batch = std::get_if<command::BatchAdd>(&command)) return addBatch(*batch);
        const auto request = requestFor(command);
        if (!request) return failed(io_, request.error());
        const bool setting = std::holds_alternative<command::ConfigSet>(command);
        if (setting || isMutating(*request)) {
            // A setting needs the configuration only.
            if (const std::optional<CliError> refused = notWritable(!setting)) return failed(io_, *refused);
        }
        if (const auto* wait = std::get_if<request::Wait>(&*request)) return waited(command, wait->id);
        if (const auto* start = std::get_if<request::Start>(&*request)) {
            return startAndWait(command, *start, pause, log);
        }

        const auto reply = answerAndSave(*request);
        if (!reply) return failed(io_, reply.error());
        const auto* config_set = std::get_if<command::ConfigSet>(&command);
        if (config_set && std::holds_alternative<response::Ok>(*reply)) {
            // The reply speaks of a host that goes on running.
            io_.out(configSetText(config_set->key, config_set->value));
            return exit_code::kSuccess;
        }
        return printReply(command, *reply, io_);
    }

private:
    // What `start --wait` finds at one look.
    struct Look {
        std::optional<DownloadTask> task{};  // while it is in the queue
        std::vector<uint32_t> retries{};     // the retry count at each backoff since the last look
        std::optional<FinalState> final{};
    };

    // A file that did not load is not written, so a command that changes it is refused.
    std::optional<CliError> notWritable(bool queue) const {
        const LoadReport& loaded = engine_.loadReport();
        if (loaded.config_error) return CliError{.message = "config.toml must be fixed first; nothing was changed"};
        if (queue && loaded.queue_error) {
            return CliError{.message = "queue.json must be fixed first; nothing was changed"};
        }
        return std::nullopt;
    }

    std::expected<void, CliError> save() {
        const auto saved = callEngine(engine_, [](Downloads& downloads) { return downloads.save(); });
        if (saved) return {};
        return std::unexpected(CliError{.message = "failed to save the queue: " + saved.error().message});
    }

    // `batch-add`: the lines of a file, without the blank ones and the comments.
    int addBatch(const command::BatchAdd& command) {
        const auto bytes = readFile(pathFromText(command.file));
        if (!bytes) {
            return failed(io_, {.message = bytes.error().not_found ? "File not found: " + command.file
                                                                   : std::format("failed to read {}: {}", command.file,
                                                                                 bytes.error().message)});
        }
        const std::string text = decodeTextFile(*bytes);
        std::vector<std::string> urls;
        for (const auto part : std::views::split(text, '\n')) {
            const std::string_view line = trimWhiteSpace(std::string_view(part));
            if (!line.empty() && !line.starts_with('#')) urls.emplace_back(line);
        }
        if (urls.empty()) {
            io_.out(noUrlsText());
            return exit_code::kSuccess;
        }
        if (const std::optional<CliError> refused = notWritable(true)) return failed(io_, *refused);

        AddRequest request{.urls = std::move(urls), .expand = !command.no_expand, .may_start = false};
        const auto report =
                callEngine(engine_, [&](Downloads& downloads) -> asio::awaitable<std::expected<AddReport, Error>> {
                    // An empty folder text of the request means none, so a folder that is given is resolved here.
                    if (command.folder) {
                        const auto folder = resolveFolderId(downloads.config(), *command.folder);
                        if (!folder) co_return std::unexpected(Error{"unknown folder"});
                        request.folder_id = *folder;
                    }
                    co_return co_await downloads.add(std::move(request));
                });
        if (!report) return failed(io_, {.code = exit_code::kInvalidInput, .message = report.error().message});
        if (!report->added.empty()) {
            if (const auto saved = save(); !saved) return failed(io_, saved.error());
        }
        io_.out(batchAddedText(report->added.size(), command.file));
        io_.err(skippedText(report->skipped));
        // A file of only stale lines is not an error for scripts, but worth a note.
        if (report->added.empty()) io_.err(nothingAddedText(command.file));
        return exit_code::kSuccess;
    }

    // The reply of the host; after a change, only when the queue has been saved.
    std::expected<Response, CliError> answerAndSave(const Request& request) {
        Response reply = callEngine(engine_, [this, &request](Downloads&) { return host_.answer(request); });
        const auto* added = std::get_if<response::Added>(&reply);
        const bool changed = isMutating(request) && !std::holds_alternative<response::Error>(reply) &&
                             (!added || !added->added.empty());
        if (changed) {
            if (const auto saved = save(); !saved) return std::unexpected(saved.error());
        }
        return reply;
    }

    // Nothing here moves a download forward, so only one that has ended can be waited for.
    int waited(const Command& command, Uuid id) {
        std::optional<FinalState> state =
                callEngine(engine_, [id](Downloads& downloads) -> asio::awaitable<std::optional<FinalState>> {
                    co_return finalState(downloads, id);
                });
        if (!state) {
            return failed(io_, {.code = exit_code::kUnreachable,
                                .message = "no dwso daemon is running; nothing will change this download (start dwso "
                                           "or `dwso --headless`)"});
        }
        return printReply(command, response::Waited{.outcome = state->outcome, .task = std::move(state->task)}, io_);
    }

    int startAndWait(const Command& command, const request::Start& start, const std::function<void()>& pause,
                     AppLog& log) {
        const Uuid id = start.id;
        // Told at the start of each backoff, so that none is missed between two looks. Used on the engine thread.
        const auto retries = std::make_shared<std::vector<uint32_t>>();
        const Subscription subscription =
                callEngine(engine_, [id, retries](Downloads& downloads) -> asio::awaitable<Subscription> {
                    co_return downloads.subscribe([id, retries, &downloads](const DownloadEvent& event) {
                        if (event.id != id || event.kind != DownloadEvent::Kind::Changed) return;
                        if (downloads.runState(id) != RunState::RetryBackoff) return;
                        retries->push_back(downloads.task(id)->retry_count);
                    });
                });

        const auto reply = answerAndSave(start);
        if (!reply) return failed(io_, reply.error());
        if (const int code = printReply(command, *reply, io_); code != exit_code::kSuccess) return code;
        io_.out("Monitoring download progress...\n");

        std::optional<FinalState> state;
        while (!state) {
            Look look = callEngine(engine_, [id, retries](Downloads& downloads) -> asio::awaitable<Look> {
                const DownloadTask* task = downloads.task(id);
                co_return Look{.task = task ? std::optional(*task) : std::nullopt,
                               .retries = std::exchange(*retries, {}),
                               .final = finalState(downloads, id)};
            });
            if (look.task) io_.out(progressText(*look.task));
            for (const uint32_t retry : look.retries) io_.out(retryText(retry));
            state = std::move(look.final);
            if (!state) pause();
        }
        io_.out("\n");
        // The exit code stays that of the download.
        if (const auto saved = save(); !saved) log.write(LogSeverity::Error, saved.error().message);
        return printReply(command::Wait{}, response::Waited{.outcome = state->outcome, .task = std::move(state->task)},
                          io_);
    }

    Engine& engine_;
    const Streams& io_;
    Host host_;
};

}  // namespace

int runOwnCommand(const Command& command, const OwnContext& context) {
    if (!onDownloads(command)) return failed(context.io, {.message = "not implemented yet"});

    EngineOptions options = context.engine();
    writeToLog(options, context.log);
    const ConfigDir dir = options.config_dir;
    const std::unique_ptr<Engine> engine = Engine::start(std::move(options));
    logLoaded(*engine, context.log);
    context.io.err(loadWarningText(engine->loadReport().config_error, engine->loadReport().queue_error));

    OwnHost host(*engine, dir, context.io);
    const int code = host.run(command, context.pause, context.log);
    // Here, while the host is still there. It saves what is left to save.
    engine->shutdown();
    return code;
}

}  // namespace dwso
