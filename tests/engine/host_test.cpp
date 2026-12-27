// The replies to the requests, on an engine whose attempts end when a test says so.

#include "engine/host.h"

#include <algorithm>
#include <asio/awaitable.hpp>
#include <asio/bind_cancellation_slot.hpp>
#include <asio/cancellation_signal.hpp>
#include <asio/co_spawn.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/uuid.h"
#include "engine/downloads.h"
#include "engine/engine.h"
#include "engine/fake_attempts.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/messages.h"
#include "model/queue_file.h"
#include "model/task.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

using testing::FakeAttempts;
using testing::makeTask;
using testing::readFile;
using testing::TempDir;
using namespace std::chrono_literals;

// A config directory, the engine on it and the host of that engine. The folder `a` is the default one, `b` is that of
// the name `other`. An attempt is the only one unless a test allows retries.
struct Home {
    Home() : directory(resolveConfigDir({.override_dir = temp.path()}).value()) {
        config = testing::testConfig(temp.path() / "downloads");
        config.download.retry_count = 0;
        config.download.retry_delay_secs = 3600;
        config.download.claim_wait_ms = 3'600'000;  // so that no run is given up as busy because the machine is slow
    }

    Home(const Home&) = delete;
    Home& operator=(const Home&) = delete;

    void start() {
        ConfigFile file(directory.configFile(), pathText(temp.path()));
        file.load();
        REQUIRE(file.replace(config));
        QueueFile saved(directory.queueFile());
        REQUIRE(saved.load());
        if (!queue.empty()) REQUIRE(saved.save(queue));
        if (broken_config) REQUIRE(writeAtomic(directory.configFile(), *broken_config));
        if (broken_queue) REQUIRE(writeAtomic(directory.queueFile(), *broken_queue));

        engine = Engine::start({.config_dir = directory,
                                .default_directory = pathText(temp.path()),
                                .run_scripts = run_scripts,
                                .attempts = attempts});
        host.emplace(*engine, HostOptions{.config_dir = directory,
                                          .pipe_name = R"(\\.\pipe\dwso-test-host)",
                                          .version = "9.8.7",
                                          .pid = 4321,
                                          .config_error = engine->loadReport().config_error,
                                          .queue_error = engine->loadReport().queue_error,
                                          .may_start = may_start,
                                          .default_folder = default_folder});
    }

    // Runs the function on the engine thread.
    template <class F>
    auto onEngine(F function) {
        using T = std::invoke_result_t<F&>;
        auto result = std::make_shared<std::promise<T>>();
        std::future<T> future = result->get_future();
        REQUIRE(engine->run([result, function = std::move(function)](Downloads&) mutable -> asio::awaitable<void> {
            if constexpr (std::is_void_v<T>) {
                function();
                result->set_value();
            } else {
                result->set_value(function());
            }
            co_return;
        }));
        REQUIRE(future.wait_for(20s) == std::future_status::ready);
        return future.get();
    }

    // Here, because it uses onEngine().
    ~Home() {
        if (!engine) return;
        // Their timers belong to the context of the engine, and go before it.
        onEngine([this] { attempts->calls.clear(); });
        engine->shutdown();
    }

    std::future<Response> begin(Request request) {
        auto result = std::make_shared<std::promise<Response>>();
        std::future<Response> future = result->get_future();
        REQUIRE(engine->run([this, result, asked = std::move(request)](Downloads&) -> asio::awaitable<void> {
            result->set_value(co_await host->answer(asked));
        }));
        return future;
    }

    static Response take(std::future<Response>& future) {
        REQUIRE(future.wait_for(20s) == std::future_status::ready);
        return future.get();
    }

    Response ask(Request request) {
        std::future<Response> future = begin(std::move(request));
        return take(future);
    }

    template <class T>
    T expect(Request request) {
        Response reply = ask(std::move(request));
        const auto* error = std::get_if<response::Error>(&reply);
        INFO((error ? error->message : std::string("another reply")));
        REQUIRE(std::holds_alternative<T>(reply));
        return std::get<T>(std::move(reply));
    }

    std::string done(Request request) { return expect<response::Ok>(std::move(request)).message; }

    response::Error refused(Request request) { return expect<response::Error>(std::move(request)); }

    Uuid add(const std::string& url = "http://host.test/file.bin",
             const std::optional<std::string>& folder = std::nullopt, bool immediate = false) {
        const auto added = expect<response::Added>(request::Add{.url = url, .folder = folder, .immediate = immediate});
        REQUIRE(added.added.size() == 1);
        return added.added.front().id;
    }

