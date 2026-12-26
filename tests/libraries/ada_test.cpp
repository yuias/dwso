#include <ada.h>

#include <catch2/catch_test_macros.hpp>

TEST_CASE("Ada normalises a URL with an international host name") {
    const auto url = ada::parse<ada::url_aggregator>("HTTPS://例え.テスト:443/a/./b/../ファイル.zip");
    REQUIRE(url);

    CHECK(url->get_hostname() == "xn--r8jz45g.xn--zckzah");
    CHECK(url->get_href() == "https://xn--r8jz45g.xn--zckzah/a/%E3%83%95%E3%82%A1%E3%82%A4%E3%83%AB.zip");
}

TEST_CASE("Ada resolves a relative URL against a base") {
    const auto base = ada::parse<ada::url_aggregator>("https://example.com/a/b/page.html?q=1");
    REQUIRE(base);

    const auto url = ada::parse<ada::url_aggregator>("../file.zip?v=2", &*base);

    REQUIRE(url);
    CHECK(url->get_href() == "https://example.com/a/file.zip?v=2");
}
