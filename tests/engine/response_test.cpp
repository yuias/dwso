#include "engine/response.h"

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "model/messages.h"

namespace dwso {
namespace {

using Headers = std::vector<Header>;

ServerInfo read(const Headers& headers) { return readResponse(200, headers); }

std::optional<std::string> filenameOf(std::string disposition) {
    return read({{"Content-Disposition", std::move(disposition)}}).filename;
}

TEST_CASE("The headers of a response are read, without regard to the case of their names") {
    const ServerInfo info = read({{"Content-Length", "2048"},
                                  {"Accept-Ranges", "bytes"},
                                  {"ETag", "\"xyz789\""},
                                  {"last-modified", "Thu, 22 Oct 2015 08:30:00 GMT"},
                                  {"Content-Disposition", "attachment; filename=\"test.zip\""},
                                  {"CONTENT-TYPE", "application/zip"},
                                  {"x-custom-header", "custom-value"}});

    CHECK(info.status == 200);
    CHECK(info.size == 2048);
    CHECK(info.resume_supported);
    CHECK(info.etag == "\"xyz789\"");
    CHECK(info.last_modified == "Thu, 22 Oct 2015 08:30:00 GMT");
    CHECK(info.filename == "test.zip");
    CHECK(info.content_type == "application/zip");
    CHECK(info.headers.size() == 6);
    CHECK(info.headers.at("accept-ranges") == "bytes");
    CHECK_FALSE(info.headers.contains("x-custom-header"));
    CHECK_FALSE(info.auth_realm);
}

TEST_CASE("Missing and unreadable headers give nothing") {
    const ServerInfo none = read({});
    CHECK_FALSE(none.size);
    CHECK_FALSE(none.resume_supported);
    CHECK_FALSE(none.etag);
    CHECK_FALSE(none.last_modified);
    CHECK_FALSE(none.filename);
    CHECK_FALSE(none.content_type);
    CHECK(none.headers.empty());

    CHECK_FALSE(read({{"Accept-Ranges", "none"}}).resume_supported);
    CHECK_FALSE(read({{"Accept-Ranges", "Bytes"}}).resume_supported);
    for (const std::string length : {"invalid", "-1", "+1", " 1", "1 ", "1.0", "18446744073709551616", ""}) {
        CHECK_FALSE(read({{"Content-Length", length}}).size);
    }
    CHECK(read({{"Content-Length", "18446744073709551615"}}).size == std::numeric_limits<uint64_t>::max());
}

TEST_CASE("A value with a byte outside ASCII or a control character counts as absent") {
    const ServerInfo info = read({{"ETag", "\"ü\""},
                                  {"Content-Type", "text/plain\x7f"},
                                  {"Last-Modified", "a\x01"},
                                  {"Server", "a\tb"},
                                  {"Content-Disposition", "attachment; filename=\"日本.txt\""}});
    CHECK_FALSE(info.etag);
    CHECK_FALSE(info.content_type);
    CHECK_FALSE(info.last_modified);
    CHECK_FALSE(info.filename);
    CHECK(info.headers.size() == 1);
    CHECK(info.headers.at("server") == "a\tb");
}

TEST_CASE("Of a header that is repeated the first value is read, and the last one kept") {
    const ServerInfo info = read({{"ETag", "\"a\""}, {"ETag", "\"b\""}});
    CHECK(info.etag == "\"a\"");
    CHECK(info.headers.at("etag") == "\"b\"");
}

TEST_CASE("The name of Content-Disposition is that of filename*, else that of filename") {
    CHECK(filenameOf("inline; filename=\"___.jpg.webp\"; filename*=UTF-8''%E3%81%93%E3%81%AE%E3%81%8B.jpg.webp") ==
          "このか.jpg.webp");
    CHECK(filenameOf("attachment; filename=\"report.pdf\"") == "report.pdf");
    CHECK(filenameOf("attachment; filename=report.pdf; size=3") == "report.pdf");
    CHECK(filenameOf("attachment; filename*=UTF-8''%E3%83%86%E3%82%B9%E3%83%88.txt") == "テスト.txt");
    CHECK(filenameOf("attachment; filename*=\"UTF-8''a%20b.txt\"") == "a b.txt");
    CHECK(filenameOf(R"(attachment; filename="a\"b.txt")") == "a\"b.txt");
    CHECK(filenameOf(R"(attachment; filename="a\\b.txt\)") == "a\\b.txt");
    CHECK(filenameOf("attachment; filename=\"a;b.txt\"; size=3") == "a;b.txt");
    CHECK(filenameOf("attachment; filename*=UTF-8''a%2.txt%") == "a%2.txt%");
    CHECK(filenameOf("inline") == std::nullopt);
    CHECK(filenameOf("attachment; filename=\"\"") == std::nullopt);
    CHECK(filenameOf("attachment; filename=") == std::nullopt);
    CHECK(filenameOf("attachment; FileName=a.txt") == std::nullopt);
}

TEST_CASE("A filename* that cannot be read leaves the plain name or no name") {
    // With a language, and empty: the plain name is taken.
    CHECK(filenameOf("attachment; filename=a.txt; filename*=UTF-8'en'b.txt") == "a.txt");
    CHECK(filenameOf("attachment; filename=a.txt; filename*=UTF-8''") == "a.txt");
    // Not UTF-8: no name at all.
    CHECK(filenameOf("attachment; filename=a.txt; filename*=ISO-8859-1''%FC.txt") == std::nullopt);
}

TEST_CASE("A challenge gives its realm, for 401 and 407 only") {
    const auto realm = [](long status, std::string name, std::string value) {
        return readResponse(status, Headers{{std::move(name), std::move(value)}}).auth_realm;
    };
    CHECK(realm(401, "WWW-Authenticate", "Basic realm=\"My Files\"") == "My Files");
    CHECK(realm(401, "WWW-Authenticate", "Digest realm=files nonce=abc") == "files");
    CHECK(realm(401, "WWW-Authenticate", "Bearer") == std::nullopt);
    CHECK(realm(401, "WWW-Authenticate", "Basic realm=") == std::nullopt);
    CHECK(realm(401, "WWW-Authenticate", "Basic realm=\"open") == "open");
    CHECK(realm(407, "Proxy-Authenticate", "Basic realm=\"Proxy\"") == "Proxy");
    CHECK(realm(407, "WWW-Authenticate", "Basic realm=\"x\"") == std::nullopt);
    CHECK(realm(403, "WWW-Authenticate", "Basic realm=\"x\"") == std::nullopt);
}

TEST_CASE("A status has a text") {
    for (const auto& [status, text] : std::vector<std::pair<long, std::string_view>>{
                 {400, "HTTP 400 - Bad Request"},
                 {401, "HTTP 401 - Unauthorized"},
                 {403, "HTTP 403 - Forbidden"},
                 {404, "HTTP 404 - Not Found"},
                 {410, "HTTP 410 - Gone"},
                 {429, "HTTP 429 - Too Many Requests"},
                 {500, "HTTP 500 - Internal Server Error"},
                 {502, "HTTP 502 - Bad Gateway"},
                 {503, "HTTP 503 - Service Unavailable"},
                 {504, "HTTP 504 - Gateway Timeout"},
                 {407, "HTTP 407 - Client Error (407)"},
                 {418, "HTTP 418 - Client Error (418)"},
                 {599, "HTTP 599 - Server Error (599)"},
                 {302, "HTTP 302 - HTTP Error (302)"},
         }) {
        CHECK(statusText(status) == text);
    }
}

TEST_CASE("A Content-Range gives the first and last byte and the length") {
    const auto range = parseContentRange("bytes 100-199/200");
    REQUIRE(range);
    CHECK(range->first == 100);
    CHECK(range->last == 199);
    CHECK(range->total == 200);

    CHECK(parseContentRange("Bytes 0-0/1"));
    CHECK(parseContentRange("bytes 100-149/200")->last == 149);  // shorter than the resource
    CHECK_FALSE(parseContentRange("bytes 100-199/*")->total);
    CHECK(parseContentRange("bytes 0-18446744073709551614/18446744073709551615"));
}

TEST_CASE("A Content-Range that is malformed or contradicts itself is none") {
    for (const std::string_view value :
         {// other forms
          "", "bytes", "bytes ", "items 0-1/2", "0-1/2", "bytes=0-1/2", "bytes */200", "bytes 0-1", "bytes 0/2",
          "bytes -/", "bytes /0-1", "bytes 0-/2", "bytes -1/2", "bytes 0-1/", "bytes 0-1-2/3", "bytes 0-1/2/3",
          // signs
          "bytes +0-1/2", "bytes -0-1/2", "bytes 0-+1/2", "bytes 0--1/2", "bytes 0-1/+2", "bytes 0-1/-2",
          // blanks and other text
          "bytes  0-1/2", "bytes 0 -1/2", "bytes 0- 1/2", "bytes 0-1 /2", "bytes 0-1/ 2", "bytes 0-1/2 ",
          " bytes 0-1/2", "bytes\t0-1/2", "bytes 0x0-1/2", "bytes 0-1/2x", "bytes 0-1/**", "bytes 0-1,3-4/9",
          // numbers that contradict each other
          "bytes 2-1/5", "bytes 2-1/*", "bytes 0-5/5", "bytes 0-6/5", "bytes 0-0/0",
          // numbers that do not fit
          "bytes 18446744073709551616-18446744073709551617/*", "bytes 0-18446744073709551616/*",
          "bytes 0-1/18446744073709551616", "bytes 0-18446744073709551615/*",
          "bytes 0-18446744073709551615/18446744073709551615"}) {
        INFO(value);
        CHECK_FALSE(parseContentRange(value));
    }
}

const std::string kUrl = "http://one.example/dir/file?q=1";

Headers sent() {
    return {{"Accept", "*/*"},  {"authorization", "Basic a"},       {"Cookie", "c=1"},
            {"cookie2", "c=2"}, {"PROXY-AUTHORIZATION", "Basic p"}, {"Www-Authenticate", "Basic w"},
            {"X-Token", "t"},   {"Referer", "http://own.example/"}};
}

std::vector<std::string> names(const Headers& headers) {
    std::vector<std::string> result;
    for (const Header& header : headers) result.push_back(header.name);
    return result;
}

const std::vector<std::string> kAllNames{
        "Accept",           "authorization", "Cookie", "cookie2", "PROXY-AUTHORIZATION",
        "Www-Authenticate", "X-Token",       "Referer"};
const std::vector<std::string> kKeptNames{"Accept", "X-Token", "Referer"};

std::string refererOf(const Headers& headers) {
    for (const Header& header : headers) {
        if (header.name == "Referer") return header.value;
    }
    return {};
}

NextRequest follow(const std::string& url, const std::string& location, Headers headers = sent(), long status = 302) {
    const auto next =
            followRedirect(url, std::move(headers), status, Headers{{"Location", location}}, "http://own.example/");
    REQUIRE(next);
    REQUIRE(*next);
    return **next;
}

TEST_CASE("301, 302, 303, 307 and 308 with a Location are followed, and no other status") {
    for (const long status : {301, 302, 303, 307, 308}) {
        CHECK(follow(kUrl, "/next", sent(), status).url == "http://one.example/next");
    }
    for (const long status : {200, 201, 300, 304, 305, 306, 309, 401}) {
        const auto next = followRedirect(kUrl, sent(), status, Headers{{"Location", "/next"}}, std::nullopt);
        REQUIRE(next);
        CHECK_FALSE(*next);
    }
}

TEST_CASE("Without a Location that can be resolved there is nothing to follow") {
    for (const Headers& response :
         {Headers{}, Headers{{"Refresh", "0"}}, Headers{{"Location", "http://["}}, Headers{{"Location", "/\xff"}}}) {
        const auto next = followRedirect(kUrl, sent(), 302, response, std::nullopt);
        REQUIRE(next);
        CHECK_FALSE(*next);
    }
}

TEST_CASE("A Location is relative to the current URL, may be international and loses its fragment") {
    CHECK(follow(kUrl, "other").url == "http://one.example/dir/other");
    CHECK(follow(kUrl, "../up?x=2#part").url == "http://one.example/up?x=2");
    CHECK(follow(kUrl, "").url == kUrl);
    CHECK(follow(kUrl, "//two.example/y").url == "http://two.example/y");
    CHECK(follow(kUrl, "http://例え.テスト/ファイル").url ==
          "http://xn--r8jz45g.xn--zckzah/%E3%83%95%E3%82%A1%E3%82%A4%E3%83%AB");
    CHECK(follow(kUrl, "https://one.example/").url == "https://one.example/");
}

TEST_CASE("A redirect to a URL that is not http or https fails") {
    const auto next =
            followRedirect(kUrl, sent(), 302, Headers{{"location", "ftp://user:pw@two.example/a"}}, std::nullopt);
    REQUIRE_FALSE(next);
    CHECK(next.error().message == "redirect to a URL that is not http or https: ftp://two.example/a");
}

TEST_CASE("Credentials stay only for the same scheme, host and port") {
    for (const std::string_view location :
         {"/x", "http://one.example/x", "HTTP://ONE.EXAMPLE:80/x", "//one.example/"}) {
        INFO(location);
        CHECK(names(follow(kUrl, std::string(location)).headers) == kAllNames);
    }
    for (const std::string_view location :
         {"http://two.example/x", "http://sub.one.example/x", "http://one.example:8080/x", "https://one.example/x",
          "https://one.example:80/x", "http://one.example./x"}) {
        INFO(location);
        CHECK(names(follow(kUrl, std::string(location)).headers) == kKeptNames);
    }
    // The same port by another scheme.
    CHECK(names(follow("https://one.example:8443/a", "http://one.example:8443/b").headers) == kKeptNames);
}

TEST_CASE("A header that was removed stays away, on the other host and on the way back") {
    const NextRequest away = follow(kUrl, "http://two.example/1");
    CHECK(names(away.headers) == kKeptNames);
    const NextRequest further = follow(away.url, "/2", away.headers);
    CHECK(further.url == "http://two.example/2");
    CHECK(names(further.headers) == kKeptNames);
    const NextRequest back = follow(further.url, kUrl, further.headers);
    CHECK(back.url == kUrl);
    CHECK(names(back.headers) == kKeptNames);
}

TEST_CASE("The Referer of a redirect is the previous URL without user and fragment") {
    CHECK(refererOf(follow("http://user:pw@one.example/a?q=1", "http://two.example/b").headers) ==
          "http://one.example/a?q=1");
    CHECK(refererOf(follow("https://one.example/a", "https://two.example/b").headers) == "https://one.example/a");
    CHECK(refererOf(follow("http://one.example/a", "https://two.example/b").headers) == "http://one.example/a");
    // Also when the request had none.
    CHECK(refererOf(follow("http://one.example/a", "/b", {}).headers) == "http://one.example/a");
    // And in the place of every spelling of one.
    const NextRequest next = follow(kUrl, "/b", {{"REFERER", "x"}, {"referer", "y"}});
    CHECK(names(next.headers) == std::vector<std::string>{"Referer"});
}

TEST_CASE("From https to http the Referer is that of the first request") {
    const NextRequest first = follow("https://one.example/a", "https://one.example/b");
    CHECK(refererOf(first.headers) == "https://one.example/a");
    CHECK(refererOf(follow(first.url, "http://one.example/c", first.headers).headers) == "http://own.example/");

    const auto next = followRedirect("https://one.example/b", {{"Referer", "https://one.example/a"}}, 302,
                                     Headers{{"Location", "http://two.example/c"}}, std::nullopt);
    REQUIRE(next);
    REQUIRE(*next);
    CHECK((*next)->headers.empty());
}

}  // namespace
}  // namespace dwso
