#include "engine/requests.h"

#include <asio/bind_cancellation_slot.hpp>
#include <asio/cancellation_signal.hpp>
#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/io_context.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "engine/http_thread.h"
#include "engine/part_plan.h"
#include "engine/proxy.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/proxy_sources.h"
#include "model/task.h"
#include "support/temp_dir.h"
#include "support/test_server.h"

namespace dwso {
namespace {

using testing::readFile;
using testing::Resource;
using testing::SeenRequest;
using testing::TempDir;
using testing::TestServer;
using namespace std::chrono_literals;

const std::vector<Header> kPlain{{"Accept", "*/*"}};

// The test thread is the engine thread.
struct Engine {
    Engine() = default;
    explicit Engine(const ProxySources& proxy, RequestTimeouts timeouts = {})
        : requests(*http, ProxyRules(proxy), timeouts) {}
    Engine(RequestTimeouts timeouts, MonotonicClock now)
        : requests(*http, ProxyRules(ProxySources{}), timeouts, std::move(now)) {}

    RequestResult complete(asio::awaitable<RequestResult> operation) {
        std::optional<RequestResult> result;
        asio::co_spawn(context, keep(std::move(operation), result), asio::detached);
        run();
        REQUIRE(result.has_value());
        return std::move(*result);
    }

    static asio::awaitable<void> keep(asio::awaitable<RequestResult> operation, std::optional<RequestResult>& result) {
        co_await asio::this_coro::throw_if_cancelled(false);
        result = co_await std::move(operation);
    }

    void run() {
        context.run_for(10s);
        REQUIRE(context.stopped());
        context.restart();
    }

    RequestResult head(const std::string& url, std::vector<Header> headers = kPlain) {
        return complete(requests.head(url, std::move(headers)));
    }
    RequestResult get(const std::string& url, const std::filesystem::path& file, PartPlan plan = {},
                      std::vector<Header> headers = kPlain) {
        return complete(requests.get(url, std::move(headers), file, std::move(plan), {}));
    }

