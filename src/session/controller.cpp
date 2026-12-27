#include "session/controller.h"

#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/bind_cancellation_slot.hpp>
#include <asio/cancellation_signal.hpp>
#include <asio/cancellation_type.hpp>
#include <asio/co_spawn.hpp>
#include <asio/steady_timer.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <chrono>
#include <cstddef>
#include <deque>
#include <exception>
#include <expected>
#include <format>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "base/time.h"
#include "base/uuid.h"
#include "contract/snapshot.h"
#include "contract/translator.h"
#include "engine/downloads.h"
#include "engine/hooks.h"
#include "engine/response.h"
#include "engine/store.h"
#include "model/settings.h"
#include "model/task.h"
#include "model/task_edit.h"
#include "model/url.h"
#include "script/files.h"
#include "session/publish_rule.h"
#include "session/queue_operations.h"
#include "session/settings_operations.h"
#include "session/snapshot_builder.h"
#include "session/stop_flag.h"
#include "session/url_source.h"

namespace dwso {
namespace {

void rethrow(const std::exception_ptr& error) {
    if (error) std::rethrow_exception(error);
}

struct OverrideFiles {
    LocaleOverrides texts{};
    std::vector<std::string> problems{};
};

OverrideFiles readOverrides(const std::filesystem::path& directory) {
    OverrideFiles files;
    const auto read = [&](const char* name, std::string& into) {
        std::expected<std::string, FileError> content = readFile(directory / name);
        if (content) {
            into = std::move(*content);
        } else if (!content.error().not_found) {
            files.problems.push_back(std::format("ignoring locale override {}: {}", name, content.error().message));
        }
    };
    read("en.toml", files.texts.en);
    read("ja.toml", files.texts.ja);
    return files;
}

}  // namespace

// Everything here belongs to the engine thread. Each coroutine holds a reference to it.
class Controller::Core : public std::enable_shared_from_this<Core> {
public:
    Core(Engine& engine, ControllerOptions options) : engine_(engine), options_(std::move(options)) {}

    // The first command of the controller, so it runs before any intent.
    void start(Downloads& downloads);
    // Runs the intent after those that came before it.
    asio::awaitable<void> accept(Intent intent);
    // Ends what runs, and leaves nothing that would use the engine afterwards.
    asio::awaitable<void> close();

private:
    // An intent in the queue, with what was read for it.
    struct Request {
        Intent intent;
        DroppedFiles files{};
    };

    // Runs what is in the queue, unless a coroutine does that already.
    asio::awaitable<void> drain();
    // Reads the dropped files beside the queue, and then puts the drop into it. The parameter as for publish().
    asio::awaitable<void> readThenQueue(Intent intent, std::shared_ptr<Core> self);
    // The one notice of the intent, if it has one.
    QueueOperations::Result carryOut(const Request& request);
    void openFolderOf(Uuid id);
    // The names of the files of the scripts directory, read on the thread for files.
    asio::awaitable<std::vector<std::string>> scriptNames();
    // The configuration as it is, for the settings.
    asio::awaitable<void> sendSettings();
    // The parameter as for publish().
    asio::awaitable<void> openFolder(std::filesystem::path folder, std::shared_ptr<Core> self);
    // Asks the server beside the queue of intents. The preview before is cancelled.
    void startPreview(const intent::Preview& asked);
    void cancelPreview();
    // The last parameter as for publish(), `cancel` as `preview_`.
    asio::awaitable<void> preview(intent::Preview asked, std::shared_ptr<asio::cancellation_signal> cancel,
                                  std::shared_ptr<Core> self);
    // Something that a snapshot shows may be different now.
    void changed(bool urgent);
    // The parameter keeps the object for as long as the coroutine exists.
    asio::awaitable<void> publish(std::shared_ptr<Core> self);
    asio::awaitable<void> build();
    asio::awaitable<void> loadTranslator(std::string language);

    Engine& engine_;
    const ControllerOptions options_;
    Downloads* downloads_ = nullptr;
    Subscription subscription_{};
    StopFlag stopped_{};
    std::optional<QueueOperations> operations_{};  // from start() on
    bool closing_ = false;

