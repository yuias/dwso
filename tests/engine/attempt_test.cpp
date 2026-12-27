// Downloads with their real attempt, from the test server on 127.0.0.1 into a temporary directory.

#include "engine/attempt.h"

#include <algorithm>
#include <asio/awaitable.hpp>
#include <asio/co_spawn.hpp>
#include <asio/io_context.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <latch>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/time.h"
#include "base/uuid.h"
#include "engine/downloads.h"
#include "engine/http_thread.h"
#include "engine/proxy.h"
#include "engine/requests.h"
#include "engine/store.h"
#include "engine/worker_thread.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/proxy_sources.h"
#include "model/task.h"
#include "support/temp_dir.h"
#include "support/test_server.h"

namespace dwso {
namespace {

using testing::Resource;
using testing::SeenRequest;
using testing::TempDir;
using testing::TestServer;
using namespace std::chrono_literals;

const std::string kUnrelated = "unrelated existing content";

std::string contentOf(const std::filesystem::path& path) {
    const auto content = readFile(path);
    REQUIRE(content.has_value());
    return *content;
}

void writeFileAt(const std::filesystem::path& path, std::string_view content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << content;
}

std::vector<std::string> namesIn(const std::filesystem::path& directory) {
    std::vector<std::string> names;
    std::error_code missing;
    for (const auto& entry : std::filesystem::directory_iterator(directory, missing)) {
        names.push_back(pathText(entry.path().filename()));
    }
    std::ranges::sort(names);
    return names;
}

// Version 1 of a resource has the salt 0, version 2 the salt 1.
Resource versioned(uint64_t size, std::string_view etag, uint64_t salt = 0) {
    return {.size = size, .salt = salt, .headers = {{.name = "ETag", .value = std::string(etag)}}};
}

struct Setup {
    std::vector<DownloadTask> tasks{};
    uint32_t attempts = 1;
    uint32_t total = 3;
    std::function<void(Config&)> configure{};
};

// The test thread is the engine thread. Folder `a` is the default one, with the directory `downloads`.
struct Fixture {
    explicit Fixture(const std::function<Setup(Fixture&)>& prepare = {})
        : directory(resolveConfigDir({.override_dir = temp.path()}).value()) {
        Setup setup = prepare ? prepare(*this) : Setup{};
        store = std::make_unique<Store>(directory, pathText(temp.path()));
        complete(store->load());
        Config wanted = defaultConfig(pathText(dir));
        wanted.folders["a"] = {.name = "default", .save_path = pathText(dir)};
        wanted.download.max_concurrent = setup.total;
        if (setup.configure) setup.configure(wanted);
        auto saved = complete(store->updateConfig([wanted](Config& config) -> std::expected<void, ConfigError> {
            config = wanted;
            return {};
        }));
        REQUIRE(saved);

        http = std::make_unique<HttpThread>(context.get_executor());
        requests = std::make_unique<Requests>(*http, ProxyRules(ProxySources{}), RequestTimeouts{});
        files = std::make_unique<WorkerThread>();
        attempts = std::make_unique<DownloadAttempts>(*requests, *files);
        DownloadsSettings settings{.attempts = setup.attempts, .claim_wait = 10s, .second = 1ms};
        downloads = std::make_unique<Downloads>(context.get_executor(), std::move(settings), std::move(*saved),
                                                std::move(setup.tasks), *store, *attempts);
        subscription = downloads->subscribe([this](const DownloadEvent& event) { events.push_back(event); });
    }

    // A thread that is held back would not end.
    ~Fixture() { release(); }

