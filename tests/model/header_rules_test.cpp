#include "model/header_rules.h"

#include <catch2/catch_test_macros.hpp>
#include <string_view>

namespace dwso {
namespace {

TEST_CASE("The names of credentials are recognised without regard to case") {
    for (const std::string_view name : {"AUTHORIZATION", "cookie", "Set-Cookie", "Proxy-Authorization", "X-Auth-Token",
                                        "x-api-key", "Client-Secret", "X-Auth-User"}) {
        INFO(name);
        CHECK(isSensitiveHeader(name));
    }
}

// "Referer" must not be caught by any of the parts, in particular not by "key" or "auth".
TEST_CASE("The names of common headers are not those of credentials") {
    for (const std::string_view name : {"Referer", "Referrer", "User-Agent", "Accept", "Range", "Keep-Alive"}) {
        INFO(name);
        CHECK_FALSE(isSensitiveHeader(name));
    }
}

TEST_CASE("Only the value of a credential is hidden") {
    CHECK(shownHeaderValue("Cookie", "sid=abc") == "<redacted>");
    CHECK(shownHeaderValue("Referer", "https://example.com") == "https://example.com");
}

TEST_CASE("A header name is a token and a value has no control characters") {
    CHECK(isHeaderName("X-Custom_1.a"));
    CHECK_FALSE(isHeaderName(""));
    CHECK_FALSE(isHeaderName("a b"));
    CHECK_FALSE(isHeaderName("a:"));
    CHECK_FALSE(isHeaderName("名前"));
    CHECK(isHeaderValue("a\tb; 名前"));
    CHECK(isHeaderValue(""));
    CHECK_FALSE(isHeaderValue("a\r\nX: y"));
    CHECK_FALSE(isHeaderValue("a\x7F"));
}

}  // namespace
}  // namespace dwso