    void until(const std::function<bool()>& condition) {
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        while (!onEngine(condition)) {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(1ms);
        }
    }

    void untilRunning(Uuid id) {
        until([this, id] { return attempts->running(id) != nullptr; });
    }

    void writeScript(const std::string& name, std::string_view text) const {
        std::filesystem::create_directories(temp.path() / "scripts");
        REQUIRE(writeAtomic(temp.path() / "scripts" / name, text));
    }

    std::map<std::string, bool> savedSwitches() const {
        ConfigFile file(directory.configFile(), pathText(temp.path()));
        return file.load().scripts.files;
    }

    // On the engine thread.
    void endNow(Uuid id, AttemptResult result) const {
        FakeAttempts::Call* call = attempts->running(id);
        REQUIRE(call);
        call->result = std::move(result);
        call->wake.cancel();
    }

    void end(Uuid id, AttemptResult result) {
        untilRunning(id);
        onEngine([&] { endNow(id, std::move(result)); });
    }

    void succeed(Uuid id) {
        end(id, {.complete = true});
        until([this, id] { return engine->downloads().historyTask(id) != nullptr; });
    }

    std::optional<DownloadTask> task(Uuid id) {
        return onEngine([this, id] {
            const DownloadTask* found = engine->downloads().task(id);
            return found ? std::optional(*found) : std::nullopt;
        });
    }

    std::vector<Uuid> order(const std::string& folder) {
        return onEngine([this, &folder] {
            std::vector<Uuid> ids;
            for (const DownloadTask& each : engine->downloads().tasks(folder)) ids.push_back(each.id);
            return ids;
        });
    }

    // Whether the reply is still to come after the engine has done what was waiting.
    bool goesOn(const std::future<Response>& future) {
        onEngine([] {});
        return future.wait_for(0s) != std::future_status::ready;
    }

    TempDir temp;
    ConfigDir directory;
    Config config{};
    std::vector<DownloadTask> queue;  // of the file before the start
    std::optional<std::string> broken_config;
    std::optional<std::string> broken_queue;
    bool may_start = true;
    std::function<std::string()> default_folder;
    bool run_scripts = false;
    std::shared_ptr<FakeAttempts> attempts = std::make_shared<FakeAttempts>();
    std::unique_ptr<Engine> engine;
    std::optional<Host> host;
};

response::Waited waited(std::future<Response>& future) {
    Response reply = Home::take(future);
    REQUIRE(std::holds_alternative<response::Waited>(reply));
    return std::get<response::Waited>(std::move(reply));
}

request::ConfigSet configSet(std::string key, std::string value) {
    return {.key = std::move(key), .value = std::move(value)};
}

TEST_CASE("A ping is answered with the protocol, the process and the version") {
    Home home;
    home.start();

    CHECK(home.ask(request::Ping{}) == Response(response::Pong{.protocol = 1, .pid = 4321, .version = "9.8.7"}));
}

TEST_CASE("A shutdown request is only answered") {
    Home home;
    home.start();

    CHECK(home.done(request::Shutdown{}) == "shutting down");
    CHECK(home.done(request::StartAll{}) == "Started 0 download(s)");
}

TEST_CASE("The status counts the downloads by their status and names the pipe and the directory") {
    Home home;
    home.queue = {makeTask("http://host.test/1", "a"), makeTask("http://host.test/2", "b"),
                  makeTask("http://host.test/3", "a", DownloadStatus::Paused),
                  makeTask("http://host.test/4", "a", DownloadStatus::Error),
                  makeTask("http://host.test/5", "a", DownloadStatus::Completed)};
    home.start();
    home.succeed(home.add("http://host.test/6", std::nullopt, true));

    const DaemonStatus status = home.expect<response::Status>(request::Status{}).status;

    CHECK(status.pending == 2);
    CHECK(status.downloading == 0);
    CHECK(status.paused == 1);
    CHECK(status.error == 1);
    CHECK(status.history == 1);
    CHECK(status.pid == 4321);
    CHECK(status.version == "9.8.7");
    CHECK(status.pipe_name == R"(\\.\pipe\dwso-test-host)");
    CHECK(status.config_dir == pathText(home.directory.path()));
    CHECK_FALSE(status.scripts_active);
}

