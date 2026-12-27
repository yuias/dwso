// What an attempt asks of scripts, and what it makes of the answers: the login, the answer of the server and the
// complete file.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "base/time.h"
#include "base/uuid.h"
#include "engine/attempt_fixture.h"
#include "model/completion_log.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/queue_file.h"
#include "model/task.h"
#include "script/events.h"

namespace dwso {
namespace {

using testing::FakeHooks;
using testing::Resource;
using testing::SeenRequest;
using testing::transfers::contentOf;
using testing::transfers::Fixture;
using testing::transfers::namesIn;
using testing::transfers::part;
using testing::transfers::Setup;
using testing::transfers::versioned;
using testing::transfers::writeFileAt;

const std::string kOwnLogin = "Basic b2xkOm9sZA==";         // old:old
const std::string kScriptLogin = "Basic YWxpY2U6czNjcmV0";  // alice:s3cret

// The call with this number, counted from 0, when it has come.
template <class E>
std::shared_ptr<FakeHooks::Call<E>> asked(Fixture& f, FakeHooks::Calls<E>& calls, size_t number = 0) {
    f.until([&] { return calls.size() > number; });
    return calls[number];
}

// Answers as if no handler had run.
template <class E>
void pass(Fixture& f, FakeHooks::Calls<E>& calls, size_t number = 0) {
    const auto call = asked(f, calls, number);
    call->reply(call->event, 0);
}

Resource locked(uint64_t size) {
    Resource resource = versioned(size, "\"v1\"");
    resource.head_status = 401;
    resource.headers.push_back({.name = "WWW-Authenticate", .value = "Basic realm=\"vault\""});
    return resource;
}

Setup withScripts() { return {.scripts = true}; }

// A task of the folder `a` with scripts, which has a login of its own.
struct Login {
    Login() : f([](Fixture&) { return withScripts(); }) {
        f.server.serve("/file.bin", locked(100));
        AddRequest request{.urls = {f.server.url("/file.bin")},
                           .folder_id = "a",
                           .headers = {{.name = "Authorization", .value = kOwnLogin}}};
        const auto added = f.complete(f.downloads->add(request));
        REQUIRE(added);
        id = added->added.at(0).id;
        f.start(id);
    }

    void reply(std::optional<std::string> user, std::optional<std::string> password) {
        const auto call = asked(f, f.hooks.logins);
        AuthRequiredEvent event = call->event;
        event.username = std::move(user);
        event.password = std::move(password);
        call->reply(event);
    }

    // Lets the other events pass and waits for the end of the run.
    void finish() {
        pass(f, f.hooks.responses);
        pass(f, f.hooks.completions);
        f.until([&] { return f.ended(id); });
    }

