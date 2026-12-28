#include "engine/proxy.h"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "model/proxy_sources.h"

namespace dwso {
namespace {

std::string proxyFor(const ProxySources& sources, std::string_view url) { return ProxyRules(sources).proxyFor(url); }

// Whether a URL of the host is asked directly although there is a proxy for it.
bool bypassed(const std::string& no, const std::string& host) {
    return proxyFor({.all = "http://proxy.local:8", .no = no}, "http://" + host + "/").empty();
}

TEST_CASE("ALL_PROXY is for both schemes, and the proxy of one scheme comes before it") {
    CHECK(proxyFor({.all = "http://om.nom"}, "http://example.com") == "http://om.nom:80");
    CHECK(proxyFor({.all = "http://om.nom"}, "https://example.com") == "http://om.nom:80");
    const ProxySources both{.all = "http://no.pe", .http = "http://y.ep"};
    CHECK(proxyFor(both, "http://example.com") == "http://y.ep:80");
    CHECK(proxyFor(both, "https://example.com") == "http://no.pe:80");
    CHECK(proxyFor({}, "http://example.com").empty());
    CHECK(proxyFor({.all = "http://om.nom"}, "ftp://example.com").empty());
    CHECK(proxyFor({.all = "http://om.nom"}, "not a url").empty());
}

TEST_CASE("A proxy without a scheme is one of http, and the port is always written") {
    const ProxySources sources{.http = "127.0.0.1:8887", .https = "y.ep"};
    CHECK(proxyFor(sources, "https://example.local") == "http://y.ep:80");
    CHECK(proxyFor(sources, "http://example.local") == "http://127.0.0.1:8887");

    const auto written = [](std::string value) { return proxyFor({.all = std::move(value)}, "http://h/"); };
    CHECK(written("https://p") == "https://p:443");
    CHECK(written("HTTP://p:3128/") == "http://p:3128");
    CHECK(written("http://p:3128/path?query#part") == "http://p:3128");
    CHECK(written("p:") == "http://p:80");
    CHECK(written("p:port") == "http://p:80");
    CHECK(written("p:65536") == "http://p:80");
    CHECK(written("[::1]") == "http://[::1]:80");
    CHECK(written("http://[::1]:8080") == "http://[::1]:8080");
    CHECK(written("socks5://p") == "socks5://p:1080");
    CHECK(written("socks5h://user:pw@p:9") == "socks5h://user:pw@p:9");
}

TEST_CASE("The user and the password of a proxy are kept") {
    const auto written = [](std::string value) { return proxyFor({.all = std::move(value)}, "https://example.local"); };
    CHECK(written("http://Aladdin:opensesame@y.ep") == "http://Aladdin:opensesame@y.ep:80");
    CHECK(written("http://Aladdin@y.ep") == "http://Aladdin@y.ep:80");
    CHECK(written("Aladdin:opensesame@y.ep") == "http://Aladdin:opensesame@y.ep:80");
    CHECK(written("a%40b:c%3Ad@y.ep:1") == "http://a%40b:c%3Ad@y.ep:1");
}

TEST_CASE("A setting that is no proxy gives none") {
    for (const std::string value : {"", "ftp://p", "SOCKS5://p", "p/path", "/p", "p p", "http://", "http://p /",
                                    "a:b:c", "user@", "[::1", "p%20", "日本"}) {
        INFO(value);
        CHECK(proxyFor({.all = value}, "http://h/").empty());
    }
}

TEST_CASE("A domain of NO_PROXY covers itself and its subdomains, with or without a leading dot") {
    const std::string no = ".foo.bar,bar.foo";
    for (const std::string host : {"foo.bar", "FOO.BAR", "Foo.Bar", "www.foo.bar", "WWW.FOO.BAR", "Www.Foo.Bar",
                                   "bar.foo", "Bar.foo", "www.bar.foo", "WWW.BAR.FOO"}) {
        INFO(host);
        CHECK(bypassed(no, host));
    }
    CHECK_FALSE(bypassed(no, "notfoo.bar"));
    CHECK_FALSE(bypassed(no, "notbar.foo"));
    CHECK_FALSE(bypassed(no, "foo"));
}

TEST_CASE("The star of NO_PROXY covers every name, and no address") {
    CHECK(bypassed("*", "any.where"));
    CHECK_FALSE(bypassed("*", "127.0.0.1"));
    CHECK_FALSE(bypassed("*", "[::1]"));
}

TEST_CASE("NO_PROXY has addresses and networks") {
    const std::string no = ".foo.bar, bar.baz,10.42.1.1/24,::1,10.124.7.8,2001::/17";
    for (const std::string host : {"other.example", "notfoo.bar", "notbar.baz", "10.43.1.1", "10.124.7.7",
                                   "[ffff:db8:a0b:12f0::1]", "[2005:db8:a0b:12f0::1]", "10.42.2.1"}) {
        INFO(host);
        CHECK_FALSE(bypassed(no, host));
    }
    for (const std::string host : {"hello.foo.bar", "bar.baz", "foo.bar.baz", "foo.bar", "10.42.1.100", "[::1]",
                                   "[2001:db8:a0b:12f0::1]", "10.124.7.8"}) {
        INFO(host);
        CHECK(bypassed(no, host));
    }
}

TEST_CASE("Only the usual forms of an address are read in NO_PROXY") {
    CHECK(bypassed("010.0.0.0/8", "10.1.2.3"));
    CHECK_FALSE(bypassed("010.0.0.1", "10.0.0.1"));
    CHECK(bypassed("0.0.0.0/0", "10.0.0.1"));
    CHECK_FALSE(bypassed("0.0.0.0/0", "[::1]"));
    CHECK(bypassed("::/0", "[::1]"));
    CHECK(bypassed("10.0.0.0/31", "10.0.0.1"));
    CHECK_FALSE(bypassed("10.0.0.0/31", "10.0.0.2"));
    for (const std::string no : {"10.0.0.1/33", "10.0.0.1/008", "10.0.0.1/", "10.0.1", "[::1]", "::1/129", "::1%1"}) {
        INFO(no);
        CHECK_FALSE(bypassed(no, "10.0.0.1"));
        CHECK_FALSE(bypassed(no, "[::1]"));
    }
}

ProxySources system(std::string server, std::string bypass = {}) {
    return {.system_server = std::move(server), .system_bypass = std::move(bypass), .system_enabled = true};
}

TEST_CASE("The proxy of Windows fills what the environment leaves open, and comes before ALL_PROXY") {
    ProxySources sources = system("win:1");
    CHECK(proxyFor(sources, "http://h/") == "http://win:1");
    CHECK(proxyFor(sources, "https://h/") == "http://win:1");

    sources.all = "all:2";
    CHECK(proxyFor(sources, "http://h/") == "http://win:1");
    CHECK(proxyFor(sources, "https://h/") == "http://win:1");

    sources.http = "env:3";
    CHECK(proxyFor(sources, "http://h/") == "http://env:3");
    CHECK(proxyFor(sources, "https://h/") == "http://win:1");

    sources.https = "env:4";
    CHECK(proxyFor(sources, "https://h/") == "http://env:4");

    sources.system_server.clear();
    sources.http.clear();
    CHECK(proxyFor(sources, "http://h/") == "http://all:2");
}

TEST_CASE("The settings of Windows are ignored while ProxyEnable is 0") {
    ProxySources sources = system("win:1", "h");
    sources.system_enabled = false;
    CHECK(proxyFor(sources, "http://h/").empty());
    sources.all = "all:2";
    CHECK(proxyFor(sources, "http://h/") == "http://all:2");
}

TEST_CASE("The override list of Windows is the NO_PROXY of a system that has none") {
    const ProxySources sources = system("win:1", "127.*; 10.*.*.*; 192.168.*; 192.168.1.*; *.example.com; plain.test");
    const auto direct = [&](const ProxySources& of, const std::string& host) {
        return proxyFor(of, "http://" + host + "/").empty();
    };
    for (const std::string host :
         {"127.0.0.1", "10.12.34.56", "192.168.42.1", "192.168.1.42", "www.example.com", "example.com", "plain.test"}) {
        INFO(host);
        CHECK(direct(sources, host));
    }
    CHECK_FALSE(direct(sources, "128.0.0.1"));
    CHECK_FALSE(direct(sources, "192.169.42.1"));
    CHECK_FALSE(direct(system("win:1", "192.168.1.*"), "192.168.2.42"));

    ProxySources with_environment = sources;
    with_environment.no = "other.test";
    CHECK(direct(with_environment, "other.test"));
    CHECK_FALSE(direct(with_environment, "plain.test"));
}

TEST_CASE("Each protocol takes the proxy of its own entry in the settings of Windows") {
    const ProxySources sources = system("http=a:1;HTTPS=b:2");
    CHECK(proxyFor(sources, "http://h/") == "http://a:1");
    CHECK(proxyFor(sources, "https://h/") == "http://b:2");
}

TEST_CASE("An entry for one protocol does not serve another, which is left to ALL_PROXY") {
    ProxySources sources = system("ftp=f:1;socks=s:2;http=a:3");
    CHECK(proxyFor(sources, "https://h/").empty());
    sources.all = "all:4";
    CHECK(proxyFor(sources, "https://h/") == "http://all:4");
}

TEST_CASE("An entry without a protocol serves the protocols that have no entry of their own") {
    const ProxySources sources = system("other:1;http=a:2");
    CHECK(proxyFor(sources, "http://h/") == "http://a:2");
    CHECK(proxyFor(sources, "https://h/") == "http://other:1");
}

TEST_CASE("White space separates the entries of the proxy of Windows too") {
    CHECK(proxyFor(system("http=a:1 https=b:2"), "https://h/") == "http://b:2");
}

TEST_CASE("A scheme inside an entry is that of the proxy") {
    CHECK(proxyFor(system("http=a:1;https=https://b:2"), "https://h/") == "https://b:2");
}

// With one colon or none, the whole text is the name of a host that no resolver finds.
TEST_CASE("A SOCKS entry alone is taken as the name of a proxy") {
    CHECK(proxyFor(system("socks=127.0.0.1:1"), "https://h/") == "http://socks=127.0.0.1:1");
}

TEST_CASE("<local> of Windows covers the names without a dot, and no address") {
    const ProxySources sources = system("win:1", "<local>");
    CHECK(proxyFor(sources, "http://intranet/").empty());
    CHECK(proxyFor(sources, "http://example.com/") == "http://win:1");
    CHECK(proxyFor(sources, "http://[::1]/") == "http://win:1");
}

TEST_CASE("<local> of Windows does not count when NO_PROXY is set") {
    ProxySources sources = system("win:1", "<local>");
    sources.no = "other.test";
    CHECK(proxyFor(sources, "http://intranet/") == "http://win:1");
}

TEST_CASE("White space separates the entries of the override list of Windows too") {
    CHECK(proxyFor(system("win:1", "a.test b.test"), "http://b.test/").empty());
}

}  // namespace
}  // namespace dwso