TEST_CASE("While a file did not load, the requests that change the queue are refused and the others are answered") {
    const bool config_broken = GENERATE(false, true);
    Home home;
    const DownloadTask task = makeTask("http://host.test/file.bin", "a", DownloadStatus::Paused);
    home.queue = {task};
    (config_broken ? home.broken_config : home.broken_queue) = "[[[";
    home.start();
    const std::string queue = readFile(home.directory.queueFile());
    const std::string config = readFile(home.directory.configFile());
    const response::Error expected{.code = ErrorCode::Internal,
                                   .message = config_broken ? "config.toml could not be loaded; fix it first"
                                                            : "queue.json could not be loaded; fix it first"};

    const std::vector<Request> changing{request::Add{.url = "http://host.test/new.bin"},
                                        request::Start{.id = task.id},
                                        request::Pause{.id = task.id},
                                        request::Remove{.id = task.id},
                                        request::StartAll{},
                                        request::PauseAll{},
                                        request::Modify{.id = task.id, .edit = {.clear_referrer = true}},
                                        request::Move{.id = task.id, .op = move_op::ToTop{}},
                                        request::Priority{.id = task.id, .priority = 1}};
    for (const Request& request : changing) {
        CHECK(isMutating(request));
        CHECK(home.refused(request) == expected);
    }

    const std::vector<Request> others{request::Ping{},
                                      request::Status{},
                                      request::Shutdown{},
                                      request::List{},
                                      request::Get{.id = task.id},
                                      request::Wait{.id = Uuid::random()},
                                      request::ReloadScripts{},
                                      request::SetScriptEnabled{.name = "a.js"},
                                      request::ConfigGet{.key = "download.max_concurrent"},
                                      configSet("download.max_concurrent", "7")};
    for (const Request& request : others) {
        CHECK_FALSE(isMutating(request));
        CHECK(home.ask(request) != Response(expected));
    }
    if (config_broken) {
        const response::Error error = home.refused(configSet("download.max_concurrent", "7"));
        CHECK(error.code == ErrorCode::Internal);
        CHECK(error.message.starts_with("failed to save config: "));
        CHECK(readFile(home.directory.configFile()) == config);
    }
    CHECK(readFile(home.directory.queueFile()) == queue);
}

TEST_CASE("An add keeps the brackets of a URL that is not to be expanded, and takes its headers and referrer") {
    Home home;
    home.start();

    const auto reply = home.expect<response::Added>(request::Add{.url = "http://host.test/f[1-3].zip",
                                                                 .referrer = "https://example.org/",
                                                                 .headers = {{"X-Test", "1"}},
                                                                 .no_expand = true});

    CHECK(reply.skipped.empty());
    REQUIRE(reply.added.size() == 1);
    CHECK(reply.added[0].url == "http://host.test/f[1-3].zip");
    CHECK(reply.added[0].folder_id == "a");
    CHECK_FALSE(reply.added[0].started);
    CHECK(home.task(reply.added[0].id)->headers ==
          std::map<std::string, std::string>{{"Referer", "https://example.org/"}, {"X-Test", "1"}});
}

TEST_CASE("An add expands a range in its URL") {
    Home home;
    home.start();

    const auto reply = home.expect<response::Added>(request::Add{.url = "http://host.test/f[1-3].zip"});

    REQUIRE(reply.added.size() == 3);
    CHECK(reply.added[2].url == "http://host.test/f3.zip");
}

TEST_CASE("An add names its folder by key or name, and without one goes to the default folder") {
    Home home;
    home.start();

    CHECK(home.task(home.add("http://host.test/1", "other"))->folder_id == "b");
    CHECK(home.task(home.add("http://host.test/2", "b"))->folder_id == "b");
    CHECK(home.task(home.add("http://host.test/3"))->folder_id == "a");
}

TEST_CASE("An add without a folder goes to the folder that the host is told of") {
    Home home;
    home.default_folder = [] { return std::string("b"); };
    home.start();

    CHECK(home.task(home.add())->folder_id == "b");
}

TEST_CASE("An add with a folder that there is not, also an empty text, is refused") {
    Home home;
    home.start();

    for (const std::string folder : {"nowhere", ""}) {
        const auto error = home.refused(request::Add{.url = "http://host.test/file.bin", .folder = folder});
        CHECK(error == response::Error{.code = ErrorCode::InvalidInput, .message = "unknown folder"});
    }
    CHECK(home.expect<response::Tasks>(request::List{}).tasks.empty());
}

