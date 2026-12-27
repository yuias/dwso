#include "shell/windows/title_bar.h"

#include <catch2/catch_test_macros.hpp>

#include <optional>

namespace dwso {
namespace {

// A bar of 800 by 40 with its icon, one item and the three buttons of 46.
TitleZones zones() {
    return {.bar = {.x = 0, .y = 0, .width = 800, .height = 40},
            .icon = {.x = 6, .y = 0, .width = 36, .height = 40},
            .buttons = {Rect{662, 0, 46, 40}, Rect{708, 0, 46, 40}, Rect{754, 0, 46, 40}},
            .items = {Rect{50, 6, 40, 28}}};
}

bool equals(const RECT& rect, LONG left, LONG top, LONG right, LONG bottom) {
    return rect.left == left && rect.top == top && rect.right == right && rect.bottom == bottom;
}

TEST_CASE("The bar beside its parts moves the window") {
    CHECK(hitTest(zones(), {300, 20}, 8, false) == TitlePart::Caption);
}

TEST_CASE("An item of the bar belongs to the screen") {
    CHECK(hitTest(zones(), {60, 20}, 8, false) == TitlePart::Client);
}

TEST_CASE("The icon opens the system menu") { CHECK(hitTest(zones(), {20, 20}, 8, false) == TitlePart::Icon); }

TEST_CASE("The maximise button is told to Windows as such") {
    CHECK(hitTest(zones(), {730, 20}, 8, false) == TitlePart::Maximise);
}

TEST_CASE("The upper edge resizes, also above a button") {
    CHECK(hitTest(zones(), {730, 7}, 8, false) == TitlePart::TopEdge);
}

TEST_CASE("Below the bar the screen handles the pointer") {
    CHECK(hitTest(zones(), {300, 40}, 8, false) == TitlePart::Client);
}

TEST_CASE("With a menu open the bar does not move the window") {
    CHECK(hitTest(zones(), {300, 20}, 8, true) == TitlePart::Client);
}

TEST_CASE("The caption goes to the client area and the other borders stay") {
    const RECT client = clientRect({100, 200, 916, 800}, {108, 231, 908, 792}, false, 8, std::nullopt);
    CHECK(equals(client, 108, 200, 908, 792));
}

TEST_CASE("A maximised window leaves its border and a strip for a hidden taskbar") {
    const RECT client = clientRect({-8, -8, 1928, 1088}, {0, 23, 1920, 1080}, true, 8, Edge::Bottom);
    CHECK(equals(client, 0, 0, 1920, 1078));
}

TEST_CASE("A saved size that is larger than the monitor gets 90 % of the work area") {
    // 1920 by 1080 at 150 % is 1280 by 720.
    const SIZE size = initialSize(SIZE{.cx = 2000, .cy = 1500}, {.cx = 1920, .cy = 1080}, 144);
    CHECK(size.cx == 1152);
    CHECK(size.cy == 648);
}

TEST_CASE("Without a saved size the window has that of the design") {
    const SIZE size = initialSize(std::nullopt, {.cx = 2560, .cy = 1400}, 96);
    CHECK(size.cx == 1120);
    CHECK(size.cy == 700);
}

TEST_CASE("On a small monitor the window keeps its smallest size") {
    const SIZE size = initialSize(std::nullopt, {.cx = 1024, .cy = 720}, 144);
    CHECK(size.cx == 720);
    CHECK(size.cy == 512);
}

}  // namespace
}  // namespace dwso
