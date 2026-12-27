#include "ui/scroll.h"

#include <catch2/catch_test_macros.hpp>

#include <vector>

namespace dwso {
namespace {

// A list of 200 rows of 30, seen 300 high, in a window of 500.
struct List {
    ScrollState state;
    ScrollArea area{.id = {.kind = "list", .key = "default"},
                    .view = {100, 50, 500, 300},
                    .content_width = 800,
                    .content_height = 6000,
                    .state = &state,
                    .row = 30};
};

TEST_CASE("One notch of the wheel moves by three rows") {
    List list;
    const std::vector<ScrollArea> areas{list.area};
    CHECK(scrollByWheel(areas, {200, 100}, 0, -1));
    CHECK(list.state.y == 90);
    CHECK(scrollByWheel(areas, {200, 100}, 1, 0));
    CHECK(list.state.x == 90);
    CHECK(scrollByWheel(areas, {200, 100}, 0, 1, 1));  // Windows set one row
    CHECK(list.state.y == 60);
}

TEST_CASE("A notch moves no further than what is seen") {
    List list;
    const std::vector<ScrollArea> areas{list.area};
    scrollByWheel(areas, {200, 100}, 0, -1, 10000);  // Windows set a page
    CHECK(list.state.y == 300);
}

TEST_CASE("The wheel moves the upmost area under the pointer") {
    List below;
    List above;
    above.area.view = {100, 50, 100, 100};
    const std::vector<ScrollArea> areas{below.area, above.area};
    scrollByWheel(areas, {150, 100}, 0, -1);
    CHECK(above.state.y == 90);
    CHECK(below.state.y == 0);
    CHECK_FALSE(scrollByWheel(areas, {10, 10}, 0, -1));
}

TEST_CASE("The thumb of a long content is not shorter than 24") {
    List list;
    list.area.content_width = 500;
    const ScrollBar bar = scrollBar(list.area, ScrollAxis::Y, 10).value();
    CHECK(bar.track == Rect{590, 50, 10, 300});
    // 300 of 6000 would be 15.
    CHECK(bar.thumb == Rect{590, 50, 10, 24});
    list.state.y = 5700;
    CHECK(scrollBar(list.area, ScrollAxis::Y, 10).value().thumb == Rect{590, 326, 10, 24});
    CHECK_FALSE(scrollBar(list.area, ScrollAxis::X, 10));
}

TEST_CASE("Where both bars are shown neither takes the corner") {
    List list;
    CHECK(scrollBar(list.area, ScrollAxis::Y, 10).value().track == Rect{590, 50, 10, 290});
    CHECK(scrollBar(list.area, ScrollAxis::X, 10).value().track == Rect{100, 340, 490, 10});
}

TEST_CASE("A press beside the thumb moves by what is seen") {
    List list;
    list.state.y = 3000;
    pageScroll(list.area, ScrollAxis::Y, {595, 340}, 10);
    CHECK(list.state.y == 3300);
    pageScroll(list.area, ScrollAxis::Y, {595, 52}, 10);
    CHECK(list.state.y == 3000);
}

TEST_CASE("A thumb that is dragged to the end of its track shows the end of the content") {
    List list;
    dragThumb(list.area, ScrollAxis::Y, 1000, 10);
    CHECK(list.state.y == 5700);
    dragThumb(list.area, ScrollAxis::Y, 50, 10);
    CHECK(list.state.y == 0);
}

TEST_CASE("The id of a bar gives its area and axis again") {
    List list;
    const std::vector<ScrollArea> areas{list.area};
    const std::optional<ScrollBarOf> found = scrollOfBar(areas, scrollBarId(list.area, ScrollAxis::X));
    REQUIRE(found);
    CHECK(found->area == &areas[0]);
    CHECK(found->axis == ScrollAxis::X);
    CHECK_FALSE(scrollOfBar(areas, {.kind = "row", .key = "default"}));
}

}  // namespace
}  // namespace dwso