TEST_CASE("An add skips what is no URL, a range that cannot be expanded and a duplicate where those are prevented") {
    Home home;
    home.config.folders["a"].prevent_duplicate_url = true;
    home.start();
    home.add();

    for (const auto& [url, reason] : {std::pair<std::string, std::string>{"not a url", "invalid_url"},
                                      {"http://host.test/[5-1]", "invalid_url"},
                                      {"http://host.test/file.bin", "duplicate"}}) {
        const auto reply = home.expect<response::Added>(request::Add{.url = url});
        CHECK(reply.added.empty());
        CHECK(reply.skipped == std::vector<SkippedUrl>{{.url = url, .reason = reason}});
    }
}

TEST_CASE("Where nothing may start, an add in a folder that starts by itself only queues") {
    Home home;
    home.config.folders["a"].auto_start_downloads = true;
    home.may_start = false;
    home.start();

    const auto reply =
            home.expect<response::Added>(request::Add{.url = "http://host.test/file.bin", .immediate = true});

    REQUIRE(reply.added.size() == 1);
    CHECK_FALSE(reply.added[0].started);
    CHECK_FALSE(reply.added[0].start_error);
    CHECK(home.task(reply.added[0].id)->status == DownloadStatus::Pending);
}

TEST_CASE("A list is filtered by status and folder") {
    Home home;
    const DownloadTask pending = makeTask("http://host.test/1", "a");
    const DownloadTask failed = makeTask("http://host.test/2", "a", DownloadStatus::Error);
    const DownloadTask other = makeTask("http://host.test/3", "b");
    home.queue = {pending, failed, other};
    home.start();
    const auto ids = [&](const request::List& filter) {
        std::vector<Uuid> found;
        for (const DownloadTask& task : home.expect<response::Tasks>(filter).tasks) found.push_back(task.id);
        return found;
    };

    CHECK(ids({}) == std::vector<Uuid>{pending.id, failed.id, other.id});
    CHECK(ids({.statuses = {DownloadStatus::Pending}}) == std::vector<Uuid>{pending.id, other.id});
    CHECK(ids({.folder = "other"}) == std::vector<Uuid>{other.id});
    CHECK(ids({.statuses = {DownloadStatus::Error}, .folder = "a"}) == std::vector<Uuid>{failed.id});
    CHECK(home.refused(request::List{.folder = "nowhere"}).message == "unknown folder");
}

TEST_CASE("A download is got from the queue, then from History") {
    Home home;
    home.start();
    const Uuid id = home.add();
    CHECK_FALSE(home.expect<response::Task>(request::Get{.id = id}).in_history);

    CHECK(home.done(request::Start{.id = id}) == "Started download: file.bin");
    home.succeed(id);

    const auto found = home.expect<response::Task>(request::Get{.id = id});
    CHECK(found.in_history);
    CHECK(found.task.status == DownloadStatus::Completed);
}

TEST_CASE("A download that there is not is not found") {
    Home home;
    home.start();
    const Uuid id = Uuid::random();
    const response::Error not_found{.code = ErrorCode::NotFound, .message = "Download not found"};

    for (const Request& request : std::vector<Request>{
                 request::Get{.id = id}, request::Start{.id = id}, request::Pause{.id = id}, request::Remove{.id = id},
                 request::Modify{.id = id}, request::Move{.id = id, .op = move_op::ToTop{}},
                 request::Priority{.id = id, .priority = 1}}) {
        CHECK(home.refused(request) == not_found);
    }
}

TEST_CASE("Start, pause and remove name the file of the download") {
    Home home;
    home.start();
    const Uuid id = home.add();

    CHECK(home.done(request::Start{.id = id}) == "Started download: file.bin");
    CHECK(home.done(request::Start{.id = id}) == "Download already running: file.bin");
    CHECK(home.done(request::Pause{.id = id}) == "Paused download: file.bin");
    CHECK(home.task(id)->status == DownloadStatus::Paused);
    CHECK(home.done(request::Remove{.id = id}) == "Removed download: file.bin");
    CHECK_FALSE(home.task(id));
}

TEST_CASE("A download that waits for a retry is running already") {
    Home home;
    home.config.download.retry_count = 1;
    home.start();
    const Uuid id = home.add("http://host.test/file.bin", std::nullopt, true);
    home.end(id, {.error = "boom"});
    home.until([&] { return home.engine->downloads().runState(id) == RunState::RetryBackoff; });

    CHECK(home.done(request::Start{.id = id}) == "Download already running: file.bin");
}

