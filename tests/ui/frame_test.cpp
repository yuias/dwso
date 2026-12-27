#include "ui/frame.h"

#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "frame_fixture.h"

namespace dwso {
namespace {

const ElementId kList{.kind = "list"};
const ElementId kMenu{.kind = "menu"};
const ElementId kRow{.kind = "row", .key = "one"};

// A row, a menu over the right half of it, and nothing elsewhere.
std::vector<Element> rowUnderMenu() {
    return {{.id = kRow, .rect = {0, 0, 100, 20}, .role = Role::ListItem, .name = "one", .tooltip = "row"},
            {.id = kMenu, .rect = {50, 0, 50, 20}, .role = Role::MenuItem, .name = "menu"}};
}

TEST_CASE("The upper of two elements that overlap is the one at a point") {
    const std::vector<Element> elements = rowUnderMenu();
    CHECK(elementAt(elements, {60, 10})->id == kMenu);
    CHECK(elementAt(elements, {40, 10})->id == kRow);
    CHECK(elementAt(elements, {40, 30}) == nullptr);
    // The tooltip of the row is hidden where the menu lies over it.
    CHECK(tooltipAt(elements, {60, 10}) == nullptr);
    CHECK(tooltipAt(elements, {40, 10})->id == kRow);
}

TEST_CASE("A click counts only on the element that was pressed") {
    const std::vector<Element> elements = rowUnderMenu();
    Pointer pointer;
    pointer.press(elements, {10, 10});
    CHECK(pointer.release(elements, {20, 10}) == kRow);
    CHECK_FALSE(pointer.pressed);

    pointer.press(elements, {10, 10});
    CHECK_FALSE(pointer.release(elements, {60, 10}));
    CHECK(pointer.hovered == kMenu);
}

TEST_CASE("While the button is down nothing but the pressed element is hovered") {
    const std::vector<Element> elements = rowUnderMenu();
    Pointer pointer;
    pointer.press(elements, {10, 10});
    pointer.move(elements, {60, 10});
    CHECK_FALSE(pointer.hovered);
    CHECK(pointer.pressed == kRow);
    pointer.move(elements, {10, 10});
    CHECK(pointer.hovered == kRow);
    pointer.cancel();
    CHECK_FALSE(pointer.pressed);

    pointer.press(elements, {10, 30});  // where there is no element
    pointer.move(elements, {10, 10});
    CHECK_FALSE(pointer.hovered);
}

TEST_CASE("A disabled element is not clicked") {
    const std::vector<Element> elements{
            {.id = kRow, .rect = {0, 0, 100, 20}, .role = Role::Button, .name = "one", .enabled = false}};
    Pointer pointer;
    pointer.press(elements, {10, 10});
    CHECK_FALSE(pointer.release(elements, {10, 10}));
}

TEST_CASE("A cut text shows its tooltip and leaves the pointer to what lies below") {
    std::vector<Element> elements = rowUnderMenu();
    elements.push_back({.id = kList, .rect = {0, 0, 30, 20}, .role = Role::Text, .name = "long", .tooltip = "long"});
    CHECK(elementAt(elements, {10, 10})->id == kRow);
    CHECK(tooltipAt(elements, {10, 10})->id == kList);
}

TEST_CASE("An element inside a clip is cut to it, and one outside is left out") {
    FrameFixture f;
    f.frame.pushClip({0, 0, 100, 50});
    f.frame.add({.id = kRow, .rect = {0, 40, 100, 20}, .role = Role::ListItem, .name = "one"});
    f.frame.add({.id = kList, .rect = {0, 60, 100, 20}, .role = Role::ListItem, .name = "two"});
    f.frame.popClip();
    REQUIRE(f.frame.elements().size() == 1);
    CHECK(f.frame.elements()[0].rect == Rect{0, 40, 100, 10});
    CHECK(f.canvas.calls.size() == 2);  // the canvas is clipped too
}

TEST_CASE("A scroll state is brought into what the content allows") {
    FrameFixture f;
    ScrollState state{.x = 50, .y = 500};
    f.frame.addScroll({.id = kList,
                       .view = {0, 0, 100, 200},
                       .content_width = 80,
                       .content_height = 300,
                       .state = &state,
                       .row = 30});
    CHECK(state.x == 0);
    CHECK(state.y == 100);
}

}  // namespace
}  // namespace dwso
