#include "engine/engine.h"

#include <algorithm>
#include <asio/any_io_executor.hpp>
#include <asio/as_tuple.hpp>
#include <asio/awaitable.hpp>
#include <asio/co_spawn.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/use_awaitable.hpp>
#include <chrono>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/mutex.h"
#include "engine/attempt.h"
#include "engine/downloads.h"
#include "engine/hooks.h"
#include "engine/http_thread.h"
#include "engine/proxy.h"
#include "engine/requests.h"
#include "engine/response.h"
#include "engine/script_hooks.h"
#include "engine/store.h"
#include "engine/worker_thread.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/task.h"

namespace dwso {
namespace {

void rethrow(const std::exception_ptr& error) {
    if (error) std::rethrow_exception(error);
}

// A coroutine that is a lambda keeps its captures in the lambda and not in its frame, so the function has to live as
// long as the coroutine does.
asio::awaitable<void> invoke(std::function<asio::awaitable<void>(Downloads&)> command, Downloads& downloads) {
    co_await command(downloads);
}

// 0 stays 0, which is no limit. A limit of years, as a file edited by hand can have, stays within what the clocks hold.
std::chrono::milliseconds bounded(uint64_t count, std::chrono::milliseconds unit) {
    constexpr std::chrono::milliseconds kLongest = std::chrono::days(365);
    const auto most = static_cast<uint64_t>(kLongest / unit);
    return unit * static_cast<std::chrono::milliseconds::rep>(std::min(count, most));
}

}  // namespace

RequestTimeouts requestTimeouts(const Network& network, std::chrono::milliseconds stall) {
    return {.connect = bounded(network.connect_timeout_secs, std::chrono::seconds(1)),
            .request = bounded(network.request_timeout_secs, std::chrono::seconds(1)),
            .stall = stall};
}

std::unique_ptr<Engine> Engine::start(EngineOptions options) {
    std::unique_ptr<Engine> engine(new Engine(std::move(options)));
    engine->thread_ = std::thread([started = engine.get()] { started->serve(); });
    engine->ready_.wait();
    return engine;
}

Engine::~Engine() { shutdown(); }

Downloads& Engine::downloads() {
    engine_thread_.check();
    return *downloads_;
}

Hooks* Engine::hooks() const {
    engine_thread_.check();
    return hooks_;
}

WorkerThread& Engine::files() const {
    engine_thread_.check();
    return *files_;
}

asio::awaitable<std::expected<ServerInfo, Error>> Engine::preview(DownloadTask as_if) {
    engine_thread_.check();
    std::expected<std::vector<Header>, Error> headers = requestHeaders(as_if, downloads_->config());
    if (!headers) co_return std::unexpected(std::move(headers.error()));
    RequestResult head = co_await requests_->head(std::move(as_if.url), std::move(*headers));
    if (head.http.end != HttpEnd::Answered) co_return std::unexpected(Error{std::move(head.http.error)});
    co_return readResponse(head.http.status, head.http.headers);
}

bool Engine::run(std::function<asio::awaitable<void>(Downloads&)> command) {
    // Posted under the lock: a command that is accepted is queued before the shutdown is.
    const MutexLock lock(mutex_);
    if (closing_) return false;
    asio::post(*context_, [this, accepted = std::move(command)]() mutable {
        asio::co_spawn(*context_, invoke(std::move(accepted), *downloads_), rethrow);
    });
    return true;
}

void Engine::shutdown() {
    const std::scoped_lock whole(shutdown_mutex_);
    {
        const MutexLock lock(mutex_);
        if (closing_) return;
        closing_ = true;
        asio::post(*context_, [this] { asio::co_spawn(*context_, stop(), rethrow); });
    }
    thread_.join();
}

void Engine::serve() {
    engine_thread_.bind();
    asio::io_context& context = *context_;
    {
        // The objects are made here because their thread checks bind them to this thread. They are destroyed in the
        // reverse order, which joins the Files, HTTP and Store threads, and all of that before the context.
        Store store(options_.config_dir, options_.default_directory, options_.on_queue_write);
        LoadedFiles loaded;
        asio::co_spawn(context, store.load(), [&loaded](const std::exception_ptr& error, LoadedFiles files) {
            rethrow(error);
            loaded = std::move(files);
        });
        context.run();  // until the files are read
        context.restart();

        report_.config_error = loaded.config_error;
        report_.config_save_error = loaded.config_save_error;
        report_.queue_error = loaded.queue_error;
        for (const auto& error : {report_.config_error, report_.config_save_error, report_.queue_error}) {
            if (error && options_.log) options_.log(LogLevel::Error, *error);
        }

        const Config& config = loaded.config;
        HttpThread http(executor_);
        Requests requests(http, ProxyRules(options_.proxy), requestTimeouts(config.network, options_.stall_timeout));
        WorkerThread files;
        // Before the attempts and the downloads, which use them.
        std::shared_ptr<Hooks> hooks = options_.hooks;
        if (!hooks && options_.run_scripts && config.scripts.enabled && !report_.config_error) {
            ScriptOptions scripts = scriptOptions(options_.config_dir, config.scripts);
            scripts.log = options_.log;
            hooks = std::make_shared<ScriptHooks>(executor_, std::move(scripts));
        }
        DownloadAttempts attempts(requests, files, hooks.get());
        const uint32_t retries = config.download.retry_count;
        DownloadsSettings settings{.attempts = retries == std::numeric_limits<uint32_t>::max() ? retries : retries + 1,
                                   .retry_delay_secs = config.download.retry_delay_secs,
                                   .claim_wait = bounded(config.download.claim_wait_ms, std::chrono::milliseconds(1)),
                                   .second = options_.second,
                                   .auto_start = options_.auto_start,
                                   .folders_known = !report_.config_error,
                                   .log = options_.log,
                                   .hooks = hooks.get()};
        Attempts* used = options_.attempts ? options_.attempts.get() : &attempts;
        Downloads downloads(executor_, std::move(settings), std::move(loaded.config), std::move(loaded.tasks), store,
                            *used);
        report_.recovered.assign(downloads.recovered().begin(), downloads.recovered().end());

        auto work = asio::make_work_guard(context);
        asio::steady_timer period(context);
        downloads_ = &downloads;
        hooks_ = hooks.get();
        files_ = &files;
        requests_ = &requests;
        period_ = &period;
        Subscription observer;
        if (options_.on_event) {
            observer = downloads.subscribe(
                    [this, &downloads](const DownloadEvent& event) { options_.on_event(downloads, event); });
        }
        // The first tick starts the interrupted tasks of the folders that start by themselves, so it comes before any
        // command.
        downloads.tick();
        asio::co_spawn(context, tickPeriodically(), rethrow);
        ready_.count_down();
        context.run();  // until stop() ends it

        // What is left, such as a command that waits for a save, ends while everything that it uses is still there. A
        // run that did not end for its stop has had its time, and is not waited for again.
        context.restart();
        work.reset();
        if (downloads.hasRuns()) {
            context.poll();
        } else {
            context.run_for(options_.stop_limit);
        }
        // Read only now, so that a save which was still running at the stop counts too.
        if (!report_.queue_error) save_error_ = downloads.saveError();
        downloads_ = nullptr;
        hooks_ = nullptr;
        files_ = nullptr;
        requests_ = nullptr;
    }
    // Destroys the coroutines that have not ended. Nothing of them runs any more.
    context_.reset();
}

asio::awaitable<void> Engine::tickPeriodically() {
    while (!stopping_) {
        period_->expires_after(options_.save_period);
        co_await period_->async_wait(asio::as_tuple(asio::use_awaitable));
        if (!stopping_) downloads_->tick();
    }
}

asio::awaitable<void> Engine::stop() {
    stopping_ = true;
    period_->cancel();
    co_await downloads_->shutdown(options_.stop_limit);
    // A run is left when a handler of `completed` takes too long: its download is then recorded without its changes.
    if (hooks_ && downloads_->hasRuns()) {
        hooks_->interrupt();
        co_await downloads_->waitForRuns(options_.stop_limit);
    }
    // Before the other threads are joined, so that a disk of downloads that does not answer does not prevent it.
    co_await downloads_->saveChanges();
    if (hooks_) {
        // Also the handlers that nobody waits for, such as `error` of a download that has just failed.
        co_await hooks_->drain(options_.stop_limit);
        hooks_->interrupt();
    }
    context_->stop();
}

}  // namespace dwso
