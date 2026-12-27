#include "script/events.h"

#include <catch2/catch_test_macros.hpp>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace dwso {
namespace {

using Headers = std::map<std::string, std::string>;

const std::string kUrl = "https://example.com/a.zip";

TEST_CASE("Every name and alias of an event is known, and no other name") {
    using enum ScriptEvent;
    const std::pair<std::string_view, ScriptEvent> names[] = {{"beforeRequest", BeforeRequest},
                                                              {"onBeforeRequest", BeforeRequest},
                                                              {"headersReceived", HeadersReceived},
                                                              {"onHeadersReceived", HeadersReceived},
                                                              {"authRequired", AuthRequired},
                                                              {"onAuthRequired", AuthRequired},
                                                              {"completed", Completed},
                                                              {"complete", Completed},
                                                              {"onCompleted", Completed},
                                                              {"error", Error},
                                                              {"errorOccurred", Error},
                                                              {"onErrorOccurred", Error},
                                                              {"progress", Progress},
                                                              {"onProgress", Progress}};
    for (const auto& [name, event] : names) {
        INFO("name: " << name);
        CHECK(scriptEventOf(name) == event);
    }
    CHECK(scriptEventOf("Completed") == std::nullopt);
    CHECK(scriptEventName(Completed) == "completed");
    CHECK(scriptEventName(Error) == "error");
}

TEST_CASE("An event is encoded with the names that scripts see") {
    CHECK(encodeEvent(BeforeRequestEvent{.url = kUrl,
                                         .headers = {{"Referer", "https://example.com/"}},
                                         .user_agent = "UA/1.0",
                                         .download_id = "id"}) ==
          R"({"url":"https://example.com/a.zip","headers":{"Referer":"https://example.com/"},)"
          R"("userAgent":"UA/1.0","downloadId":"id"})");
    CHECK(encodeEvent(HeadersReceivedEvent{.url = kUrl,
                                           .status = 200,
                                           .headers = {{"etag", "\"abc\""}},
                                           .content_length = 1024,
                                           .etag = "\"abc\"",
                                           .last_modified = "Wed, 21 Oct 2015 07:28:00 GMT",
                                           .content_type = "application/zip"}) ==
          R"({"url":"https://example.com/a.zip","status":200,"headers":{"etag":"\"abc\""},"contentLength":1024,)"
          R"("etag":"\"abc\"","lastModified":"Wed, 21 Oct 2015 07:28:00 GMT","contentType":"application/zip"})");
    CHECK(encodeEvent(AuthRequiredEvent{.url = kUrl, .realm = "files", .username = "u", .password = "p"}) ==
          R"({"url":"https://example.com/a.zip","realm":"files","username":"u","password":"p"})");
    CHECK(encodeEvent(CompletedEvent{.url = kUrl,
                                     .filename = "a.zip",
                                     .save_path = "/downloads",
                                     .new_filename = "b.zip",
                                     .move_to_path = "/archive",
                                     .size = 1024,
                                     .duration = 5.5}) ==
          R"({"url":"https://example.com/a.zip","filename":"a.zip","savePath":"/downloads","newFilename":"b.zip",)"
          R"("moveToPath":"/archive","size":1024,"duration":5.5})");
    CHECK(encodeEvent(ErrorEvent{.url = kUrl,
                                 .filename = "a.zip",
                                 .error = "503 Service Unavailable",
                                 .retry_count = 4,
                                 .status_code = 503}) ==
          R"({"url":"https://example.com/a.zip","filename":"a.zip","error":"503 Service Unavailable",)"
          R"("retryCount":4,"statusCode":503})");
    CHECK(encodeEvent(ProgressEvent{.url = kUrl,
                                    .filename = "a.zip",
                                    .downloaded = 512,
                                    .total = 1024,
                                    .speed = 1024.5,
                                    .percentage = 50.0}) ==
          R"({"url":"https://example.com/a.zip","filename":"a.zip","downloaded":512,"total":1024,"speed":1024.5,)"
          R"("percentage":50})");
}

TEST_CASE("What is unknown in an event is null, and an unknown download id is left out") {
    CHECK(encodeEvent(BeforeRequestEvent{.url = "u"}) == R"({"url":"u","headers":{},"userAgent":null})");
    CHECK(encodeEvent(HeadersReceivedEvent{.url = "u", .status = 404}) ==
          R"({"url":"u","status":404,"headers":{},"contentLength":null,"etag":null,"lastModified":null,)"
          R"("contentType":null})");
    CHECK(encodeEvent(AuthRequiredEvent{.url = "u"}) == R"({"url":"u","realm":null,"username":null,"password":null})");
    CHECK(encodeEvent(CompletedEvent{.url = "u", .filename = "f", .save_path = "d"}) ==
          R"({"url":"u","filename":"f","savePath":"d","newFilename":null,"moveToPath":null,"size":0,)"
          R"("duration":null})");
    CHECK(encodeEvent(ErrorEvent{.url = "u", .error = "e"}) ==
          R"({"url":"u","filename":null,"error":"e","retryCount":0,"statusCode":null})");
    CHECK(encodeEvent(ProgressEvent{.url = "u", .filename = "f"}) ==
          R"({"url":"u","filename":"f","downloaded":0,"total":null,"speed":null,"percentage":null})");
}

TEST_CASE("A control character in a text of an event is escaped") {
    CHECK(encodeEvent(AuthRequiredEvent{.url = "u", .realm = "a\x01\nb"}) ==
          R"({"url":"u","realm":"a\u0001\nb","username":null,"password":null})");
}

TEST_CASE("Before a request, the URL, the headers and the User-Agent are taken over, and nothing else") {
    BeforeRequestEvent event{.url = kUrl, .headers = {{"A", "1"}}, .download_id = "id"};

    REQUIRE(applyChanges(R"({"url":"https://example.org/b","headers":{"B":"2"},"userAgent":"UA","downloadId":5,)"
                         R"("extra":{"x":[1]}})",
                         event));

    CHECK(event.url == "https://example.org/b");
    CHECK(event.headers == Headers{{"B", "2"}});
    CHECK(event.user_agent == "UA");
    CHECK(event.download_id == "id");
}

TEST_CASE("For a login, the user and the password are taken over, and nothing else") {
    AuthRequiredEvent event{.url = kUrl, .realm = "files"};

    REQUIRE(applyChanges(R"({"url":"https://example.org/","realm":"other","username":"u","password":"p"})", event));

    CHECK(event.url == kUrl);
    CHECK(event.realm == "files");
    CHECK(event.username == "u");
    CHECK(event.password == "p");
}

TEST_CASE("After a download, the new name and the target are taken over, and nothing else") {
    CompletedEvent event{.url = kUrl, .filename = "a.zip", .save_path = "d", .size = 7};

    REQUIRE(applyChanges(R"({"filename":"x","savePath":"y","size":"z","newFilename":"b.zip","moveToPath":"sub"})",
                         event));

    CHECK(event.filename == "a.zip");
    CHECK(event.save_path == "d");
    CHECK(event.size == 7);
    CHECK(event.new_filename == "b.zip");
    CHECK(event.move_to_path == "sub");
}

TEST_CASE("A header value that is a number is an error that leaves the event unchanged") {
    BeforeRequestEvent event{.url = kUrl, .headers = {{"A", "1"}}};

    const auto applied = applyChanges(R"({"url":"other","headers":{"X-Count":5},"userAgent":"UA"})", event);

    REQUIRE_FALSE(applied);
    CHECK(applied.error().message == "headers is not an object with strings as values");
    CHECK(event.url == kUrl);
    CHECK(event.headers == Headers{{"A", "1"}});
    CHECK(event.user_agent == std::nullopt);
}

TEST_CASE("A missing URL is an error that leaves the event unchanged") {
    BeforeRequestEvent event{.url = kUrl, .headers = {{"A", "1"}}};

    // `url = undefined` leaves the member out of the JSON.
    const auto applied = applyChanges(R"({"headers":{},"userAgent":"UA"})", event);

    REQUIRE_FALSE(applied);
    CHECK(applied.error().message == "url is not a string");
    CHECK(event.url == kUrl);
    CHECK(event.headers == Headers{{"A", "1"}});
}

TEST_CASE("A new name that is an object is an error that leaves the event unchanged") {
    CompletedEvent event{.url = kUrl, .filename = "a.zip", .save_path = "d"};

    const auto applied = applyChanges(R"({"newFilename":{},"moveToPath":"sub"})", event);

    REQUIRE_FALSE(applied);
    CHECK(applied.error().message == "newFilename is not a string");
    CHECK(event.new_filename == std::nullopt);
    CHECK(event.move_to_path == std::nullopt);
}

TEST_CASE("A User-Agent that is null or missing is none") {
    BeforeRequestEvent event{.url = kUrl, .user_agent = "UA"};
    REQUIRE(applyChanges(R"({"url":"u","headers":{},"userAgent":null})", event));
    CHECK(event.user_agent == std::nullopt);

    event.user_agent = "UA";
    REQUIRE(applyChanges(R"({"url":"u","headers":{}})", event));
    CHECK(event.user_agent == std::nullopt);
}

TEST_CASE("The percentage is unknown without a total, and at most 100") {
    CHECK(percentageOf(50, 200) == 25.0);
    CHECK(percentageOf(0, 10) == 0.0);
    CHECK(percentageOf(10, std::nullopt) == std::nullopt);
    CHECK(percentageOf(10, 0) == std::nullopt);
    CHECK(percentageOf(300, 200) == 100.0);
}

}  // namespace
}  // namespace dwso