    Fixture f;
    Uuid id{};
};

TEST_CASE("The login of a script is sent for the attempt and is not stored") {
    Login login;
    Fixture& f = login.f;
    const auto call = asked(f, f.hooks.logins);
    CHECK(call->event.url == f.server.url("/file.bin"));
    CHECK(call->event.realm == "vault");
    // What the task has is not shown.
    CHECK_FALSE(call->event.username);
    CHECK_FALSE(call->event.password);

    f.server.serve("/file.bin", versioned(100, "\"v1\""));
    login.reply("alice", "s3cret");
    login.finish();

    const std::vector<SeenRequest> seen = f.server.requests();
    REQUIRE(seen.size() == 3);
    CHECK(seen[0].header("Authorization") == kOwnLogin);
    CHECK(seen[1].method == "HEAD");
    CHECK(seen[1].header("Authorization") == kScriptLogin);
    CHECK(seen[1].count("Authorization") == 1);
    CHECK(seen[2].method == "GET");
    CHECK(seen[2].header("Authorization") == kScriptLogin);
    const DownloadTask* done = f.downloads->historyTask(login.id);
    REQUIRE(done);
    CHECK(done->headers.at("Authorization") == kOwnLogin);
    const auto tells = [](std::string_view message) {
        return message.contains("s3cret") || message.contains(kScriptLogin);
    };
    CHECK(std::ranges::none_of(done->logs, tells, &LogEntry::message));
    CHECK(std::ranges::none_of(f.messages, tells));
}

TEST_CASE("The name of a file behind a login is that of the answer to the login") {
    Login login;
    Fixture& f = login.f;
    asked(f, f.hooks.logins);
    Resource open = versioned(100, "\"v1\"");
    open.headers.push_back({.name = "Content-Disposition", .value = "attachment; filename=\"vault.bin\""});
    f.server.serve("/file.bin", open);

    login.reply("alice", "s3cret");
    login.finish();

    CHECK(namesIn(f.dir) == std::vector<std::string>{"vault.bin"});
}

TEST_CASE("A login of a script that the server refuses fails the download") {
    Login login;
    Fixture& f = login.f;

    login.reply("alice", "s3cret");
    f.until([&] { return f.ended(login.id); });

    CHECK(f.record(login.id).error_message == "Authentication failed: Invalid credentials");
    CHECK(f.server.requests().size() == 2);
    CHECK(namesIn(f.dir).empty());
}

TEST_CASE("A script that gives a user and no password gives no login") {
    Login login;
    Fixture& f = login.f;

    login.reply("alice", std::nullopt);
    f.until([&] { return f.ended(login.id); });

    CHECK(f.record(login.id).error_message == "Authentication required (HTTP 401) but no credentials provided");
    CHECK(f.server.requests().size() == 1);
}

TEST_CASE("A pause while authRequired waits leaves no file") {
    Login login;
    Fixture& f = login.f;
    asked(f, f.hooks.logins);

    REQUIRE(f.complete(f.downloads->pause(login.id)));

    CHECK(f.record(login.id).status == DownloadStatus::Paused);
    CHECK(f.server.requests().size() == 1);
    CHECK(namesIn(f.dir).empty());
}

TEST_CASE("headersReceived has the answer to HEAD, and a change of it is not taken over") {
    Fixture f([](Fixture&) { return withScripts(); });
    Resource resource = versioned(300, "\"v1\"");
    resource.headers.push_back({.name = "Content-Type", .value = "application/x-test"});
    f.server.serve("/h.bin", resource);
    const Uuid id = f.add("/h.bin");
    f.start(id);

    const auto call = asked(f, f.hooks.responses);
    CHECK(call->event.url == f.server.url("/h.bin"));
    CHECK(call->event.status == 200);
    CHECK(call->event.content_length == 300);
    CHECK(call->event.etag == "\"v1\"");
    CHECK(call->event.content_type == "application/x-test");
    CHECK(call->event.headers.at("etag") == "\"v1\"");
    CHECK(f.gets().empty());
    HeadersReceivedEvent changed = call->event;
    changed.etag = "tampered";
    changed.content_length = 1;
    call->reply(changed);
    pass(f, f.hooks.completions);
    f.until([&] { return f.ended(id); });

    const DownloadTask* done = f.downloads->historyTask(id);
    REQUIRE(done);
    CHECK(done->etag == "\"v1\"");
    CHECK(done->size == 300);
    CHECK(contentOf(f.dir / "h.bin") == part(300));
}

TEST_CASE("headersReceived has the status of a HEAD that was refused") {
    Fixture f([](Fixture&) { return withScripts(); });
    Resource resource = versioned(10, "\"v1\"");
    resource.head_status = 405;
    f.server.serve("/file.bin", resource);
    const Uuid id = f.add("/file.bin");
    f.start(id);

    CHECK(asked(f, f.hooks.responses)->event.status == 405);
}

TEST_CASE("completed has the directory with the date, and the bytes of a file whose length was not sent") {
    Timestamp created{};
    Fixture f([&](Fixture& setup) {
        DownloadTask task = setup.task("/dated.bin", "dated.bin");
        created = task.created_at;
        return Setup{.tasks = {task},
                     .configure = [](Config& config) { config.folders["a"].auto_date_directory = true; },
                     .scripts = true};
    });
    Resource resource = versioned(3000, "\"v1\"");
    resource.send_length = false;
    f.server.serve("/dated.bin", resource);
    const Uuid id = f.downloads->tasks().at(0).id;
    f.start(id);
    pass(f, f.hooks.responses);

    const auto call = asked(f, f.hooks.completions);

    const std::chrono::year_month_day day = localDate(created);
    const std::filesystem::path dated =
            f.dir / std::format("{:04}{:02}{:02}", static_cast<int>(day.year()), static_cast<unsigned>(day.month()),
                                static_cast<unsigned>(day.day()));
    CHECK(call->event.url == f.server.url("/dated.bin"));
    CHECK(call->event.filename == "dated.bin");
    CHECK(call->event.save_path == pathText(dated));
    CHECK(call->event.size == 3000);
    CHECK(call->event.duration.has_value());
    CHECK_FALSE(call->event.new_filename);
    CHECK_FALSE(call->event.move_to_path);
}

// A download of 120 bytes that has asked `completed`.
struct Complete {
    explicit Complete(const std::optional<std::string>& chosen = std::nullopt)
        : f([](Fixture&) { return withScripts(); }) {
        f.server.serve("/file.bin", versioned(120, "\"v1\""));
        id = f.add("/file.bin");
        if (chosen) REQUIRE(f.downloads->setUserFilename(id, *chosen));
        f.start(id);
        pass(f, f.hooks.responses);
        call = asked(f, f.hooks.completions);
    }