    asio::io_context context;
    std::optional<HttpThread> http{std::in_place, context.get_executor()};
    Requests requests{*http, ProxyRules(ProxySources{}), {}};
};

std::filesystem::path fileWith(const TempDir& directory, std::string_view content) {
    const std::filesystem::path file = directory.file(u8"ダウンロード.bin");
    std::ofstream(file, std::ios::binary) << content;
    return file;
}

PartPlan continueAt(uint64_t offset, std::optional<std::string> if_range = std::nullopt) {
    return {.action = PartAction::Continue, .offset = offset, .if_range = std::move(if_range)};
}

std::vector<std::string> calls(const TestServer& server) {
    std::vector<std::string> calls;
    for (const SeenRequest& request : server.requests()) calls.push_back(request.method + " " + request.target);
    return calls;
}

Config configWithFolder(Folder folder) {
    Config config = defaultConfig("downloads");
    config.folders.emplace("f", std::move(folder));
    return config;
}

std::optional<std::string> valueOf(const std::vector<Header>& headers, std::string_view name) {
    for (const Header& header : headers) {
        if (header.name == name) return header.value;
    }
    return std::nullopt;
}

TEST_CASE("The headers of a download are Accept, User-Agent, Referer, its own and Accept-Encoding") {
    Config config = defaultConfig("downloads");
    config.download.referrer = {.policy = ReferrerPolicy::UrlOrigin};
    DownloadTask task{.url = "https://example.com/a/file.zip", .folder_id = "f"};
    task.headers = {{"Cookie", "a=1"}, {"accept", "text/plain"}, {"X-Name", "日本"}};

    const auto headers = requestHeaders(task, config);

    REQUIRE(headers);
    CHECK(*headers == std::vector<Header>{{"User-Agent", std::string(kDefaultUserAgent)},
                                          {"Referer", "https://example.com/"},
                                          {"Cookie", "a=1"},
                                          {"X-Name", "日本"},
                                          {"accept", "text/plain"},
                                          {"Accept-Encoding", "identity"}});
}

TEST_CASE("Basic authorization is the user and the password in base64") {
    CHECK(basicAuthorization("user", "pass") == "Basic dXNlcjpwYXNz");
    CHECK(basicAuthorization("user", "パスワード") == "Basic dXNlcjrjg5Hjgrnjg6/jg7zjg4k=");
}

TEST_CASE("A given authorization is sent in place of that of the task") {
    DownloadTask task{.url = "http://h/"};
    task.headers = {{"authorization", "Bearer token"}};

    const auto headers = requestHeaders(task, defaultConfig("downloads"), "Basic dXNlcjpwYXNz");

    REQUIRE(headers);
    CHECK(valueOf(*headers, "Authorization") == "Basic dXNlcjpwYXNz");
    CHECK(valueOf(*headers, "authorization") == std::nullopt);
}

TEST_CASE("An Accept-Encoding of the task is the only one") {
    DownloadTask task{.url = "http://h/"};
    task.headers = {{"accept-encoding", "gzip"}};

    const auto headers = requestHeaders(task, defaultConfig("downloads"));

    REQUIRE(headers);
    CHECK(*headers == std::vector<Header>{{"Accept", "*/*"},
                                          {"User-Agent", std::string(kDefaultUserAgent)},
                                          {"accept-encoding", "gzip"}});
}

TEST_CASE("The User-Agent is that of the task, else of the folder, else of the application") {
    Config config = configWithFolder({.name = "f", .user_agent = "of the folder"});
    config.download.user_agent = "of the application";
    DownloadTask task{.url = "http://h/", .folder_id = "f", .user_agent = "of the task"};
    const auto agent = [&] { return valueOf(requestHeaders(task, config).value(), "User-Agent"); };

    CHECK(agent() == "of the task");
    task.user_agent.reset();
    CHECK(agent() == "of the folder");
    task.folder_id = "other";
    CHECK(agent() == "of the application");
}

TEST_CASE("A Referer of the task wins over the policy of the folder, which wins over that of the application") {
    Config config = configWithFolder(
            {.name = "f", .referrer = Referrer{.policy = ReferrerPolicy::Custom, .custom = "http://of.folder/"}});
    config.download.referrer = {.policy = ReferrerPolicy::SameAsUrl};
    DownloadTask task{.url = "http://h/file", .folder_id = "f"};
    const auto referer = [&](std::string_view name) { return valueOf(requestHeaders(task, config).value(), name); };

    CHECK(referer("Referer") == "http://of.folder/");
    task.folder_id = "other";
    CHECK(referer("Referer") == "http://h/file");
    task.headers = {{"referer", "http://own/"}};
    CHECK(referer("referer") == "http://own/");
    CHECK_FALSE(referer("Referer"));
}

TEST_CASE("A header that cannot be sent is an error") {
    DownloadTask task{.url = "http://h/"};
    const auto error = [&] { return requestHeaders(task, defaultConfig("downloads")).error().message; };

    for (const std::string& name : {std::string(), std::string("A B"), std::string("A:B"), std::string("A\r\n"),
                                    std::string("名前"), std::string("A;")}) {
        task.headers = {{name, "value"}};
        CHECK(error() == "invalid HTTP header name");
    }
    for (const std::string& value : {std::string("a\r\nB: c"), std::string("a\n"), std::string("a\0", 2),
                                     std::string("\x7f"), std::string("\x1f")}) {
        task.headers = {{"A", value}};
        CHECK(error() == "failed to parse header value");
    }
    task.headers = {{"!#$%&'*+-.^_`|~09AZaz", "tab\t and 日本"}};
    CHECK(requestHeaders(task, defaultConfig("downloads")));
    task.headers.clear();
    task.user_agent = "line\nfeed";
    CHECK(error() == "failed to parse header value");
}

TEST_CASE("A HEAD and a GET follow a redirect, each from the URL of the task") {
    TestServer server;
    server.serve("/start", {.location = "/target.bin"});
    server.serve("/target.bin", {.size = 1000, .get_statuses = {500}});
    const TempDir directory;
    const auto file = fileWith(directory, "");
    Engine engine;
    const std::string url = server.url("/start");

    const RequestResult head = engine.head(url);
    const RequestResult failed = engine.get(url, file);
    engine.head(url);
    const RequestResult got = engine.get(url, file);

    CHECK(head.http.end == HttpEnd::Answered);
    CHECK(head.http.status == 200);
    CHECK(head.url == server.url("/target.bin"));
    CHECK(head.redirected);
    CHECK(failed.http.end == HttpEnd::Failed);
    CHECK(failed.http.error == "HTTP 500 - Internal Server Error");
    CHECK(got.http.end == HttpEnd::Answered);
    CHECK(got.url == server.url("/target.bin"));
    CHECK(got.redirected);
    CHECK(readFile(file) == TestServer::content(0, 1000));
    CHECK(calls(server) == std::vector<std::string>{"HEAD /start", "HEAD /target.bin", "GET /start", "GET /target.bin",
                                                    "HEAD /start", "HEAD /target.bin", "GET /start",
                                                    "GET /target.bin"});
}

TEST_CASE("A URL that is only normalised is no redirect") {
    TestServer server;
    server.serve("/ファイル 1.zip", {.size = 10});
    Engine engine;

    const RequestResult result = engine.head(server.url("/a/../ファイル 1.zip#part"));

    CHECK(result.http.status == 200);
    CHECK_FALSE(result.redirected);
    CHECK(result.url == server.url("/%E3%83%95%E3%82%A1%E3%82%A4%E3%83%AB%201.zip"));
    CHECK(server.requests().at(0).target == "/%E3%83%95%E3%82%A1%E3%82%A4%E3%83%AB%201.zip");
}

TEST_CASE("Ten redirects are followed and eleven are too many") {
    TestServer server;
    for (int i = 0; i < 11; ++i) server.serve(std::format("/{}", i), {.location = std::format("/{}", i + 1)});
    server.serve("/11", {.size = 1});
    Engine engine;

    const RequestResult ten = engine.head(server.url("/1"));
    CHECK(ten.http.end == HttpEnd::Answered);
    CHECK(ten.http.status == 200);
    CHECK(server.requests().size() == 11);

    const RequestResult eleven = engine.head(server.url("/0"));
    CHECK(eleven.http.end == HttpEnd::Failed);
    CHECK(eleven.http.error == "too many redirects");
    CHECK(server.requests().size() == 22);
}

TEST_CASE("A redirect to another port loses the credentials and gets the previous URL as Referer") {
    TestServer first;
    TestServer second;
    second.serve("/end", {.size = 1});
    second.serve("/on", {.location = "/end"});
    first.serve("/start", {.location = second.url("/on")});
    Engine engine;

    const RequestResult result = engine.head(
            first.url("/start"),
            {{"Authorization", "Basic abc"}, {"Cookie", "a=1"}, {"X-Kept", "yes"}, {"Referer", "http://own/"}});

    CHECK(result.http.status == 200);
    const SeenRequest asked = first.requests().at(0);
    CHECK(asked.header("Authorization") == "Basic abc");
    CHECK(asked.header("Cookie") == "a=1");
    CHECK(asked.header("Referer") == "http://own/");
    const std::vector<SeenRequest> followed = second.requests();
    REQUIRE(followed.size() == 2);
    for (const SeenRequest& request : followed) {
        CHECK_FALSE(request.header("Authorization"));
        CHECK_FALSE(request.header("Cookie"));
        CHECK(request.header("X-Kept") == "yes");
        CHECK(request.count("Referer") == 1);
    }
    CHECK(followed[0].header("Referer") == first.url("/start"));
    CHECK(followed[1].header("Referer") == second.url("/on"));
}

TEST_CASE("A user in the URL becomes a header that stays on the same server") {
    TestServer server;
    server.serve("/start", {.location = server.url("/end")});
    server.serve("/end", {.size = 1});
    Engine engine;
    const std::string url = std::format("http://us%40er:p%3Aw@127.0.0.1:{}/start", server.port());

    const RequestResult result = engine.head(url);

    CHECK(result.http.status == 200);
    CHECK(result.url == server.url("/end"));
    const std::vector<SeenRequest> seen = server.requests();
    REQUIRE(seen.size() == 2);
    CHECK(seen[0].target == "/start");
    // base64 of "us@er:p:w"
    CHECK(seen[0].header("Authorization") == "Basic dXNAZXI6cDp3");
    CHECK(seen[1].header("Authorization") == "Basic dXNAZXI6cDp3");
}

TEST_CASE("A user that a redirect names is not sent") {
    TestServer server;
    server.serve("/start", {.location = std::format("http://other:secret@127.0.0.1:{}/end", server.port())});
    server.serve("/end", {.size = 1});
    Engine engine;

    const RequestResult result = engine.head(server.url("/start"));

    CHECK(result.http.status == 200);
    CHECK(result.url == server.url("/end"));
    REQUIRE(server.requests().size() == 2);
    CHECK_FALSE(server.requests()[1].header("Authorization"));
}

TEST_CASE("The padding of Basic credentials and an Authorization of the task") {
    TestServer server;
    server.serve("/a", {.size = 1});
    Engine engine;
    const auto sent = [&](const std::string& user, std::vector<Header> headers = kPlain) {
        engine.head(std::format("http://{}@127.0.0.1:{}/a", user, server.port()), std::move(headers));
        return server.requests().back().header("Authorization");
    };

    CHECK(sent("a") == "Basic YTo=");
    CHECK(sent("a:b") == "Basic YTpi");
    CHECK(sent("a:bc") == "Basic YTpiYw==");
    CHECK(sent("a", {{"authorization", "Bearer x"}}) == "Bearer x");
    CHECK(server.requests().back().count("Authorization") == 1);
}

TEST_CASE("A plan to continue asks for the rest with its If-Range, any other for the whole file") {
    TestServer server;
    server.serve("/data", {.size = 5000, .headers = {{"ETag", "\"v1\""}}});
    const TempDir directory;
    const auto file = fileWith(directory, TestServer::content(0, 1000));
    Engine engine;

    const RequestResult rest = engine.get(server.url("/data"), file, continueAt(1000, "\"v1\""),
                                          {{"Range", "bytes=7-"}, {"If-Range", "\"old\""}});

    CHECK(rest.http.body == BodyAction::Append);
    CHECK(rest.http.file_size == 5000);
    CHECK(readFile(file) == TestServer::content(0, 5000));
    REQUIRE(server.requests().size() == 1);
    CHECK(server.requests()[0].header("Range") == "bytes=1000-");
    CHECK(server.requests()[0].count("Range") == 1);
    CHECK(server.requests()[0].header("If-Range") == "\"v1\"");
    CHECK(server.requests()[0].count("If-Range") == 1);

    const PartAction action = GENERATE(PartAction::New, PartAction::Restart);
    const RequestResult whole = engine.get(server.url("/data"), file, {.action = action});

    CHECK(whole.http.body == BodyAction::Rewrite);
    CHECK(readFile(file) == TestServer::content(0, 5000));
    CHECK_FALSE(server.requests().back().header("Range"));
    CHECK_FALSE(server.requests().back().header("If-Range"));
}

TEST_CASE("A resource that changed since the If-Range is written from the start") {
    TestServer server;
    server.serve("/data", {.size = 3000, .salt = 1, .headers = {{"ETag", "\"v2\""}}});
    const TempDir directory;
    const auto file = fileWith(directory, TestServer::content(0, 1000));
    Engine engine;

    const RequestResult result = engine.get(server.url("/data"), file, continueAt(1000, "\"v1\""));

    CHECK(result.http.status == 200);
    CHECK(result.http.body == BodyAction::Rewrite);
    CHECK(readFile(file) == TestServer::content(0, 3000, 1));
    CHECK(server.requests().size() == 1);
}

TEST_CASE("A 416 and a part from another place lead to one more GET for the whole file") {
    TestServer server;
    const std::vector<Header> version{{"ETag", "\"v\""}};
    server.serve("/short", {.size = 500, .headers = version});
    server.serve("/shifted", {.size = 5000, .headers = version, .range = Resource::Range::Shifted});
    server.serve("/unnamed", {.size = 5000, .headers = version, .range = Resource::Range::NoContentRange});
    server.serve("/from", {.location = "/shifted"});
    const auto [path, size, requests] = GENERATE(table<std::string, uint64_t, size_t>(
            {{"/short", 500, 2}, {"/shifted", 5000, 2}, {"/unnamed", 5000, 2}, {"/from", 5000, 4}}));
    const TempDir directory;
    const auto file = fileWith(directory, std::string(1000, 'x'));
    Engine engine;
    int bodies = 0;

    const RequestResult result = engine.complete(
            engine.requests.get(server.url(path), kPlain, file, continueAt(1000, "\"v\""),
                                {.on_body = [&](long, const std::vector<Header>&, BodyAction) { ++bodies; }}));

    CHECK(result.http.end == HttpEnd::Answered);
    CHECK(result.http.body == BodyAction::Rewrite);
    CHECK(result.http.file_size == size);
    CHECK(readFile(file) == TestServer::content(0, size));
    CHECK(bodies <= 1);
    const std::vector<SeenRequest> seen = server.requests();
    REQUIRE(seen.size() == requests);
    CHECK(seen.front().header("Range") == "bytes=1000-");
    CHECK(seen.front().header("If-Range") == "\"v\"");
    CHECK_FALSE(seen.back().header("Range"));
    CHECK_FALSE(seen.back().header("If-Range"));
}

TEST_CASE("The second GET is not repeated again") {
    TestServer server;
    server.serveRaw("/data", "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\n\r\n");
    const TempDir directory;
    const auto file = fileWith(directory, "part");
    Engine engine;

    const RequestResult result = engine.get(server.url("/data"), file, continueAt(4));

    CHECK(result.http.end == HttpEnd::Failed);
    CHECK(result.http.error == "HTTP 416 - Client Error (416)");
    CHECK(server.requests().size() == 2);
    CHECK(readFile(file) == "part");
}

TEST_CASE("A GET that is refused in the end fails with the text of its status") {
    TestServer server;
    server.serve("/realm", {.headers = {{"WWW-Authenticate", "Basic realm=\"the files\""}}, .get_statuses = {401}});
    server.serve("/norealm", {.get_statuses = {401}});
    server.serve("/proxy", {.headers = {{"Proxy-Authenticate", "Basic realm=outer"}}, .get_statuses = {407}});
    server.serve("/nowhere", {.get_statuses = {302}});
    const auto [path, error] =
            GENERATE(table<std::string, std::string>({{"/missing", "HTTP 404 - Not Found"},
                                                      {"/realm", "HTTP 401 - Unauthorized: realm=the files"},
                                                      {"/norealm", "HTTP 401 - Unauthorized: realm=unknown"},
                                                      {"/proxy", "HTTP 407 - Client Error (407): realm=outer"},
                                                      {"/nowhere", "HTTP 302 - HTTP Error (302)"}}));
    const TempDir directory;
    const auto file = fileWith(directory, "kept");
    Engine engine;

    const RequestResult result = engine.get(server.url(path), file);

    CHECK(result.http.end == HttpEnd::Failed);
    CHECK(result.http.error == error);
    CHECK(readFile(file) == "kept");
}

TEST_CASE("A HEAD is answered whatever its status") {
    TestServer server;
    server.serve("/a", {.head_status = 405});
    Engine engine;

    CHECK(engine.head(server.url("/a")).http.status == 405);
    const RequestResult missing = engine.head(server.url("/missing"));
    CHECK(missing.http.end == HttpEnd::Answered);
    CHECK(missing.http.status == 404);
    CHECK(missing.http.error.empty());
}

TEST_CASE("The request timeout is for all redirects together") {
    TestServer server;
    server.serve("/1", {.location = "/2"});
    server.serve("/2", {.location = "/3"});
    server.serve("/3", {.location = "/4"});
    server.serve("/4", {.size = 1});
    // Each look at this clock is 4 hours after the one before, so that no real time counts against a limit of 10 hours.
    Engine engine(RequestTimeouts{.request = 10h},
                  [now = std::chrono::steady_clock::time_point()]() mutable { return now += 4h; });

    const RequestResult result = engine.head(server.url("/1"));

    CHECK(result.http.end == HttpEnd::Failed);
    CHECK(result.http.error == "Operation timed out after 36000000 milliseconds");
    CHECK(server.requests().size() == 2);
    // Each request of its own is within the limit.
    CHECK(engine.head(server.url("/4")).http.status == 200);
}

TEST_CASE("A URL that cannot be asked fails without a request") {
    TestServer server;
    Engine engine;
    const auto [url, error] = GENERATE(
            table<std::string, std::string>({{"ftp://127.0.0.1/file", "only http and https can be downloaded"},
                                             {"ftps://127.0.0.1/file", "only http and https can be downloaded"},
                                             {"http://", "invalid URL"},
                                             {"no URL", "invalid URL"}}));

    const RequestResult result = engine.head(url);

    CHECK(result.http.end == HttpEnd::Failed);
    CHECK(result.http.error == error);
}

TEST_CASE("A chain that leads away from http and https ends with a text that names the URL") {
    TestServer server;
    server.serve("/a", {.location = "ftp://example.invalid/x"});
    Engine engine;

    const RequestResult result = engine.head(server.url("/a"));

    CHECK(result.http.end == HttpEnd::Failed);
    CHECK(result.http.error == "redirect to a URL that is not http or https: ftp://example.invalid/x");
}

TEST_CASE("A header that cannot be sent leaves the server unasked") {
    TestServer server;
    server.serve("/a", {.size = 10});
    const TempDir directory;
    const auto file = fileWith(directory, "part");
    Engine engine;

    CHECK(engine.head(server.url("/a"), {{"A B", "x"}}).http.error == "invalid HTTP header name");
    CHECK(engine.get(server.url("/a"), file, {}, {{"A", "x\r\nB: y"}}).http.error == "failed to parse header value");
    // Also one of the record, which a file edited by hand can have.
    CHECK(engine.get(server.url("/a"), file, continueAt(4, "\"v\"\r\nB: y")).http.error ==
          "failed to parse header value");

    CHECK(server.requests().empty());
    CHECK(readFile(file) == "part");
}

TEST_CASE("The proxy is chosen for each URL of a chain") {
    TestServer proxy;
    TestServer direct;
    proxy.serve("/a", {.location = "http://other.invalid/b"});
    proxy.serve("/b", {.location = direct.url("/c")});
    direct.serve("/c", {.size = 10});
    const TempDir directory;
    const auto file = fileWith(directory, "");
    Engine engine(ProxySources{.http = proxy.url(""), .no = "127.0.0.1"});

    const RequestResult result = engine.get("http://no-such-host.invalid/a", file);

    CHECK(result.http.end == HttpEnd::Answered);
    CHECK(readFile(file) == TestServer::content(0, 10));
    CHECK(calls(proxy) == std::vector<std::string>{"GET http://no-such-host.invalid/a", "GET http://other.invalid/b"});
    CHECK(calls(direct) == std::vector<std::string>{"GET /c"});
}

TEST_CASE("A cancellation between two redirects ends the sequence") {
    TestServer server;
    server.serve("/a", {.location = "/b"});
    server.serve("/b", {.size = 1});
    std::optional<RequestResult> result;
    asio::cancellation_signal cancel;
    // The clock is looked at for the deadline and then before each exchange, so the third look is between the two.
    int looks = 0;
    Engine engine(RequestTimeouts{.request = 1h}, [&] {
        if (++looks == 3) cancel.emit(asio::cancellation_type::terminal);
        return std::chrono::steady_clock::time_point();
    });

    asio::co_spawn(engine.context, Engine::keep(engine.requests.head(server.url("/a"), kPlain), result),
                   asio::bind_cancellation_slot(cancel.slot(), asio::detached));
    engine.run();

    REQUIRE(result.has_value());
    CHECK(result->http.end == HttpEnd::Cancelled);
    CHECK(calls(server) == std::vector<std::string>{"HEAD /a"});
}

TEST_CASE("A cancellation during a redirected exchange ends it, and nothing follows") {
    TestServer server;
    server.serve("/a", {.location = "/b"});
    server.serve("/b", {.size = 100000, .stall_at = 100});
    const TempDir directory;
    const auto file = fileWith(directory, "");
    Engine engine;
    std::optional<RequestResult> result;
    asio::cancellation_signal cancel;

    asio::co_spawn(
            engine.context,
            Engine::keep(engine.requests.get(
                                 server.url("/a"), kPlain, file, {},
                                 {.on_progress = [&](uint64_t) { cancel.emit(asio::cancellation_type::terminal); }}),
                         result),
            asio::bind_cancellation_slot(cancel.slot(), asio::detached));
    engine.run();

    REQUIRE(result.has_value());
    CHECK(result->http.end == HttpEnd::Cancelled);
    CHECK(result->redirected);
    CHECK(result->url == server.url("/b"));
    CHECK(readFile(file) == TestServer::content(0, 100));
}

}  // namespace
}  // namespace dwso