TEST_CASE("A start that a paused host refuses is an internal error") {
    Home home;
    for (int i = 0; i < 6; ++i) {
        home.queue.push_back(makeTask("http://host.test/" + std::to_string(i), "a"));
    }
    home.start();
    // Failures without a success in between pause the host.
    for (size_t i = 0; i < 5; ++i) {
        const Uuid id = home.queue[i].id;
        CHECK(home.done(request::Start{.id = id}) == "Started download: file.bin");
        home.end(id, {.error = "boom"});
        home.until([&] { return home.engine->downloads().runState(id) == RunState::Idle; });
    }

    const response::Error error = home.refused(request::Start{.id = home.queue[5].id});

    CHECK(error.code == ErrorCode::Internal);
    CHECK(error.message.starts_with("Circuit breaker open for domain 'host.test'"));
}

TEST_CASE("A download that finishes while a pause waits for it is not found") {
    Home home;
    home.start();
    const Uuid id = home.add("http://host.test/file.bin", std::nullopt, true);
    home.untilRunning(id);

    auto reply = std::make_shared<std::promise<Response>>();
    std::future<Response> future = reply->get_future();
    home.onEngine([&] {
        // On the engine thread, this runs the pause up to its wait; the attempt then finds its result and the stop.
        asio::co_spawn(home.engine->executor(), home.host->answer(request::Pause{.id = id}),
                       [reply](const std::exception_ptr& error, Response response) {
                           if (error) std::rethrow_exception(error);
                           reply->set_value(std::move(response));
                       });
        home.endNow(id, {.complete = true});
    });

    CHECK(Home::take(future) ==
          Response(response::Error{.code = ErrorCode::NotFound, .message = "Download not found"}));
    CHECK(home.expect<response::Task>(request::Get{.id = id}).in_history);
}

TEST_CASE("A run that does not end in time makes a pause and a remove invalid input") {
    Home home;
    home.config.download.claim_wait_ms = 50;
    home.attempts->stubborn = true;
    home.start();
    const Uuid id = home.add("http://host.test/file.bin", std::nullopt, true);
    home.untilRunning(id);

    for (const Request& request : std::vector<Request>{request::Pause{.id = id}, request::Remove{.id = id}}) {
        const response::Error error = home.refused(request);
        CHECK(error.code == ErrorCode::InvalidInput);
        CHECK(error.message == Busy{id}.message());
    }
    CHECK(home.done(request::Start{.id = id}) == "Download is busy (being started or modified): file.bin");

    home.onEngine([&] {
        home.attempts->stubborn = false;
        home.attempts->running(id)->wake.cancel();
    });
}

TEST_CASE("Start all starts the pending and the paused downloads in the order of the line") {
    Home home;
    home.config.download.max_concurrent = 1;
    // Made in the order of the line, which is not that of the folders.
    const DownloadTask first = makeTask("http://host.test/1", "b", DownloadStatus::Paused);
    const DownloadTask second = makeTask("http://host.test/2", "a");
    const DownloadTask failed = makeTask("http://host.test/3", "a", DownloadStatus::Error);
    home.queue = {first, second, failed};
    home.start();

    CHECK(home.done(request::StartAll{}) == "Started 2 download(s)");

    home.untilRunning(first.id);
    CHECK(home.onEngine([&] { return home.attempts->count(second.id); }) == 0);
    CHECK(home.task(failed.id)->status == DownloadStatus::Error);
}

TEST_CASE("Start all and pause all of one folder leave the others, and count what they did") {
    Home home;
    const DownloadTask in_a = makeTask("http://host.test/1", "a");
    const DownloadTask in_b = makeTask("http://host.test/2", "b");
    home.queue = {in_a, in_b};
    home.start();

    CHECK(home.done(request::StartAll{.folder = "other"}) == "Started 1 download(s)");
    CHECK(home.task(in_a.id)->status == DownloadStatus::Pending);
    CHECK(home.done(request::PauseAll{.folder = "a"}) == "Paused 0 download(s)");
    CHECK(home.done(request::PauseAll{.folder = "other"}) == "Paused 1 download(s)");
    CHECK(home.task(in_b.id)->status == DownloadStatus::Paused);
    CHECK(home.done(request::StartAll{}) == "Started 2 download(s)");
    CHECK(home.done(request::PauseAll{}) == "Paused 2 download(s)");
    CHECK(home.refused(request::StartAll{.folder = "nowhere"}).message == "unknown folder");
    CHECK(home.refused(request::PauseAll{.folder = "nowhere"}).message == "unknown folder");
}

