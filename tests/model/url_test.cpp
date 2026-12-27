#include "model/url.h"

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "model/config.h"

namespace dwso {
namespace {

using Urls = std::vector<std::string>;

TEST_CASE("A URL is shown with its scheme, host, port and path, and nothing that can be a secret") {
    CHECK(loggableUrl("https://user:secret@example.com/dir/a.bin") == "https://example.com/dir/a.bin");
    CHECK(loggableUrl("https://example.com:8443/a.bin?token=secret") == "https://example.com:8443/a.bin");
    CHECK(loggableUrl("https://example.com/a.bin#secret") == "https://example.com/a.bin");
    CHECK(loggableUrl("http://user:secret@[::1]:8080/x?secret#secret") == "http://[::1]:8080/x");
    CHECK(loggableUrl("https://secret@example.com/日本?key=secret") == "https://example.com/%E6%97%A5%E6%9C%AC");
}

TEST_CASE("A text that is no URL with a host is not shown at all") {
    for (const std::string_view text : {"example.com/a?token=secret", "user:secret@example.com/a", "mailto:secret",
                                        "https://user:secret@[bad/a", "https://user:secret@example.com:x/", "secret"}) {
        INFO(text);
        CHECK(loggableUrl(text) == "<invalid URL>");
    }
}

TEST_CASE("The Referer follows the policy") {
    const std::string url = "https://example.com/images/photo.jpg";
    const auto referer = [](ReferrerPolicy policy, std::string_view of) { return refererFor({.policy = policy}, of); };
    const auto custom = [&](std::string text) {
        return refererFor({.policy = ReferrerPolicy::Custom, .custom = std::move(text)}, url);
    };
    using enum ReferrerPolicy;

    CHECK(referer(None, url) == std::nullopt);
    CHECK(refererFor(Referrer{}, url) == std::nullopt);
    CHECK(referer(SameAsUrl, url) == url);
    CHECK(referer(UrlPath, url) == "https://example.com/images/");
    CHECK(referer(UrlOrigin, url) == "https://example.com/");
    CHECK(custom("https://custom.ref/page") == "https://custom.ref/page");
    CHECK(custom("") == std::nullopt);
    CHECK(referer(UrlOrigin, "https://example.com:8443/path/file.txt") == "https://example.com:8443/");
    CHECK(referer(UrlOrigin, "https://example.com:443/path/file.txt") == "https://example.com/");
    CHECK(referer(UrlOrigin, "ftp://EXAMPLE.com/a/b.txt") == "ftp://example.com/");
    CHECK(referer(UrlOrigin, "ftps://EXAMPLE.com/a/b.txt") == "ftps://example.com/");
    CHECK(referer(UrlPath, "https://example.com/file.txt") == "https://example.com/");
    CHECK(referer(UrlPath, "https://example.com") == "https://example.com/");
    CHECK(referer(UrlPath, "https://example.com/a/b?x=/y") == "https://example.com/a/");
    CHECK(referer(UrlPath, "https://user:pw@example.com/a/b") == "https://user:pw@example.com/a/");
    CHECK(referer(UrlPath, "https://user@example.com/a/b") == "https://user@example.com/a/");
    CHECK(referer(UrlOrigin, "https://user:pw@example.com/a/b") == "https://example.com/");
    CHECK(referer(UrlOrigin, "http://[::1]:8080/x") == "http://[::1]:8080/");
    CHECK(referer(UrlOrigin, "not-a-url") == std::nullopt);
    CHECK(referer(UrlPath, "not-a-url") == std::nullopt);
    CHECK(referer(UrlOrigin, "mailto:someone@example.com") == std::nullopt);
    CHECK(referer(UrlPath, "file:///x") == std::nullopt);
}

TEST_CASE("A range of numbers in a URL is expanded") {
    CHECK(expandUrl("https://foo/bar[9-11].jpg") ==
          Urls{"https://foo/bar9.jpg", "https://foo/bar10.jpg", "https://foo/bar11.jpg"});
    CHECK(expandUrl("https://foo/bar[5-5].jpg") == Urls{"https://foo/bar5.jpg"});
    CHECK(expandUrl("https://foo/bar[009-011].jpg") ==
          Urls{"https://foo/bar009.jpg", "https://foo/bar010.jpg", "https://foo/bar011.jpg"});
    CHECK(expandUrl("https://foo/bar[0001-0003].jpg") ==
          Urls{"https://foo/bar0001.jpg", "https://foo/bar0002.jpg", "https://foo/bar0003.jpg"});
    // A lone 0 is not padding.
    CHECK(expandUrl("https://foo/bar[0-1].jpg") == Urls{"https://foo/bar0.jpg", "https://foo/bar1.jpg"});
    CHECK(expandUrl("https://foo/bar.jpg") == Urls{"https://foo/bar.jpg"});
}

TEST_CASE("Brackets without two numbers are no range") {
    for (const std::string url :
         {"https://foo/bar[abc].jpg", "https://foo/[1-]", "https://foo/[-2]", "https://foo/[+1-2]",
          "https://foo/[ 1-2]", "https://foo/[1-2", "https://foo/[]", "http://[::1]/x", "https://foo/[１-２]"}) {
        CHECK(expandUrl(url) == Urls{url});
    }
    CHECK(expandUrl("https://foo/[[1-2]") == Urls{"https://foo/[1", "https://foo/[2"});
    CHECK(expandUrl("https://foo/[a]/[1-2]") == Urls{"https://foo/[a]/1", "https://foo/[a]/2"});
}

TEST_CASE("A range that ends before it starts or has more than 1000 numbers is refused") {
    CHECK(expandUrl("https://foo/bar[11-9].jpg").empty());
    CHECK(expandUrl("https://foo/[1-1000].jpg").size() == 1000);
    CHECK(expandUrl("https://foo/[1-1001].jpg").empty());
    CHECK(expandUrl("https://foo/[0-18446744073709551615]").empty());
    CHECK(expandUrl("https://foo/[18446744073709551614-18446744073709551615]") ==
          Urls{"https://foo/18446744073709551614", "https://foo/18446744073709551615"});
}

TEST_CASE("Only the first range is expanded") {
    CHECK(expandUrl("https://foo/[1-2]/[3-4]") == Urls{"https://foo/1/[3-4]", "https://foo/2/[3-4]"});
    CHECK(expandUrl("https://foo/[1-2]/[1-2]") == Urls{"https://foo/1/1", "https://foo/2/2"});
    // A number beyond 64 bits makes the first range none, and the next one is not looked for.
    const std::string url = "https://foo/[1-18446744073709551616]/[3-4]";
    CHECK(expandUrl(url) == Urls{url});
}

TEST_CASE("Only http, https, ftp and ftps URLs can be queued") {
    for (const std::string url :
         {"http://example.com/file.zip", "https://example.com/file.zip", "ftp://example.com/file.zip",
          "ftps://example.com/file.zip", "https://example.com/file.zip?download=true#section",
          "http://example.com/path/to/file?param1=value1&param2=value2"}) {
        CHECK(isDownloadUrl(url));
    }
    for (const std::string url :
         {"javascript:alert('test')", "data:text/plain,hello", "file:///etc/passwd", "mailto:user@example.com",
          "not a url", "htp://typo.com", "://missing-scheme.com", "", "http://example.com/\xff"}) {
        CHECK_FALSE(isDownloadUrl(url));
    }
}

TEST_CASE("A URL is normalised and loses its fragment") {
    const auto url = parseUrl("HTTPS://例え.テスト:443/a/./b/../ファイル 1.zip?q=1#part");
    REQUIRE(url);
    CHECK(url->href == "https://xn--r8jz45g.xn--zckzah/a/%E3%83%95%E3%82%A1%E3%82%A4%E3%83%AB%201.zip?q=1");
    CHECK(url->without_user == url->href);
    CHECK(url->scheme == "https");
    CHECK(url->host == "xn--r8jz45g.xn--zckzah");
    CHECK(url->port == 443);

    CHECK(parseUrl("http://example.com/a/b/../../../c")->href == "http://example.com/c");
    CHECK(parseUrl("http://example.com/a/%2e%2e/b")->href == "http://example.com/b");
    CHECK(parseUrl("http://example.com/#")->href == "http://example.com/");
    CHECK_FALSE(parseUrl("not a url"));
    CHECK_FALSE(parseUrl("http://"));
    CHECK_FALSE(parseUrl("http://example.com/\xff"));
}

TEST_CASE("The parts of a URL that decide where a request goes are given apart") {
    const auto port = [](std::string_view url) { return parseUrl(url)->port; };
    CHECK(port("http://h/") == 80);
    CHECK(port("http://h:80/") == 80);
    CHECK(port("http://h:443/") == 443);
    CHECK(port("https://h/") == 443);
    CHECK(port("ftp://h/") == 21);
    CHECK(port("ftps://h/") == 0);
    CHECK(port("http://h:0/") == 0);

    const auto user = parseUrl("http://user:pw@example.com:8080/a#b");
    REQUIRE(user);
    CHECK(user->href == "http://user:pw@example.com:8080/a");
    CHECK(user->without_user == "http://example.com:8080/a");
    CHECK(user->host == "example.com");
    CHECK(user->credentials == "user:pw");
    CHECK(parseUrl("http://user@h/")->credentials == "user:");
    CHECK(parseUrl("http://:pw@h/")->credentials == ":pw");
    CHECK(parseUrl("http://a%40b:c%3Ad%@h/")->credentials == "a@b:c:d%");
    CHECK(parseUrl("http://%E6%97%A5@h/")->credentials == "日:");
    CHECK(parseUrl("http://%ff@h/")->credentials.empty());
    CHECK(parseUrl("http://@h/")->credentials.empty());
    CHECK(parseUrl("http://h/")->credentials.empty());

    CHECK(parseUrl("http://[0:0:0:0:0:0:0:1]:8080/")->host == "[::1]");
    CHECK(parseUrl("http://127.1/")->host == "127.0.0.1");
}

TEST_CASE("A reference is resolved against the URL of the page") {
    const std::string base = "https://user:pw@example.com/a/b/page.html?q=1";
    const auto href = [&](std::string_view location) { return resolveUrl(base, location).value_or(ParsedUrl{}).href; };

    CHECK(href("file.zip") == "https://user:pw@example.com/a/b/file.zip");
    CHECK(href("../file.zip?v=2#x") == "https://user:pw@example.com/a/file.zip?v=2");
    CHECK(href("/file.zip") == "https://user:pw@example.com/file.zip");
    CHECK(href("//other.example/x") == "https://other.example/x");
    CHECK(href("http://other.example/x") == "http://other.example/x");
    CHECK(href("//例え.テスト/x y") == "https://xn--r8jz45g.xn--zckzah/x%20y");
    CHECK(href("") == base);
    CHECK_FALSE(resolveUrl(base, "http://["));
    CHECK_FALSE(resolveUrl(base, "\xff"));
    CHECK_FALSE(resolveUrl("not a url", "x"));
}

TEST_CASE("The URLs of a text with prose are taken without their brackets and quotes, each once and in order") {
    const std::string_view text =
            "Files: <https://example.com/a.zip> and (https://example.com/b.zip)\r\n"
            "\u3000\"https://example.com/c.zip\"\u3000https://example.com/a.zip\r\n"
            "\r\n"
            "mailto:someone@example.com\r\n"
            "https://example.com/img[1-10].jpg\r\n";

    CHECK(parseUrlText(text) == Urls{"https://example.com/a.zip", "https://example.com/b.zip",
                                     "https://example.com/c.zip", "https://example.com/img[1-10].jpg"});
}

TEST_CASE("A text with more URLs than one registration takes gives one more than that") {
    std::string text;
    for (size_t i = 0; i < 1200; ++i) text += std::format("https://example.com/{}\n", i);

    const Urls urls = parseUrlText(text);

    REQUIRE(urls.size() == 1001);
    CHECK(urls.back() == "https://example.com/1000");
}

TEST_CASE("The URL of an Internet Shortcut is that of its own section") {
    const std::string_view content =
            "[{000214A0-0000-0000-C000-000000000046}]\r\n"
            "URL=https://example.com/other\r\n"
            "[InternetShortcut]\r\n"
            "IconIndex=0\r\n"
            " url = https://example.com/file.zip \r\n";

    CHECK(parseInternetShortcut(content) == "https://example.com/file.zip");
}

}  // namespace
}  // namespace dwso