    std::deque<Request> queue_{};
    bool draining_ = false;  // a coroutine is running the intents of the queue
    size_t reads_ = 0;       // of dropped files that have not come to the queue yet
    // Of close(), cancelled when the queue is empty and no read is left.
    asio::steady_timer* drained_ = nullptr;
    // Of the preview that runs, which is the one that was asked for last. The completion handler of its coroutine
    // shares it, because the cancellation state of the coroutine is kept in the signal.
    std::shared_ptr<asio::cancellation_signal> preview_{};

    PublishState state_{};
    asio::steady_timer* publisher_ = nullptr;  // cancelled when the next build may be due earlier
    std::optional<Uuid> focus_{};
    std::shared_ptr<const Translator> translator_{};
    std::string language_{};  // of `translator_`, as the configuration has it
    // The files of `translator_` are to be read again. A flag, so that a load that runs meanwhile does not end it.
    bool reread_texts_ = false;
    std::shared_ptr<const Snapshot> last_{};
    BuildCounts counts_{};
    ThreadCheck thread_;
};

void Controller::Core::start(Downloads& downloads) {
    // The object was made on the window thread.
    thread_.bind();
    downloads_ = &downloads;
    operations_.emplace(downloads, stopped_, options_.log);
    subscription_ = downloads.subscribe([this](const DownloadEvent& /*event*/) { changed(false); });
    options_.select_folder(defaultFolderId(downloads.config()));
    asio::co_spawn(engine_.executor(), publish(shared_from_this()), rethrow);
}

asio::awaitable<void> Controller::Core::accept(Intent intent) {
    thread_.check();
    const auto* const registered = std::get_if<intent::Register>(&intent);
    const auto* const dropped = registered ? std::get_if<DroppedData>(&registered->input) : nullptr;
    if (dropped && !dropped->paths.empty()) {
        ++reads_;
        asio::co_spawn(engine_.executor(), readThenQueue(std::move(intent), shared_from_this()), rethrow);
        co_return;
    }
    queue_.push_back({.intent = std::move(intent)});
    co_await drain();
}

asio::awaitable<void> Controller::Core::readThenQueue(Intent intent, std::shared_ptr<Core> /*self*/) {
    // The coroutine can begin after close() has ended.
    if (stopped_.isSet()) co_return;
    try {
        auto paths = std::get<DroppedData>(std::get<intent::Register>(intent).input).paths;
        DroppedFiles files = co_await stopped_.after(
                engine_.files().run([paths = std::move(paths)] { return readDroppedFiles(paths); }));
        queue_.push_back({.intent = std::move(intent), .files = std::move(files)});
        --reads_;
        co_await drain();
    } catch (const Stopped&) {
        co_return;
    }
}

asio::awaitable<void> Controller::Core::drain() {
    if (std::exchange(draining_, true)) co_return;
    try {
        while (!queue_.empty()) {
            const Request next = std::move(queue_.front());
            queue_.pop_front();
            if (options_.before_intent) co_await stopped_.after(options_.before_intent(next.intent));
            std::optional<Notice> notice = co_await stopped_.after(carryOut(next));
            if (notice) options_.sink(ui_event::Noticed{.notice = std::move(*notice)});
            changed(false);
        }
    } catch (const Stopped&) {
        co_return;
    }
    draining_ = false;
    if (drained_ && reads_ == 0) drained_->cancel();
}

QueueOperations::Result Controller::Core::carryOut(const Request& request) {
    const Intent& intent = request.intent;
    QueueOperations& operations = *operations_;
    if (const auto* focus = std::get_if<intent::Focus>(&intent)) {
        if (focus_ != focus->id) {
            focus_ = focus->id;
            changed(true);
        }
    } else if (const auto* selected = std::get_if<intent::SelectFolder>(&intent)) {
        options_.select_folder(selected->folder);
    } else if (const auto* registered = std::get_if<intent::Register>(&intent)) {
        co_return co_await operations.add(urlsOfInput(registered->input, request.files), registered->folder);
    } else if (const auto* added = std::get_if<intent::Add>(&intent)) {
        FoundUrls found;
        found.urls = added->expand ? expandUrl(added->url) : std::vector{added->url};
        if (found.urls.empty()) found.summary.invalid_ranges = 1;
        co_return co_await operations.add(std::move(found), added->folder, added->referrer);
    } else if (const auto* asked = std::get_if<intent::Preview>(&intent)) {
        startPreview(*asked);
    } else if (const auto* moving = std::get_if<intent::ChangeFolder>(&intent)) {
        co_return co_await operations.changeFolder(moving->targets, moving->folder);
    } else if (const auto* edit = std::get_if<intent::EditItems>(&intent)) {
        co_return co_await operations.edit(*edit);
    } else if (std::holds_alternative<intent::Quit>(intent)) {
        options_.sink(ui_event::Quit{});
    } else if (const auto* toggle = std::get_if<intent::Toggle>(&intent)) {
        co_return co_await operations.toggle(toggle->reference, toggle->targets);
    } else if (const auto* retry = std::get_if<intent::Retry>(&intent)) {
        co_return co_await operations.retry(retry->targets);
    } else if (const auto* deleted = std::get_if<intent::Delete>(&intent)) {
        co_return co_await operations.deleteTasks(deleted->targets);
    } else if (std::holds_alternative<intent::UndoDelete>(intent)) {
        co_return co_await operations.undoDelete();
    } else if (const auto* reorder = std::get_if<intent::Reorder>(&intent)) {
        co_return co_await operations.reorder(reorder->targets, reorder->to);
    } else if (const auto* open = std::get_if<intent::OpenFolder>(&intent)) {
        openFolderOf(open->id);
    } else if (std::holds_alternative<intent::ResumeAll>(intent)) {
        co_return co_await operations.resumeAll();
    } else if (std::holds_alternative<intent::PauseAll>(intent)) {
        co_return co_await operations.pauseAll();
    } else if (const auto* started = std::get_if<intent::StartFolder>(&intent)) {
        co_return co_await operations.startFolder(started->folder);
    } else if (const auto* stopped = std::get_if<intent::StopFolder>(&intent)) {
        co_return co_await operations.stopFolder(stopped->folder);
    } else if (const auto* emptied = std::get_if<intent::DeleteFolderTasks>(&intent)) {
        co_return co_await operations.deleteFolderTasks(emptied->folder);
    } else if (std::holds_alternative<intent::ClearHistory>(intent)) {
        operations.clearHistory();
    } else if (const auto* limit = std::get_if<intent::SetMaxConcurrent>(&intent)) {
        co_return co_await operations.setMaxConcurrent(limit->limit);
    } else if (std::holds_alternative<intent::OpenSettings>(intent)) {
        co_await sendSettings();
    } else if (const auto* apply = std::get_if<intent::ApplySettings>(&intent)) {
        AppliedSettings applied = co_await applySettings(*downloads_, stopped_, apply->original, apply->draft);
        options_.sink(ui_event::SettingsApplied{.request = apply->request, .refusal = std::move(applied.refusal)});
        // After the answer: the dialog closes with it, and the notice belongs in the status bar.
        if (!applied.restart.empty()) co_return notice::RestartRequired{.fields = std::move(applied.restart)};
    } else if (std::holds_alternative<intent::CreateFolder>(intent)) {
        std::expected<std::string, Refusal> created = co_await createFolder(*downloads_, stopped_);
        if (!created) co_return notice::Failed{.refusal = std::move(created.error())};
        std::vector<std::string> files = co_await scriptNames();
        options_.sink(ui_event::FolderCreated{
                .id = std::move(*created), .config = downloads_->config(), .script_files = std::move(files)});
    } else if (const auto* removing = std::get_if<intent::DeleteFolder>(&intent)) {
        QueueOperations::FolderRemoval removal = co_await operations.deleteFolder(removing->folder);
        if (removal.removed) options_.sink(ui_event::FolderDeleted{.id = removing->folder});
        co_return std::move(removal.notice);
    } else if (std::holds_alternative<intent::ReloadConfig>(intent)) {
        const std::expected<void, ConfigError> reloaded = co_await stopped_.after(downloads_->reloadConfig());
        if (!reloaded) {
            const Refusal::Kind kind = reloaded.error().kind == ConfigError::Kind::Busy
                                               ? Refusal::Kind::ReloadWhileActive
                                               : Refusal::Kind::ReloadConfig;
            co_return notice::Failed{.refusal = {.kind = kind, .detail = reloaded.error().message}};
        }
        reread_texts_ = true;
        co_await sendSettings();
        co_return notice::ConfigReloaded{};
    } else if (std::holds_alternative<intent::ReloadScripts>(intent)) {
        Hooks* const hooks = engine_.hooks();
        if (!hooks) co_return notice::Failed{.refusal = {.kind = Refusal::Kind::ScriptsDisabled}};
        const std::expected<void, Error> reloaded = co_await stopped_.after(hooks->reload());
        if (!reloaded) {
            co_return notice::Failed{
                    .refusal = {.kind = Refusal::Kind::ReloadScripts, .detail = reloaded.error().message}};
        }
        co_return notice::ScriptsReloaded{};
    }
    co_return std::nullopt;
}

void Controller::Core::openFolderOf(Uuid id) {
    const DownloadTask* task = downloads_->task(id);
    if (!task) task = downloads_->historyTask(id);
    if (!task) return;
    // Not waited for: a folder on a share can take long, and the intents after this one are not to wait for it.
    asio::co_spawn(engine_.executor(), openFolder(saveDirectory(downloads_->config(), *task), shared_from_this()),
                   rethrow);
}

asio::awaitable<void> Controller::Core::openFolder(std::filesystem::path folder, std::shared_ptr<Core> /*self*/) {
    // The coroutine can begin after close() has ended.
    if (stopped_.isSet()) co_return;
    try {
        const bool opened = co_await stopped_.after(engine_.files().run(
                [open = options_.open_folder, folder] { return isDirectory(folder) && open(folder); }));
        if (!opened) options_.sink(ui_event::Noticed{.notice = notice::OpenFailed{.path = pathText(folder)}});
    } catch (const Stopped&) {
        co_return;
    }
}

asio::awaitable<std::vector<std::string>> Controller::Core::scriptNames() {
    co_return co_await stopped_.after(
            engine_.files().run([directory = options_.config_dir, scripts = downloads_->config().scripts] {
                std::vector<std::string> names;
                for (const std::filesystem::path& file : scanScriptFiles(scriptsDirectory(directory, scripts))) {
                    names.push_back(pathText(file));
                }
                return names;
            }));
}

asio::awaitable<void> Controller::Core::sendSettings() {
    std::vector<std::string> files = co_await scriptNames();
    options_.sink(ui_event::SettingsRead{.config = downloads_->config(), .script_files = std::move(files)});
}

void Controller::Core::startPreview(const intent::Preview& asked) {
    cancelPreview();
    auto cancel = std::make_shared<asio::cancellation_signal>();
    preview_ = cancel;
    asio::co_spawn(engine_.executor(), preview(asked, cancel, shared_from_this()),
                   asio::bind_cancellation_slot(cancel->slot(),
                                                [self = shared_from_this(), cancel](const std::exception_ptr& error) {
                                                    // One that was cancelled before it began ends with
                                                    // operation_aborted, which is no failure.
                                                    if (self->preview_ != cancel) return;
                                                    self->preview_.reset();
                                                    rethrow(error);
                                                }));
}

void Controller::Core::cancelPreview() {
    if (const auto running = std::exchange(preview_, nullptr)) running->emit(asio::cancellation_type::terminal);
}

asio::awaitable<void> Controller::Core::preview(intent::Preview asked,
                                                std::shared_ptr<asio::cancellation_signal> cancel,
                                                std::shared_ptr<Core> /*self*/) {
    // The cancelled request ends with its result, so that the check below is reached.
    co_await asio::this_coro::throw_if_cancelled(false);
    // The headers of the download that the folder would give, with the referrer of the request.
    DownloadTask as_if = newTask(asked.url, asked.folder, downloads_->config(), Timestamp{});
    if (!asked.referrer.empty()) setHeader(as_if, "Referer", asked.referrer);
    try {
        const std::expected<ServerInfo, Error> info = co_await stopped_.after(engine_.preview(std::move(as_if)));
        // A newer preview has taken the place of this one.
        if (preview_ != cancel) co_return;
        ui_event::Previewed answer{.request = asked.request};
        if (info) {
            answer.result = PreviewInfo{.status = info->status,
                                        .size = info->size,
                                        .resume_supported = info->resume_supported,
                                        .filename = info->filename,
                                        .last_modified = info->last_modified,
                                        .etag = info->etag};
        } else {
            answer.result = std::unexpected(info.error().message);
        }
        options_.sink(std::move(answer));
    } catch (const Stopped&) {
        co_return;
    }
}

asio::awaitable<void> Controller::Core::close() {
    thread_.check();
    closing_ = true;
    subscription_.reset();
    if (publisher_) publisher_->cancel();
    if (draining_ || reads_ > 0) {
        asio::steady_timer drained(engine_.executor(), options_.stop_limit);
        drained_ = &drained;
        co_await drained.async_wait(asio::as_tuple(asio::use_awaitable));
        drained_ = nullptr;
    }
    // Without a further wait: from here on an intent that resumes ends at once, and so does a preview, so that a server
    // that does not answer does not delay the end.
    stopped_.set();
    cancelPreview();
    if (!draining_ && reads_ == 0) co_return;
    const size_t left = queue_.size() + (draining_ ? 1 : 0) + reads_;
    queue_.clear();
    options_.log(LogLevel::Warn, std::format("{} request(s) of the window were not run to the end", left));
}

void Controller::Core::changed(bool urgent) {
    const bool wake = urgent || !state_.dirty;
    state_.dirty = true;
    state_.urgent = state_.urgent || urgent;
    if (wake && publisher_) publisher_->cancel();
}

asio::awaitable<void> Controller::Core::publish(std::shared_ptr<Core> /*self*/) {
    asio::steady_timer timer(engine_.executor());
    publisher_ = &timer;
    try {
        while (!closing_) {
            const TimePoint time = std::chrono::steady_clock::now();
            const std::optional<TimePoint> due = nextBuild(state_, time);
            if (due && *due <= time) {
                co_await build();
                continue;
            }
            // No change can come between the look above and the wait, so none is missed.
            timer.expires_at(due.value_or(TimePoint::max()));
            co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
        }
    } catch (const Stopped&) {
        // The timer goes with this frame, and close() has used the pointer for the last time.
    }
    publisher_ = nullptr;
}

asio::awaitable<void> Controller::Core::build() {
    // Before the wait below, so that a change during it causes another build.
    state_.dirty = false;
    state_.urgent = false;
    const std::string language = downloads_->config().general.language;
    if (!translator_ || reread_texts_ || language != language_) {
        reread_texts_ = false;
        co_await loadTranslator(language);
        if (closing_) co_return;
    }
    const SnapshotInput input{.focus = focus_,
                              .undo_batches = operations_->undoBatches(),
                              .translator = translator_,
                              .now = options_.now()};
    Snapshot snapshot = buildSnapshot(*downloads_, input, counts_);
    state_.active = snapshot.active;
    state_.last_end = std::chrono::steady_clock::now();
    if (last_ && *last_ == snapshot) co_return;
    last_ = std::make_shared<const Snapshot>(std::move(snapshot));
    options_.sink(ui_event::SnapshotChanged{.snapshot = last_});
}

asio::awaitable<void> Controller::Core::loadTranslator(std::string language) {
    const OverrideFiles files = co_await stopped_.after(engine_.files().run(
            [directory = options_.config_dir.path() / "locales"] { return readOverrides(directory); }));
    translator_ = std::make_shared<const Translator>(language, files.texts);
    language_ = std::move(language);
    for (const std::string& problem : files.problems) options_.log(LogLevel::Warn, problem);
    for (const std::string& problem : translator_->problems()) options_.log(LogLevel::Warn, problem);
}

Controller::Controller(Engine& engine, ControllerOptions options)
    : engine_(engine), core_(std::make_shared<Core>(engine, std::move(options))) {
    engine_.run([core = core_](Downloads& downloads) -> asio::awaitable<void> {
        core->start(downloads);
        co_return;
    });
}

Controller::~Controller() { stop(); }

void Controller::send(Intent intent) {
    window_thread_.check();
    if (stopped_) return;
    engine_.run([core = core_, intent = std::move(intent)](Downloads& /*downloads*/) { return core->accept(intent); });
}

void Controller::stop() {
    window_thread_.check();
    if (std::exchange(stopped_, true)) return;
    const auto done = std::make_shared<std::promise<void>>();
    const std::future<void> closed = done->get_future();
    const bool accepted = engine_.run([core = core_, done](Downloads& /*downloads*/) -> asio::awaitable<void> {
        co_await core->close();
        done->set_value();
    });
    // Refused only once the engine shuts down, after which it runs nothing. wait() and not get(): a command that the
    // engine destroys without running it breaks the promise, which ends the wait as well.
    if (accepted) closed.wait();
}

}  // namespace dwso