    // A task of folder `a` for the path of the server.
    DownloadTask task(std::string_view path, std::string name = "file.bin") {
        static int number = 0;  // tasks made later are later in the line
        return {.id = Uuid::random(),
                .url = server.url(path),
                .filename = std::move(name),
                .save_path = pathText(dir),
                .folder_id = "a",
                .created_at = Timestamp{std::chrono::seconds(1'700'000'000 + ++number)}};
    }

    // One that was interrupted: it has created `name`, which holds `part`.
    DownloadTask interrupted(std::string_view path, const std::string& name, std::string_view part) {
        DownloadTask interrupted_task = task(path, name);
        interrupted_task.status = DownloadStatus::Paused;
        interrupted_task.filename_settled = true;
        interrupted_task.resume_supported = true;
        interrupted_task.downloaded = part.size();
        writeFileAt(dir / pathFromText(name), part);
        return interrupted_task;
    }

    void until(const std::function<bool()>& condition) {
        const auto deadline = std::chrono::steady_clock::now() + 20s;
        while (!condition()) {
            REQUIRE(std::chrono::steady_clock::now() < deadline);
            if (context.stopped()) context.restart();
            context.run_one_for(50ms);
        }
    }

    template <class T>
    std::shared_ptr<std::optional<T>> spawn(asio::awaitable<T> operation) {
        auto result = std::make_shared<std::optional<T>>();
        asio::co_spawn(context, std::move(operation), [result](const std::exception_ptr& error, T value) {
            if (error) std::rethrow_exception(error);
            result->emplace(std::move(value));
        });
        return result;
    }

    template <class T>
    T complete(asio::awaitable<T> operation) {
        const auto result = spawn(std::move(operation));
        until([&] { return result->has_value(); });
        return std::move(**result);
    }

    Uuid add(std::string_view path) {
        const auto added = complete(downloads->add({.urls = {server.url(path)}, .folder_id = "a"}));
        REQUIRE(added);
        return added->added.at(0).id;
    }

    void start(Uuid id) {
        const auto started = complete(downloads->start(id));
        REQUIRE(started);
        REQUIRE(*started == StartOutcome::Started);
    }

    bool ended(Uuid id) const { return downloads->runState(id) == RunState::Idle; }

    // Starts the download and waits until it is completed; returns the record of History.
    DownloadTask succeed(Uuid id) {
        start(id);
        until([&] { return ended(id); });
        const DownloadTask* finished = downloads->historyTask(id);
        if (!finished) FAIL("the download failed: " << downloads->task(id)->error_message.value_or("no error"));
        return *finished;
    }

    // Starts the download and waits until it has failed; returns its record.
    DownloadTask fail(Uuid id) {
        start(id);
        until([&] { return ended(id); });
        REQUIRE(downloads->historyTask(id) == nullptr);
        return record(id);
    }

    DownloadTask record(Uuid id) const {
        const DownloadTask* found = downloads->task(id);
        REQUIRE(found);
        return *found;
    }

    bool logged(Uuid id, std::string_view start_of_message) const {
        const DownloadTask* found = downloads->task(id);
        return found && std::ranges::any_of(found->logs, [&](const LogEntry& entry) {
                   return entry.message.starts_with(start_of_message);
               });
    }

    std::vector<SeenRequest> gets() const {
        std::vector<SeenRequest> gets = server.requests();
        std::erase_if(gets, [](const SeenRequest& request) { return request.method != "GET"; });
        return gets;
    }

    // Holds back every file operation that is asked for from now on, until release().
    void holdFiles() {
        gate = std::make_shared<std::latch>(1);
        files->post([held = gate] { held->wait(); });
    }

    void release() {
        if (gate) std::exchange(gate, nullptr)->count_down();
    }

    TempDir temp;
    std::filesystem::path dir = temp.file(u8"downloads");
    ConfigDir directory;
    TestServer server;
    std::shared_ptr<std::latch> gate;
    std::vector<DownloadEvent> events;

    asio::io_context context;
    std::unique_ptr<Store> store;
    std::unique_ptr<HttpThread> http;
    std::unique_ptr<Requests> requests;
    std::unique_ptr<WorkerThread> files;
    std::unique_ptr<DownloadAttempts> attempts;
    std::unique_ptr<Downloads> downloads;
    Subscription subscription;
};

std::string part(uint64_t size, uint64_t salt = 0) { return TestServer::content(0, size, salt); }

TEST_CASE("A download is saved, logged and moved to History") {
    Fixture fixture;
    fixture.server.serve("/file.bin", versioned(1000, "\"v1\""));
    const Uuid id = fixture.add("/file.bin");

    const DownloadTask done = fixture.succeed(id);

    CHECK(contentOf(fixture.dir / "file.bin") == part(1000));
    CHECK(done.status == DownloadStatus::Completed);
    CHECK(done.completed_at.has_value());
    CHECK(done.downloaded == 1000);
    CHECK(done.size == 1000);
    CHECK(done.etag == "\"v1\"");
    CHECK(done.last_status_code == 200);
    CHECK(done.resume_supported);
    CHECK(done.filename_settled);
    CHECK(fixture.downloads->task(id) == nullptr);

    const auto queue = readFile(fixture.temp.path() / "queue.json");
    REQUIRE(queue);
    CHECK_FALSE(queue->contains(id.text()));
    const std::vector<std::string> logs = namesIn(fixture.temp.file(u8"logs"));
    REQUIRE(logs.size() == 1);
    CHECK(contentOf(fixture.temp.file(u8"logs") / pathFromText(logs.front())).contains(id.text()));

    const auto progress = std::ranges::find(fixture.events.rbegin(), fixture.events.rend(),
                                            DownloadEvent::Kind::Progress, &DownloadEvent::kind);
    REQUIRE(progress != fixture.events.rend());
    CHECK(progress->downloaded == 1000);
}

TEST_CASE("The Referer of the task wins over that of the folder, and that over the one of the application") {
    const int variant = GENERATE(0, 1, 2);
    Fixture fixture([&](Fixture&) {
        return Setup{.configure = [&](Config& config) {
            config.download.referrer = {.policy = ReferrerPolicy::Custom, .custom = "https://app.example/"};
            if (variant > 0) {
                config.folders["a"].referrer = {.policy = ReferrerPolicy::Custom, .custom = "https://folder.example/"};
            }
        }};
    });
    fixture.server.serve("/r.bin", versioned(32, "\"v1\""));
    AddRequest request{.urls = {fixture.server.url("/r.bin")}, .folder_id = "a"};
    if (variant == 2) request.headers = {{.name = "referer", .value = "https://task.example/"}};
    const auto added = fixture.complete(fixture.downloads->add(request));
    REQUIRE(added);

    fixture.succeed(added->added.at(0).id);

    const std::string expected = variant == 0   ? "https://app.example/"
                                 : variant == 1 ? "https://folder.example/"
                                                : "https://task.example/";
    const std::vector<SeenRequest> seen = fixture.server.requests();
    REQUIRE(seen.size() == 2);
    CHECK(seen[0].header("Referer") == expected);
    CHECK(seen[1].header("Referer") == expected);
}

TEST_CASE("The target of a redirect names the file, unless the user has chosen a name") {
    const bool chosen = GENERATE(false, true);
    Fixture fixture;
    fixture.server.serve("/download", {.location = "/files/real-name.bin?token=abc"});
    fixture.server.serve("/files/real-name.bin", versioned(48, "\"v1\""));
    const Uuid id = fixture.add("/download");
    if (chosen) REQUIRE(fixture.downloads->setUserFilename(id, "mine.bin"));

    fixture.succeed(id);

    CHECK(namesIn(fixture.dir) == std::vector<std::string>{chosen ? "mine.bin" : "real-name.bin"});
    // Both requests go to the URL of the task.
    const std::vector<SeenRequest> seen = fixture.server.requests();
    REQUIRE(seen.size() == 4);
    CHECK(seen[0].target == "/download");
    CHECK(seen[2].method == "GET");
    CHECK(seen[2].target == "/download");
}

TEST_CASE("A name that the user has chosen wins over the name of the server, and takes a suffix when it is taken") {
    Fixture fixture;
    Resource resource = versioned(100, "\"v1\"");
    resource.headers.push_back({.name = "Content-Disposition", .value = "attachment; filename=\"server.bin\""});
    fixture.server.serve("/download", resource);
    writeFileAt(fixture.dir / "mine.bin", "older file");
    const Uuid id = fixture.add("/download");
    REQUIRE(fixture.downloads->setUserFilename(id, "mine.bin"));

    const DownloadTask done = fixture.succeed(id);

    CHECK(contentOf(fixture.dir / "mine.bin") == "older file");
    CHECK(done.filename.starts_with("mine["));
    CHECK(done.filename.ends_with("].bin"));
    CHECK(contentOf(fixture.dir / pathFromText(done.filename)) == part(100));
    CHECK(namesIn(fixture.dir).size() == 2);
}

TEST_CASE("No name of a server or of a record leads out of the directory") {
    const int variant = GENERATE(0, 1, 2, 3, 4);
    Fixture fixture([&](Fixture& setup) {
        DownloadTask task = setup.task("/download", R"(..\escaped.bin)");
        // A queue.json that was edited by hand can say anything, also that the task has created the file.
        task.filename_settled = variant == 4;
        if (variant == 4) task.status = DownloadStatus::Paused;
        return Setup{.tasks = variant >= 3 ? std::vector{task} : std::vector<DownloadTask>{}};
    });
    Resource resource = versioned(10, "\"v1\"");
    const std::vector<std::string> names{R"(..\escaped.bin)", "../escaped.bin", "NUL"};
    if (variant < 3) {
        resource.headers.push_back({.name = "Content-Disposition",
                                    .value = "attachment; filename=" + names[static_cast<size_t>(variant)]});
    }
    fixture.server.serve("/download", resource);
    writeFileAt(fixture.temp.file(u8"escaped.bin"), kUnrelated);
    const Uuid id = variant >= 3 ? fixture.downloads->tasks().at(0).id : fixture.add("/download");

    const DownloadTask done = fixture.succeed(id);

    const std::vector<std::string> expected{".._escaped.bin", ".._escaped.bin", "_NUL", ".._escaped.bin",
                                            ".._escaped.bin"};
    CHECK(done.filename == expected[static_cast<size_t>(variant)]);
    CHECK(namesIn(fixture.dir) == std::vector<std::string>{done.filename});
    CHECK(contentOf(fixture.temp.file(u8"escaped.bin")) == kUnrelated);
}

TEST_CASE("A 401 without scripts fails the download, which leaves no file") {
    Fixture fixture;
    fixture.server.serve("/file.bin", {.size = 10,
                                       .headers = {{.name = "WWW-Authenticate", .value = "Basic realm=\"files\""}},
                                       .head_status = 401});
    const Uuid id = fixture.add("/file.bin");

    const DownloadTask failed = fixture.fail(id);

    CHECK(failed.status == DownloadStatus::Error);
    CHECK(failed.error_message == "Authentication required (HTTP 401) but scripting is disabled");
    CHECK(failed.last_status_code == 401);
    CHECK_FALSE(failed.filename_settled);
    CHECK(fixture.gets().empty());
    CHECK(namesIn(fixture.dir).empty());
}

TEST_CASE("A date directory below a directory that does not exist is made before the file") {
    Timestamp created{};
    Fixture fixture([&](Fixture& setup) {
        const std::filesystem::path base = setup.temp.file(u8"not-yet") / "base";
        DownloadTask task = setup.task("/dated.bin", "dated.bin");
        task.save_path = pathText(base);
        created = task.created_at;
        return Setup{.tasks = {task}, .configure = [base](Config& config) {
                         config.folders["a"].save_path = pathText(base);
                         config.folders["a"].auto_date_directory = true;
                     }};
    });
    fixture.server.serve("/dated.bin", versioned(80, "\"v1\""));

    fixture.succeed(fixture.downloads->tasks().at(0).id);

    const std::chrono::year_month_day day = localDate(created);
    const std::string name = std::format("{:04}{:02}{:02}", static_cast<int>(day.year()),
                                         static_cast<unsigned>(day.month()), static_cast<unsigned>(day.day()));
    CHECK(contentOf(fixture.temp.file(u8"not-yet") / "base" / name / "dated.bin") == part(80));
}

// What a task remembers from the attempt that left the partial file, and what the server holds now.
struct Version {
    std::optional<std::string> etag{};
    std::optional<std::string> last_modified{};
    std::optional<uint64_t> size{};
};

struct Resumed {
    std::string file;
    std::optional<std::string> range;
    std::optional<std::string> if_range;
};

Resumed resume(const Version& stored, const Version& current) {
    Fixture fixture([&](Fixture& setup) {
        DownloadTask task = setup.interrupted("/part.bin", "part.bin", "AAAA");
        task.etag = stored.etag;
        task.last_modified = stored.last_modified;
        task.size = stored.size;
        return Setup{.tasks = {task}};
    });
    Resource resource{.size = current.size.value_or(10)};
    if (current.etag) resource.headers.push_back({.name = "ETag", .value = *current.etag});
    if (current.last_modified) {
        resource.headers.push_back({.name = "Last-Modified", .value = *current.last_modified});
    }
    fixture.server.serve("/part.bin", resource);

    fixture.succeed(fixture.downloads->tasks().at(0).id);

    const SeenRequest get = fixture.gets().at(0);
    return {.file = contentOf(fixture.dir / "part.bin"),
            .range = get.header("Range"),
            .if_range = get.header("If-Range")};
}

const std::string kOldDate = "Mon, 01 Jan 2024 00:00:00 GMT";
const std::string kNewDate = "Tue, 02 Jan 2024 00:00:00 GMT";

TEST_CASE("Without an etag, the size and Last-Modified tell whether a part is continued") {
    const Version stored{.last_modified = kOldDate, .size = 10};

    const Resumed same = resume(stored, {.last_modified = kOldDate, .size = 10});
    CHECK(same.range == "bytes=4-");
    CHECK(same.file == "AAAA" + TestServer::content(4, 10));

    const Resumed longer = resume(stored, {.last_modified = kOldDate, .size = 12});
    CHECK_FALSE(longer.range);
    CHECK(longer.file == part(12));

    const Resumed newer = resume(stored, {.last_modified = kNewDate, .size = 10});
    CHECK_FALSE(newer.range);
    CHECK(newer.file == part(10));
}

TEST_CASE("If-Range has the strong etag, else Last-Modified") {
    const Resumed weak =
            resume({.etag = "W/\"v1\"", .last_modified = kOldDate}, {.etag = "W/\"v1\"", .last_modified = kOldDate});
    CHECK(weak.range == "bytes=4-");
    CHECK(weak.if_range == kOldDate);
    CHECK(weak.file == "AAAA" + TestServer::content(4, 10));

    const Resumed strong =
            resume({.etag = "\"v1\"", .last_modified = kOldDate}, {.etag = "\"v1\"", .last_modified = kOldDate});
    CHECK(strong.if_range == "\"v1\"");

    const Resumed nothing = resume({.etag = "W/\"v1\""}, {.etag = "W/\"v1\""});
    CHECK(nothing.range == "bytes=4-");
    CHECK_FALSE(nothing.if_range);
}

TEST_CASE("A transfer that is cut off keeps the bytes, and the record says how many") {
    Fixture fixture;
    Resource resource = versioned(3 << 20, "\"v1\"");
    resource.cut_at = 3 << 19;
    fixture.server.serve("/cut.bin", resource);
    const Uuid id = fixture.add("/cut.bin");

    const DownloadTask failed = fixture.fail(id);

    CHECK(failed.status == DownloadStatus::Error);
    CHECK(failed.error_message.value_or("").starts_with("Incomplete download"));
    CHECK(failed.downloaded == 3 << 19);
    CHECK(failed.size == 3 << 20);
    CHECK(failed.etag == "\"v1\"");
    CHECK(failed.filename_settled);
    CHECK(contentOf(fixture.dir / "cut.bin") == part(3 << 19));
}

TEST_CASE("An interrupted file of 5 MiB is continued to the right content") {
    Fixture fixture([](Fixture&) { return Setup{.attempts = 2}; });
    Resource resource = versioned(5 << 20, "\"v1\"");
    resource.cut_at = 3 << 20;  // The rest is shorter than this.
    fixture.server.serve("/big.bin", resource);
    const Uuid id = fixture.add("/big.bin");

    const DownloadTask done = fixture.succeed(id);

    CHECK(done.downloaded == 5 << 20);
    CHECK(done.size == 5 << 20);
    CHECK(contentOf(fixture.dir / "big.bin") == part(5 << 20));
    const std::vector<SeenRequest> gets = fixture.gets();
    REQUIRE(gets.size() == 2);
    CHECK(gets[1].header("Range") == std::format("bytes={}-", 3 << 20));
    CHECK(gets[1].header("If-Range") == "\"v1\"");
    CHECK(namesIn(fixture.dir) == std::vector<std::string>{"big.bin"});
}

TEST_CASE("The file gets the time of Last-Modified") {
    Fixture fixture;
    Resource resource = versioned(50, "\"v1\"");
    resource.headers.push_back({.name = "Last-Modified", .value = "Wed, 21 Oct 2015 07:28:00 GMT"});
    fixture.server.serve("/stamped.bin", resource);

    fixture.succeed(fixture.add("/stamped.bin"));

    const auto modified = std::chrono::clock_cast<std::chrono::system_clock>(
            std::filesystem::last_write_time(fixture.dir / "stamped.bin"));
    CHECK(std::chrono::floor<std::chrono::seconds>(modified.time_since_epoch()) == 1'445'412'480s);
}

TEST_CASE("The size of a download without a length is that of its bytes") {
    Fixture fixture;
    Resource resource = versioned(3000, "\"v1\"");
    resource.send_length = false;
    resource.chunk = 1000;
    fixture.server.serve("/unknown.bin", resource);

    const DownloadTask done = fixture.succeed(fixture.add("/unknown.bin"));

    CHECK(done.downloaded == 3000);
    CHECK(done.size == 3000);
    CHECK(contentOf(fixture.dir / "unknown.bin") == part(3000));
}

TEST_CASE("An attempt that receives no byte leaves no file and nothing about one") {
    Fixture fixture;
    Resource resource = versioned(100, "\"v1\"");
    resource.get_statuses = {500};
    fixture.server.serve("/file.bin", resource);
    const Uuid id = fixture.add("/file.bin");

    const DownloadTask failed = fixture.fail(id);

    CHECK(failed.error_message == "HTTP 500 - Internal Server Error");
    CHECK(namesIn(fixture.dir).empty());
    CHECK_FALSE(failed.filename_settled);
    CHECK(failed.downloaded == 0);
    CHECK_FALSE(failed.size);
    CHECK_FALSE(failed.etag);
    CHECK_FALSE(failed.last_modified);
}

// With the same name from Content-Disposition at every HEAD, and with the name from the URL.
TEST_CASE("A retry leaves the file that had the name before the download") {
    const bool disposition = GENERATE(false, true);
    Fixture fixture([](Fixture&) { return Setup{.attempts = 2}; });
    Resource resource = versioned(100, "\"v1\"");
    resource.get_statuses = {500};
    if (disposition) {
        resource.headers.push_back({.name = "Content-Disposition", .value = "attachment; filename=\"file.bin\""});
    }
    fixture.server.serve(disposition ? "/download" : "/file.bin", resource);
    writeFileAt(fixture.dir / "file.bin", kUnrelated);
    const Uuid id = fixture.add(disposition ? "/download" : "/file.bin");

    const DownloadTask done = fixture.succeed(id);

    CHECK(contentOf(fixture.dir / "file.bin") == kUnrelated);
    CHECK(namesIn(fixture.dir).size() == 2);
    CHECK(contentOf(fixture.dir / pathFromText(done.filename)) == part(100));
    CHECK(fixture.gets().size() == 2);
}

TEST_CASE("A task that has not created a file adopts none, also after failed attempts") {
    Fixture fixture([](Fixture& setup) {
        DownloadTask task = setup.task("/file.bin");
        task.retry_count = 2;
        return Setup{.tasks = {task}};
    });
    fixture.server.serve("/file.bin", versioned(100, "\"v1\""));
    writeFileAt(fixture.dir / "file.bin", kUnrelated);

    const DownloadTask done = fixture.succeed(fixture.downloads->tasks().at(0).id);

    CHECK(contentOf(fixture.dir / "file.bin") == kUnrelated);
    CHECK_FALSE(fixture.gets().at(0).header("Range"));
    CHECK(contentOf(fixture.dir / pathFromText(done.filename)) == part(100));
}

TEST_CASE("A changed resource is written from the start into the same file") {
    Fixture fixture([](Fixture& setup) {
        DownloadTask task = setup.interrupted("/changed.bin", "changed.bin", "stale-old-bytes");
        task.etag = "\"v1\"";
        task.size = 15;
        return Setup{.tasks = {task}};
    });
    fixture.server.serve("/changed.bin", versioned(26, "\"v2\"", 1));

    fixture.succeed(fixture.downloads->tasks().at(0).id);

    CHECK(contentOf(fixture.dir / "changed.bin") == part(26, 1));
    CHECK(namesIn(fixture.dir) == std::vector<std::string>{"changed.bin"});
    CHECK_FALSE(fixture.gets().at(0).header("Range"));
}

TEST_CASE("A part of a resource that changed is not continued after a GET that failed") {
    Fixture fixture([](Fixture& setup) {
        DownloadTask task = setup.interrupted("/file.bin", "file.bin", part(400));
        task.etag = "\"v1\"";
        task.size = 1000;
        return Setup{.tasks = {task}};
    });
    Resource resource = versioned(1000, "\"v2\"", 1);
    resource.get_statuses = {503};
    fixture.server.serve("/file.bin", resource);
    const Uuid id = fixture.downloads->tasks().at(0).id;

    const DownloadTask failed = fixture.fail(id);

    // What is stored still describes the bytes of the file.
    CHECK(failed.etag == "\"v1\"");
    CHECK(failed.size == 1000);
    CHECK(failed.downloaded == 400);
    CHECK(contentOf(fixture.dir / "file.bin") == part(400));

    const DownloadTask done = fixture.succeed(id);

    CHECK(done.etag == "\"v2\"");
    CHECK(contentOf(fixture.dir / "file.bin") == part(1000, 1));
}

TEST_CASE("A HEAD that is refused gives no size, and the part is continued") {
    Fixture fixture([](Fixture& setup) {
        DownloadTask task = setup.interrupted("/file.bin", "file.bin", part(400));
        task.etag = "\"v1\"";
        task.size = 1000;
        return Setup{.tasks = {task}};
    });
    Resource resource = versioned(1000, "\"v1\"");
    resource.head_status = 405;
    fixture.server.serve("/file.bin", resource);

    const DownloadTask done = fixture.succeed(fixture.downloads->tasks().at(0).id);

    CHECK(done.size == 1000);
    CHECK(done.last_status_code == 405);
    CHECK(contentOf(fixture.dir / "file.bin") == part(1000));
    CHECK(fixture.gets().at(0).header("Range") == "bytes=400-");
    CHECK(fixture.gets().at(0).header("If-Range") == "\"v1\"");
}

TEST_CASE("A HEAD without an etag and a length still continues the part") {
    Fixture fixture([](Fixture& setup) {
        DownloadTask task = setup.interrupted("/file.bin", "file.bin", part(400));
        task.etag = "\"v1\"";
        task.size = 1000;
        return Setup{.tasks = {task}};
    });
    Resource head{.size = 1000};
    head.send_length = false;
    fixture.server.serve("/file.bin", head);
    const Uuid id = fixture.downloads->tasks().at(0).id;
    // The size of the file is asked for between the HEAD and the GET.
    fixture.holdFiles();
    fixture.start(id);
    fixture.until([&] { return fixture.logged(id, "Server info: size=unknown"); });
    fixture.server.serve("/file.bin", versioned(1000, "\"v1\""));
    fixture.release();
    fixture.until([&] { return fixture.ended(id); });

    CHECK(fixture.downloads->historyTask(id) != nullptr);
    CHECK(fixture.gets().at(0).header("Range") == "bytes=400-");
    CHECK(contentOf(fixture.dir / "file.bin") == part(1000));
}

TEST_CASE("A task whose file was deleted and a second task of the same name get two files") {
    Fixture fixture([](Fixture& setup) {
        DownloadTask deleted = setup.task("/one/file.bin");
        deleted.status = DownloadStatus::Paused;
        deleted.filename_settled = true;
        deleted.etag = "\"v1\"";
        deleted.size = 100;
        return Setup{.tasks = {deleted, setup.task("/two/file.bin")}};
    });
    fixture.server.serve("/one/file.bin", versioned(100, "\"v1\""));
    fixture.server.serve("/two/file.bin", versioned(100, "\"v2\"", 1));
    const Uuid first = fixture.downloads->tasks().at(0).id;
    const Uuid second = fixture.downloads->tasks().at(1).id;

    // The name of the first is not free, although its file is missing.
    const DownloadTask other = fixture.succeed(second);
    CHECK(other.filename.starts_with("file["));
    CHECK(namesIn(fixture.dir) == std::vector<std::string>{other.filename});

    const DownloadTask own = fixture.succeed(first);
    CHECK(own.filename == "file.bin");
    CHECK(contentOf(fixture.dir / "file.bin") == part(100));
    CHECK(contentOf(fixture.dir / pathFromText(other.filename)) == part(100, 1));
}

TEST_CASE("Two tasks of one name that start together get two files") {
    Fixture fixture;
    fixture.server.serve("/one/file.bin", versioned(1000, "\"v1\""));
    fixture.server.serve("/two/file.bin", versioned(2000, "\"v2\"", 1));
    const Uuid first = fixture.add("/one/file.bin");
    const Uuid second = fixture.add("/two/file.bin");

    // Neither has a name when the other asks for one.
    fixture.holdFiles();
    fixture.start(first);
    fixture.start(second);
    fixture.until([&] { return fixture.logged(first, "Server info") && fixture.logged(second, "Server info"); });
    fixture.release();
    fixture.until([&] { return fixture.ended(first) && fixture.ended(second); });

    const DownloadTask* one = fixture.downloads->historyTask(first);
    const DownloadTask* two = fixture.downloads->historyTask(second);
    REQUIRE(one);
    REQUIRE(two);
    CHECK(one->filename != two->filename);
    CHECK(contentOf(fixture.dir / pathFromText(one->filename)) == part(1000));
    CHECK(contentOf(fixture.dir / pathFromText(two->filename)) == part(2000, 1));
    CHECK(namesIn(fixture.dir).size() == 2);
}

TEST_CASE("A record that comes back while a name is being taken keeps the name") {
    Fixture fixture;
    fixture.server.serve("/file.bin", versioned(100, "\"v1\""));
    const Uuid id = fixture.add("/file.bin");
    DownloadTask back = fixture.task("/other/file.bin");
    back.status = DownloadStatus::Paused;
    back.filename_settled = true;
    back.etag = "\"v1\"";

    fixture.holdFiles();
    fixture.start(id);
    fixture.until([&] { return fixture.logged(id, "Server info"); });
    // Its file is missing, so the name looks free to the one that is taking it.
    fixture.complete(fixture.downloads->addTask(back));
    REQUIRE(fixture.record(back.id).filename_settled);
    fixture.release();
    fixture.until([&] { return fixture.ended(id); });

    const DownloadTask* done = fixture.downloads->historyTask(id);
    REQUIRE(done);
    CHECK(done->filename.starts_with("file["));
    CHECK(fixture.record(back.id).filename == "file.bin");
    CHECK(namesIn(fixture.dir) == std::vector<std::string>{done->filename});
}

TEST_CASE("Of two records with one file, the one that starts takes another name") {
    std::vector<Uuid> ids;
    Fixture fixture([&](Fixture& setup) {
        DownloadTask one = setup.interrupted("/one/file.bin", "file.bin", part(40));
        DownloadTask two = setup.task("/two/file.bin");
        two.status = DownloadStatus::Paused;
        two.filename = "FILE.bin";  // the same file for NTFS
        two.filename_settled = true;
        one.etag = two.etag = "\"v1\"";
        ids = {one.id, two.id};
        return Setup{.tasks = {one, two}};
    });
    fixture.server.serve("/one/file.bin", versioned(100, "\"v1\""));
    fixture.server.serve("/two/file.bin", versioned(100, "\"v1\""));

    const DownloadTask one = fixture.succeed(ids[0]);

    CHECK(one.filename.starts_with("file["));
    CHECK(contentOf(fixture.dir / "file.bin") == part(40));
    CHECK(contentOf(fixture.dir / pathFromText(one.filename)) == part(100));

    // The other has the file to itself now.
    fixture.succeed(ids[1]);
    CHECK(fixture.gets().at(1).header("Range") == "bytes=40-");
    CHECK(contentOf(fixture.dir / "file.bin") == part(100));
}

TEST_CASE("A download that has only waited for a slot leaves the file of its name") {
    Fixture fixture([](Fixture&) { return Setup{.total = 1}; });
    Resource stalled = versioned(100, "\"v1\"");
    stalled.stall_at = 0;
    fixture.server.serve("/blocker.bin", stalled);
    fixture.server.serve("/file.bin", versioned(100, "\"v1\""));
    writeFileAt(fixture.dir / "file.bin", kUnrelated);
    const Uuid blocker = fixture.add("/blocker.bin");
    const Uuid id = fixture.add("/file.bin");

    fixture.start(blocker);
    fixture.start(id);
    REQUIRE(fixture.complete(fixture.downloads->pause(id)));
    REQUIRE(fixture.complete(fixture.downloads->pause(blocker)));
    REQUIRE(fixture.record(id).status == DownloadStatus::Paused);
    const DownloadTask done = fixture.succeed(id);

    CHECK(contentOf(fixture.dir / "file.bin") == kUnrelated);
    CHECK(contentOf(fixture.dir / pathFromText(done.filename)) == part(100));
    CHECK(namesIn(fixture.dir).size() == 2);
}

TEST_CASE("A pause before the first byte leaves no file, and the file of the name is unchanged") {
    Fixture fixture;
    Resource stalled = versioned(100, "\"v1\"");
    stalled.stall_at = 0;
    fixture.server.serve("/file.bin", stalled);
    writeFileAt(fixture.dir / "file.bin", kUnrelated);
    const Uuid id = fixture.add("/file.bin");

    fixture.start(id);
    fixture.until([&] { return fixture.record(id).size == 100; });
    REQUIRE(fixture.complete(fixture.downloads->pause(id)));

    const DownloadTask paused = fixture.record(id);
    CHECK(paused.status == DownloadStatus::Paused);
    CHECK_FALSE(paused.filename_settled);
    CHECK_FALSE(paused.size);
    CHECK_FALSE(paused.etag);
    CHECK(namesIn(fixture.dir) == std::vector<std::string>{"file.bin"});

    fixture.server.serve("/file.bin", versioned(100, "\"v1\""));
    const DownloadTask done = fixture.succeed(id);
    CHECK(contentOf(fixture.dir / "file.bin") == kUnrelated);
    CHECK(contentOf(fixture.dir / pathFromText(done.filename)) == part(100));
}

TEST_CASE("A pause in the middle keeps the part, which the next start continues") {
    Fixture fixture;
    Resource stalled = versioned(1000, "\"v1\"");
    stalled.stall_at = 400;
    fixture.server.serve("/file.bin", stalled);
    const Uuid id = fixture.add("/file.bin");

    fixture.start(id);
    fixture.until([&] { return fileSize(fixture.dir / "file.bin") == 400; });
    REQUIRE(fixture.complete(fixture.downloads->pause(id)));
    CHECK(fixture.record(id).downloaded == 400);
    CHECK(fixture.record(id).filename_settled);

    fixture.server.serve("/file.bin", versioned(1000, "\"v1\""));
    fixture.succeed(id);
    CHECK(fixture.gets().at(1).header("Range") == "bytes=400-");
    CHECK(contentOf(fixture.dir / "file.bin") == part(1000));
}

// The file cannot be opened for writing while an attempt still has it open, so an attempt that began before the one
// before it had closed the file would fail.
TEST_CASE("A download that is paused and started again and again has one writer at a time") {
    Fixture fixture;
    Resource slow = versioned(300'000, "\"v1\"");
    slow.chunk = 4096;
    slow.delay = 10ms;
    fixture.server.serve("/file.bin", slow);
    const Uuid id = fixture.add("/file.bin");
    const std::filesystem::path file = fixture.dir / "file.bin";

    for (int round = 0; round < 21; ++round) {
        INFO("round " << round);
        const uint64_t before = fileSize(file).value_or(0);
        const size_t asked = fixture.gets().size();
        fixture.start(id);
        // A pause at different moments of the attempt: at once, when the GET has been sent, and when it has written.
        if (round % 3 == 1) fixture.until([&] { return fixture.gets().size() > asked; });
        if (round % 3 == 2) fixture.until([&] { return fileSize(file).value_or(0) > before; });
        REQUIRE(fixture.complete(fixture.downloads->pause(id)));

        const DownloadTask paused = fixture.record(id);
        CHECK(paused.status == DownloadStatus::Paused);
        CHECK_FALSE(paused.error_message);
        // The file is free as soon as the pause returns.
        if (const std::optional<uint64_t> size = fileSize(file)) CHECK(OutputFile::open(file, *size));
    }
    CHECK_FALSE(fixture.logged(id, "Download failed"));
    // Several attempts have written, each from where the one before ended.
    CHECK(std::ranges::count_if(fixture.gets(),
                                [](const SeenRequest& request) { return request.header("Range").has_value(); }) >= 7);

    slow.delay = 0ms;
    fixture.server.serve("/file.bin", slow);
    fixture.succeed(id);

    CHECK(contentOf(file) == part(300'000));
}

TEST_CASE("A stop that comes while the name is being created leaves neither file nor record of one") {
    const bool remove = GENERATE(false, true);
    Fixture fixture;
    fixture.server.serve("/file.bin", versioned(100, "\"v1\""));
    const Uuid id = fixture.add("/file.bin");
    fixture.holdFiles();
    fixture.start(id);
    fixture.until([&] { return fixture.logged(id, "Server info"); });

    std::optional<DownloadTask> left;
    if (remove) {
        const auto removed = fixture.spawn(fixture.downloads->remove({id}));
        fixture.release();
        fixture.until([&] { return removed->has_value(); });
        REQUIRE((*removed)->at(0));
        left = *(*removed)->at(0);
    } else {
        const auto paused = fixture.spawn(fixture.downloads->pauseRunning({id}));
        fixture.release();
        fixture.until([&] { return paused->has_value(); });
        left = fixture.record(id);
    }

    REQUIRE(left);
    CHECK_FALSE(left->filename_settled);
    CHECK(namesIn(fixture.dir).empty());
    CHECK(fixture.gets().empty());
}

TEST_CASE("A 401 and then an edit of the headers leave the file of the name unchanged") {
    Fixture fixture;
    fixture.server.serve("/file.bin", {.size = 100, .head_status = 401});
    writeFileAt(fixture.dir / "file.bin", kUnrelated);
    const Uuid id = fixture.add("/file.bin");
    fixture.fail(id);

    REQUIRE(fixture.downloads->editHeaders(id, {.set_headers = {{.name = "Authorization", .value = "Basic eA=="}}}));
    fixture.server.serve("/file.bin", versioned(100, "\"v1\""));
    const DownloadTask done = fixture.succeed(id);

    CHECK(contentOf(fixture.dir / "file.bin") == kUnrelated);
    CHECK(contentOf(fixture.dir / pathFromText(done.filename)) == part(100));
}

TEST_CASE("A changed path leaves the file of the name in the new directory unchanged") {
    Fixture fixture;
    Resource cut = versioned(1000, "\"v1\"");
    cut.cut_at = 400;
    fixture.server.serve("/file.bin", cut);
    const std::filesystem::path other = fixture.temp.file(u8"other");
    writeFileAt(other / "file.bin", kUnrelated);
    const Uuid id = fixture.add("/file.bin");
    fixture.fail(id);
    REQUIRE(contentOf(fixture.dir / "file.bin") == part(400));

    REQUIRE(fixture.downloads->setSavePath(id, pathText(other)));
    fixture.server.serve("/file.bin", versioned(1000, "\"v1\""));
    const DownloadTask done = fixture.succeed(id);

    CHECK(contentOf(other / "file.bin") == kUnrelated);
    CHECK(contentOf(other / pathFromText(done.filename)) == part(1000));
    CHECK_FALSE(fixture.gets().at(1).header("Range"));
    CHECK(contentOf(fixture.dir / "file.bin") == part(400));
}

TEST_CASE("A name that the user has chosen is taken again after a change of the path") {
    Fixture fixture([](Fixture& setup) {
        DownloadTask task = setup.task("/download", "mine[123].bin");
        task.user_filename = "mine.bin";
        return Setup{.tasks = {task}};
    });
    fixture.server.serve("/download", versioned(100, "\"v1\""));
    const Uuid id = fixture.downloads->tasks().at(0).id;
    const std::filesystem::path other = fixture.temp.file(u8"other");
    REQUIRE(fixture.downloads->setSavePath(id, pathText(other)));

    fixture.succeed(id);

    CHECK(namesIn(other) == std::vector<std::string>{"mine.bin"});
    CHECK(namesIn(fixture.dir).empty());
}

TEST_CASE("A directory with a path of more than 300 characters is downloaded into and continued in") {
    // TempDir removes what is below it with a call that does not take such a path.
    struct Removed {
        std::filesystem::path top;
        ~Removed() {
            std::error_code ignored;
            std::filesystem::remove_all(LR"(\\?\)" + top.native(), ignored);
        }
    };
    std::filesystem::path deep;
    Fixture fixture([&](Fixture& setup) {
        deep = setup.temp.file(u8"長い") / std::string(120, 'a') / std::string(120, 'b') / std::string(80, 'c');
        return Setup{.attempts = 2, .configure = [&](Config& config) {
                         config.folders["a"].save_path = pathText(deep);
                         config.download.default_directory = pathText(deep);
                     }};
    });
    const Removed removed{fixture.temp.file(u8"長い")};
    REQUIRE(deep.native().size() > 300);
    Resource resource = versioned(1000, "\"v1\"");
    resource.cut_at = 600;
    fixture.server.serve("/file.bin", resource);

    fixture.succeed(fixture.add("/file.bin"));

    CHECK(contentOf(deep / "file.bin") == part(1000));
    CHECK(fixture.gets().at(1).header("Range") == "bytes=600-");
}

TEST_CASE("A save path with a NUL character is an error, and no file is touched") {
    Fixture fixture([](Fixture& setup) {
        DownloadTask task = setup.task("/file.bin");
        task.save_path = pathText(setup.temp.file(u8"victim")) + std::string(1, '\0') + "x";
        task.filename_settled = true;
        task.status = DownloadStatus::Paused;
        return Setup{.tasks = {task}};
    });
    fixture.server.serve("/file.bin", versioned(100, "\"v1\""));
    writeFileAt(fixture.temp.file(u8"victim"), kUnrelated);

    const DownloadTask failed = fixture.fail(fixture.downloads->tasks().at(0).id);

    CHECK(failed.error_message == "the path of the directory has a NUL character");
    CHECK(contentOf(fixture.temp.file(u8"victim")) == kUnrelated);
    CHECK(fixture.server.requests().empty());
}

}  // namespace
}  // namespace dwso
