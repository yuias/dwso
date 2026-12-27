#include "session/publish_rule.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <optional>

namespace dwso {
namespace {

using namespace std::chrono_literals;

const TimePoint kBuilt{std::chrono::hours(1)};  // when the last build ended

TEST_CASE("a new focus is built at once") {
    const PublishState state{.dirty = true, .urgent = true, .last_end = kBuilt};
    CHECK(nextBuild(state, kBuilt + 100ms) == kBuilt + 100ms);
}

TEST_CASE("a change soon after a build waits for the gap") {
    const PublishState state{.dirty = true, .last_end = kBuilt};
    CHECK(nextBuild(state, kBuilt + 100ms) == kBuilt + 250ms);
}

TEST_CASE("a running download is built again without a change") {
    const PublishState state{.dirty = false, .active = true, .last_end = kBuilt};
    CHECK(nextBuild(state, kBuilt + 100ms) == kBuilt + 1s);
}

TEST_CASE("without a change and without a run nothing is due") {
    const PublishState state{.dirty = false, .last_end = kBuilt};
    CHECK(nextBuild(state, kBuilt + 100ms) == std::nullopt);
}

}  // namespace
}  // namespace dwso