TEST_CASE("Modify sets and clears the referrer and removes a header whatever its case") {
    Home home;
    home.start();
    const Uuid id = home.add();

    const auto set = home.expect<response::Task>(
            request::Modify{.id = id, .edit = {.referrer = "https://a.example/", .set_headers = {{"X-Set", "v"}}}});
    CHECK(set.task.headers == std::map<std::string, std::string>{{"Referer", "https://a.example/"}, {"X-Set", "v"}});
    CHECK_FALSE(set.in_history);

    const auto cleared = home.expect<response::Task>(
            request::Modify{.id = id, .edit = {.clear_referrer = true, .remove_headers = {"x-set"}}});
    CHECK(cleared.task.headers.empty());
}

TEST_CASE("The headers of a running download cannot be modified") {
    Home home;
    home.start();
    const Uuid id = home.add("http://host.test/file.bin", std::nullopt, true);

    const response::Error error = home.refused(request::Modify{.id = id, .edit = {.clear_referrer = true}});

    CHECK(error.code == ErrorCode::InvalidInput);
    CHECK(error.message.ends_with("pause the download first"));
}

TEST_CASE("A move changes the order within a folder") {
    Home home;
    home.start();
    const Uuid first = home.add("http://host.test/1");
    const Uuid second = home.add("http://host.test/2");
    const Uuid third = home.add("http://host.test/3");
    const std::string id = third.text();

    CHECK(home.done(request::Move{.id = third, .op = move_op::ToTop{}}) == "Moved download " + id + " to top of queue");
    CHECK(home.order("a") == std::vector<Uuid>{third, first, second});
    CHECK(home.done(request::Move{.id = third, .op = move_op::ToBottom{}}) ==
          "Moved download " + id + " to bottom of queue");
    CHECK(home.order("a") == std::vector<Uuid>{first, second, third});
    CHECK(home.done(request::Move{.id = third, .op = move_op::Before{second}}) ==
          "Moved download " + id + " before " + second.text());
    CHECK(home.order("a") == std::vector<Uuid>{first, third, second});
}

TEST_CASE("A move before a download that there is not, or that is in another folder, is refused") {
    Home home;
    home.start();
    const Uuid id = home.add("http://host.test/1");
    const Uuid elsewhere = home.add("http://host.test/2", "b");

    CHECK(home.refused(request::Move{.id = id, .op = move_op::Before{Uuid::random()}}) ==
          response::Error{.code = ErrorCode::NotFound, .message = "Target download not found"});
    CHECK(home.refused(request::Move{.id = id, .op = move_op::Before{elsewhere}}).code == ErrorCode::InvalidInput);
}

TEST_CASE("A move to a folder by its name puts the download there, and an unknown folder is refused") {
    Home home;
    home.start();
    const Uuid id = home.add();

    CHECK(home.done(request::Move{.id = id, .op = move_op::Folder{"other"}}) ==
          "Moved download " + id.text() + " to folder 'b'");
    CHECK(home.task(id)->folder_id == "b");
    CHECK(home.refused(request::Move{.id = id, .op = move_op::Folder{"nowhere"}}) ==
          response::Error{.code = ErrorCode::InvalidInput, .message = "Folder 'nowhere' not found"});
}

TEST_CASE("A priority is stored, also a negative one") {
    Home home;
    home.start();
    const Uuid id = home.add();

    CHECK(home.done(request::Priority{.id = id, .priority = -5}) == "Set priority to -5 for download " + id.text());
    CHECK(home.task(id)->priority == -5);
}

TEST_CASE("A setting that is set is in the file, can be read and applies at once") {
    Home home;
    home.config.download.max_concurrent = 1;
    home.start();
    const Uuid first = home.add("http://host.test/1", std::nullopt, true);
    const Uuid second = home.add("http://host.test/2", std::nullopt, true);
    home.untilRunning(first);

    CHECK(home.done(configSet("download.max_concurrent", "2")) ==
          "Configuration updated: download.max_concurrent = 2 (the running host may apply this only after a restart)");

    home.untilRunning(second);
    CHECK(home.ask(request::ConfigGet{.key = "download.max_concurrent"}) == Response(response::Value{.value = "2"}));
    ConfigFile file(home.directory.configFile(), pathText(home.temp.path()));
    CHECK(file.load().download.max_concurrent == 2);
}

TEST_CASE("A setting with an unknown key or a value that does not fit changes nothing") {
    Home home;
    home.config.download.max_concurrent_per_folder = 3;
    home.start();
    const std::string config = readFile(home.directory.configFile());

    // A key, a value, and a value that breaks a rule between two settings: 3 for each of 2 folders exceeds 3.
    for (const request::ConfigSet& set : {configSet("no.such.key", "1"), configSet("download.max_concurrent", "abc"),
                                          configSet("download.parallel_folder_count", "2")}) {
        CHECK(home.refused(set).code == ErrorCode::InvalidInput);
    }
    CHECK(home.refused(request::ConfigGet{.key = "no.such.key"}).code == ErrorCode::InvalidInput);
    CHECK(readFile(home.directory.configFile()) == config);
}

