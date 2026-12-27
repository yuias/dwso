#include "ui/text_cache.h"

#include <catch2/catch_test_macros.hpp>

#include "fakes.h"

namespace dwso {
namespace {

TEST_CASE("A text that is asked for again is not shaped again") {
    FakeTextSystem system;
    TextCache cache(system);
    const TextLayout& first = cache.get("name", {});
    cache.endFrame();
    CHECK(&cache.get("name", {}) == &first);
    CHECK(system.layouts == 1);
}

TEST_CASE("The style and the limit of a text are part of what it is") {
    FakeTextSystem system;
    TextCache cache(system);
    cache.get("name", {});
    cache.get("name", {.strong = true});
    cache.get("name", {}, {.kind = TextLimit::Kind::Ellipsis, .width = 20});
    cache.get("name", {}, {.kind = TextLimit::Kind::Ellipsis, .width = 30});
    CHECK(system.layouts == 4);
}

TEST_CASE("A layout is dropped after a frame that did not ask for it") {
    FakeTextSystem system;
    TextCache cache(system);
    cache.get("name", {});
    cache.endFrame();
    cache.endFrame();
    cache.get("name", {});
    CHECK(system.layouts == 2);
}

TEST_CASE("Clearing drops every layout") {
    FakeTextSystem system;
    TextCache cache(system);
    cache.get("name", {});
    cache.clear();
    cache.get("name", {});
    CHECK(system.layouts == 2);
}

}  // namespace
}  // namespace dwso
