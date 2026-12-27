#include "platform/windows/proxy_settings.h"

#include <windows.h>

#include <catch2/catch_test_macros.hpp>

namespace dwso {
namespace {

// The tests read no key that exists, so that they neither show nor depend on the settings of the user.
constexpr const wchar_t* kNoKey = L"Software\\dwso-test\\no-such-key";

TEST_CASE("The proxy variables of the environment are read") {
    REQUIRE(SetEnvironmentVariableW(L"all_proxy", L"all:1"));
    REQUIRE(SetEnvironmentVariableW(L"HTTP_PROXY", L"http://ユーザー@host:2"));
    REQUIRE(SetEnvironmentVariableW(L"https_Proxy", L""));
    REQUIRE(SetEnvironmentVariableW(L"NO_PROXY", nullptr));

    const ProxySources sources = readProxySources(kNoKey);

    CHECK(sources.all == "all:1");
    CHECK(sources.http == "http://ユーザー@host:2");
    CHECK(sources.https.empty());
    CHECK(sources.no.empty());
}

TEST_CASE("A registry key that does not exist gives no system proxy") {
    const ProxySources sources = readProxySources(kNoKey);

    CHECK_FALSE(sources.system_enabled);
    CHECK(sources.system_server.empty());
    CHECK(sources.system_bypass.empty());
}

}  // namespace
}  // namespace dwso