TEST_CASE("A reload where no scripts run is not supported") {
    Home home;
    home.start();

    CHECK(home.refused(request::ReloadScripts{}) ==
          response::Error{.code = ErrorCode::Unsupported, .message = "scripts are not enabled"});
}

TEST_CASE("A reload names the scripts that failed, and the status says that scripts run") {
    Home home;
    home.run_scripts = true;
    home.writeScript("good.js", "// no handlers");
    home.start();
    CHECK(home.expect<response::Status>(request::Status{}).status.scripts_active);
    home.writeScript("bad.js", "throw new Error('broken');");

    const response::Error failed = home.refused(request::ReloadScripts{});

    CHECK(failed.code == ErrorCode::Internal);
    CHECK(failed.message.starts_with("scripts reloaded with errors; 1 script(s) failed to load: bad.js: "));
    CHECK(failed.message.ends_with(" (scripts that loaded successfully remain active)"));
    home.writeScript("bad.js", "// mended");
    CHECK(home.done(request::ReloadScripts{}) == "Scripts reloaded");
}

TEST_CASE("A script is switched under the name that its file has, also where no scripts run") {
    Home home;
    home.writeScript("ua.js", "// no handlers");
    home.start();

    CHECK(home.done(request::SetScriptEnabled{.name = "UA.JS", .enabled = false}) == "Disabled script: ua.js");

    CHECK(home.savedSwitches() == std::map<std::string, bool>{{"ua.js", false}});
    CHECK(home.done(request::SetScriptEnabled{.name = "ua.js", .enabled = true}) == "Enabled script: ua.js");
    CHECK(home.savedSwitches() == std::map<std::string, bool>{{"ua.js", true}});
}

TEST_CASE("A name that is no script of the directory is not found") {
    const std::string name = GENERATE("missing.js", "notes.txt");
    Home home;
    home.writeScript("notes.txt", "not a script");
    home.start();

    CHECK(home.refused(request::SetScriptEnabled{.name = name, .enabled = true}) ==
          response::Error{.code = ErrorCode::NotFound, .message = "script not found: " + name});
    CHECK(home.savedSwitches().empty());
}

TEST_CASE("A script name that is empty or has a path is invalid") {
    const std::string name = GENERATE("", "../ua.js", "sub\\ua.js");
    Home home;
    home.start();

    CHECK(home.refused(request::SetScriptEnabled{.name = name, .enabled = true}) ==
          response::Error{.code = ErrorCode::InvalidInput, .message = "invalid script name: \"" + name + "\""});
}

TEST_CASE("A wait ends at once for a download that is final already") {
    Home home;
    const DownloadTask failed = makeTask("http://host.test/1", "a", DownloadStatus::Error);
    const DownloadTask paused = makeTask("http://host.test/2", "a", DownloadStatus::Paused);
    home.queue = {failed, paused};
    home.start();
    const Uuid finished = home.add("http://host.test/3", std::nullopt, true);
    home.succeed(finished);
    const auto wait = [&](Uuid id) { return home.expect<response::Waited>(request::Wait{.id = id}); };

    CHECK(wait(failed.id).outcome == WaitOutcome::Failed);
    CHECK(wait(failed.id).task->id == failed.id);
    CHECK(wait(paused.id).outcome == WaitOutcome::Paused);
    CHECK(wait(finished).outcome == WaitOutcome::Completed);
    CHECK(wait(Uuid::random()) == response::Waited{.outcome = WaitOutcome::Removed});
}

TEST_CASE("A wait for a record that is Completed in the queue ends as completed") {
    Home home;
    const DownloadTask old = makeTask("http://host.test/1", "a", DownloadStatus::Completed);
    home.queue = {old};
    home.start();

    CHECK(home.expect<response::Waited>(request::Wait{.id = old.id}).outcome == WaitOutcome::Completed);
}