    // Answers as a script that leaves these, and waits for the record of History.
    DownloadTask reply(std::optional<std::string> name, std::optional<std::string> target) {
        CompletedEvent event = call->event;
        event.new_filename = std::move(name);
        event.move_to_path = std::move(target);
        call->reply(event);
        f.until([&] { return f.ended(id); });
        const DownloadTask* done = f.downloads->historyTask(id);
        REQUIRE(done);
        return *done;
    }

    std::vector<CompletedEntry> completionLog() {
        std::vector<CompletedEntry> entries;
        for (const std::string& name : namesIn(f.temp.file(u8"logs"))) {
            const std::string text = contentOf(f.temp.file(u8"logs") / pathFromText(name));
            const auto entry = decodeCompleted(std::string_view(text).substr(0, text.find('\n')));
            REQUIRE(entry);
            entries.push_back(*entry);
        }
        return entries;
    }

    Fixture f;
    Uuid id{};
    std::shared_ptr<FakeHooks::Call<CompletedEvent>> call;
};

TEST_CASE("A file that a script renames and moves is recorded where it is") {
    Complete download;
    Fixture& f = download.f;
    const std::filesystem::path moved = f.temp.file(u8"moved");

    const DownloadTask done = download.reply("renamed.bin", pathText(moved));

    CHECK(done.filename == "renamed.bin");
    CHECK(done.save_path == pathText(moved));
    // The task no longer writes into the file.
    CHECK_FALSE(done.filename_settled);
    CHECK(contentOf(moved / "renamed.bin") == part(120));
    CHECK(namesIn(f.dir).empty());
    const std::vector<CompletedEntry> entries = download.completionLog();
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].filename == "renamed.bin");
}

TEST_CASE("A name that the user has chosen is kept, and the file is still moved") {
    Complete download("mine.bin");

    const DownloadTask done = download.reply("script.bin", "elsewhere");

    CHECK(done.filename == "mine.bin");
    CHECK(namesIn(download.f.dir / "elsewhere") == std::vector<std::string>{"mine.bin"});
}

TEST_CASE("An empty newFilename changes nothing") {
    Complete download;

    const DownloadTask done = download.reply("", std::nullopt);

    CHECK(done.filename == "file.bin");
    CHECK(namesIn(download.f.dir) == std::vector<std::string>{"file.bin"});
}

TEST_CASE("A move that is refused leaves the file and the record, and is logged") {
    Complete download;
    Fixture& f = download.f;

    const DownloadTask done = download.reply(std::nullopt, "../escaped");

    CHECK(done.filename == "file.bin");
    CHECK(done.save_path == pathText(f.dir));
    CHECK(done.filename_settled);
    CHECK(namesIn(f.dir) == std::vector<std::string>{"file.bin"});
    CHECK(std::ranges::contains(f.messages, std::format("download {}: Script moveToPath '../escaped' rejected: "
                                                        "contains '..'",
                                                        download.id.text())));
}

TEST_CASE("A pause while completed waits lets the download complete, which is saved as downloading meanwhile") {
    Complete download;
    Fixture& f = download.f;

    REQUIRE(f.complete(f.downloads->save()));
    QueueFile file(f.directory.queueFile());
    const auto saved = file.load();
    REQUIRE(saved);
    REQUIRE(saved->size() == 1);
    CHECK(saved->at(0).status == DownloadStatus::Downloading);
    const auto paused = f.spawn(f.downloads->pause(download.id));
    f.context.poll();
    CHECK_FALSE(f.downloads->historyTask(download.id));

    download.reply(std::nullopt, std::nullopt);

    f.until([&] { return paused->has_value(); });
    CHECK(paused->value().has_value());
}

TEST_CASE("The status of a failure is that of the answer that was refused, and none after a cut connection") {
    Fixture f([](Fixture&) { return Setup{.scripts = true, .downloads_scripts = true}; });
    Resource refused = versioned(100, "\"v1\"");
    refused.get_statuses = {503};
    f.server.serve("/refused.bin", refused);
    Resource cut = versioned(100, "\"v1\"");
    cut.cut_at = 40;
    f.server.serve("/cut.bin", cut);

    size_t number = 0;
    for (const char* const path : {"/refused.bin", "/cut.bin"}) {
        const Uuid id = f.add(path);
        f.start(id);
        pass(f, f.hooks.before_requests, number);
        pass(f, f.hooks.responses, number);
        f.until([&] { return f.ended(id); });
        ++number;
    }

    REQUIRE(f.hooks.errors.size() == 2);
    CHECK(f.hooks.errors[0].event.status_code == 503);
    CHECK_FALSE(f.hooks.errors[1].event.status_code);
}

}  // namespace
}  // namespace dwso
