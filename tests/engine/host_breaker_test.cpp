#include "engine/host_breaker.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>

#include "engine/url.h"

namespace dwso {
namespace {

using namespace std::chrono_literals;

const std::string kHost = "example.com";

struct Clock {
    HostBreaker::Time now{1000h};
};

void fail(HostBreaker& breaker, const Clock& clock, int times, const std::string& host = kHost) {
    for (int i = 0; i < times; ++i) breaker.failure(host, clock.now);
}

TEST_CASE("A host is paused after five failures in a row, and no other host with it") {
    HostBreaker breaker;
    Clock clock;
    CHECK(breaker.admit(kHost, clock.now) == Admission::Free);
    fail(breaker, clock, 4);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Free);
    fail(breaker, clock, 1);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);
    CHECK(breaker.admit("other.example", clock.now) == Admission::Free);
}

TEST_CASE("A success starts the count again") {
    HostBreaker breaker;
    Clock clock;
    fail(breaker, clock, 4);
    breaker.success(kHost, clock.now);
    fail(breaker, clock, 4);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Free);
    fail(breaker, clock, 1);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);
}

TEST_CASE("The host of a URL is what is paused") {
    CHECK(parseUrl("https://example.com/path")->host == "example.com");
    CHECK(parseUrl("http://sub.example.com:8080/path")->host == "sub.example.com");
    CHECK_FALSE(parseUrl("not-a-url"));
}

TEST_CASE("After 60 s one download is let through, and its success ends the pause") {
    HostBreaker breaker;
    Clock clock;
    fail(breaker, clock, 5);
    clock.now += 59s;
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);
    clock.now += 1s;
    CHECK(breaker.admit(kHost, clock.now) == Admission::Trial);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);
    clock.now += 1h;
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);

    breaker.success(kHost, clock.now);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Free);
}

TEST_CASE("A trial that is given back lets the next download try") {
    HostBreaker breaker;
    Clock clock;
    fail(breaker, clock, 5);
    clock.now += 60s;
    CHECK(breaker.admit(kHost, clock.now) == Admission::Trial);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);

    breaker.giveBack(kHost);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Trial);

    // Of a host that is not paused, and of an unknown one, nothing changes.
    breaker.giveBack("other.example");
    CHECK(breaker.admit("other.example", clock.now) == Admission::Free);
    fail(breaker, clock, 1, "third.example");
    breaker.giveBack("third.example");
    CHECK(breaker.admit("third.example", clock.now) == Admission::Free);
}

TEST_CASE("A trial that fails pauses the host for another 60 s") {
    HostBreaker breaker;
    Clock clock;
    fail(breaker, clock, 5);
    clock.now += 90s;
    CHECK(breaker.admit(kHost, clock.now) == Admission::Trial);

    fail(breaker, clock, 1);
    clock.now += 59s;
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);
    clock.now += 1s;
    CHECK(breaker.admit(kHost, clock.now) == Admission::Trial);
}

TEST_CASE("A failure of a paused host does not make the pause longer") {
    HostBreaker breaker;
    Clock clock;
    fail(breaker, clock, 5);
    clock.now += 30s;
    fail(breaker, clock, 1);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);
    clock.now += 30s;
    CHECK(breaker.admit(kHost, clock.now) == Admission::Trial);
}

TEST_CASE("The first failure more than 300 s after the last success starts the row again") {
    HostBreaker breaker;
    Clock clock;
    const std::string late = "late.example";
    breaker.success(kHost, clock.now);
    breaker.success(late, clock.now);
    fail(breaker, clock, 4);
    fail(breaker, clock, 4, late);

    // At 300 s the count is kept.
    clock.now += 300s;
    fail(breaker, clock, 1);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);

    // Later, the failures of before do not count: it takes five from here.
    clock.now += 1s;
    fail(breaker, clock, 4, late);
    CHECK(breaker.admit(late, clock.now) == Admission::Free);
    fail(breaker, clock, 1, late);
    CHECK(breaker.admit(late, clock.now) == Admission::Refused);
}

TEST_CASE("Failures that all come more than 300 s after a success pause the host at the fifth") {
    HostBreaker breaker;
    Clock clock;
    breaker.success(kHost, clock.now);
    for (int i = 0; i < 4; ++i) {
        clock.now += 301s;
        fail(breaker, clock, 1);
        CHECK(breaker.admit(kHost, clock.now) == Admission::Free);
    }
    clock.now += 1h;
    fail(breaker, clock, 1);
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);
}

TEST_CASE("Without any success the failures add up however far apart they are") {
    HostBreaker breaker;
    Clock clock;
    for (int i = 0; i < 5; ++i) {
        fail(breaker, clock, 1);
        clock.now += 1h;
    }
    clock.now -= 1h;
    CHECK(breaker.admit(kHost, clock.now) == Admission::Refused);
}

TEST_CASE("The delay before a retry doubles with each failure, at most 16 times") {
    CHECK(retryDelaySeconds(5, 1) == 5);
    CHECK(retryDelaySeconds(5, 2) == 10);
    CHECK(retryDelaySeconds(5, 3) == 20);
    CHECK(retryDelaySeconds(5, 17) == 5 * 65536);
    CHECK(retryDelaySeconds(5, 18) == 5 * 65536);
    CHECK(retryDelaySeconds(5, 71) == 5 * 65536);
    CHECK(retryDelaySeconds(5, 0) == 5);
    CHECK(retryDelaySeconds(0, 71) == 0);

    constexpr uint64_t kMost = std::numeric_limits<uint64_t>::max();
    for (const uint32_t failures : {1U, 2U, 3U, 17U, 18U, 71U}) CHECK(retryDelaySeconds(kMost, failures) == kMost);
    CHECK(retryDelaySeconds(kMost >> 16, 17) == (kMost >> 16) << 16);
    CHECK(retryDelaySeconds((kMost >> 16) + 1, 17) == kMost);
}

}  // namespace
}  // namespace dwso