TEST_CASE("A wait ends when its download completes, fails, is paused or is removed") {
    const WaitOutcome outcome =
            GENERATE(WaitOutcome::Completed, WaitOutcome::Failed, WaitOutcome::Paused, WaitOutcome::Removed);
    Home home;
    home.start();
    const Uuid id = home.add("http://host.test/file.bin", std::nullopt, true);
    home.untilRunning(id);
    std::future<Response> future = home.begin(request::Wait{.id = id});
    CHECK(home.goesOn(future));

    switch (outcome) {
        case WaitOutcome::Completed: home.end(id, {.complete = true}); break;
        case WaitOutcome::Failed: home.end(id, {.error = "boom"}); break;
        case WaitOutcome::Paused: home.done(request::Pause{.id = id}); break;
        case WaitOutcome::Removed: home.done(request::Remove{.id = id}); break;
        case WaitOutcome::Timeout: break;
    }

    const response::Waited reply = waited(future);
    CHECK(reply.outcome == outcome);
    CHECK(reply.task.has_value() == (outcome != WaitOutcome::Removed));
}

TEST_CASE("A wait for a download whose remove was given up ends as removed") {
    Home home;
    home.config.download.claim_wait_ms = 1;
    home.attempts->stubborn = true;
    home.start();
    const Uuid id = home.add("http://host.test/file.bin", std::nullopt, true);
    home.untilRunning(id);
    std::future<Response> future = home.begin(request::Wait{.id = id});
    CHECK(home.goesOn(future));
    CHECK(home.expect<response::Error>(request::Remove{.id = id}).code == ErrorCode::InvalidInput);

    home.end(id, {});

    CHECK(waited(future).outcome == WaitOutcome::Removed);
}

TEST_CASE("A wait whose time limit has passed ends with it, and one with time left goes on") {
    Home home;
    home.start();
    const Uuid id = home.add();

    CHECK(home.expect<response::Waited>(request::Wait{.id = id, .timeout_secs = 0}) ==
          response::Waited{.outcome = WaitOutcome::Timeout});

    std::future<Response> future = home.begin(request::Wait{.id = id, .timeout_secs = 3600});
    CHECK(home.goesOn(future));
    home.done(request::Remove{.id = id});
    CHECK(waited(future).outcome == WaitOutcome::Removed);
}

TEST_CASE("A time limit that no clock holds is no limit") {
    Home home;
    home.start();
    const Uuid id = home.add();
    std::future<Response> future = home.begin(request::Wait{.id = id, .timeout_secs = UINT64_MAX});
    CHECK(home.goesOn(future));

    home.done(request::Remove{.id = id});

    CHECK(waited(future).outcome == WaitOutcome::Removed);
}

TEST_CASE("A wait goes on while its download waits for a retry") {
    Home home;
    home.config.download.retry_count = 1;
    home.start();
    const Uuid id = home.add("http://host.test/file.bin", std::nullopt, true);
    home.untilRunning(id);
    std::future<Response> future = home.begin(request::Wait{.id = id});

    home.end(id, {.error = "boom"});
    home.until([&] { return home.engine->downloads().runState(id) == RunState::RetryBackoff; });
    CHECK(home.task(id)->status == DownloadStatus::Paused);
    CHECK(home.goesOn(future));

    home.done(request::Pause{.id = id});
    CHECK(waited(future).outcome == WaitOutcome::Paused);
}

TEST_CASE("A wait goes on when its download is moved to another folder") {
    Home home;
    home.start();
    const Uuid id = home.add("http://host.test/file.bin", std::nullopt, true);
    home.untilRunning(id);
    std::future<Response> future = home.begin(request::Wait{.id = id});

    home.done(request::Move{.id = id, .op = move_op::Folder{"b"}});
    CHECK(home.goesOn(future));

    home.done(request::Remove{.id = id});
    CHECK(waited(future).outcome == WaitOutcome::Removed);
}

TEST_CASE("A wait that is cancelled ends its coroutine") {
    Home home;
    home.start();
    const Uuid id = home.add();
    // As the pipe server runs an answer: the handler of the coroutine keeps the signal.
    const auto cancel = std::make_shared<asio::cancellation_signal>();
    const auto ended = std::make_shared<std::promise<bool>>();
    std::future<bool> failed = ended->get_future();
    home.onEngine([&] {
        asio::co_spawn(home.engine->executor(), home.host->answer(request::Wait{.id = id}),
                       asio::bind_cancellation_slot(cancel->slot(), [cancel, ended](const std::exception_ptr& error,
                                                                                    const Response& /*response*/) {
                           ended->set_value(error != nullptr);
                       }));
    });
    home.onEngine([] {});
    CHECK(failed.wait_for(0s) != std::future_status::ready);

    home.onEngine([&] { cancel->emit(asio::cancellation_type::terminal); });

    REQUIRE(failed.wait_for(20s) == std::future_status::ready);
    CHECK(failed.get());
}

}  // namespace
}  // namespace dwso
