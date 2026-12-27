#include "svg.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

#include "ui/look_icons.h"

namespace dwso::look {
namespace {

using Catch::Approx;

TEST_CASE("An arc becomes cubic curves of a quarter turn at most, with the end points of the arc") {
    const auto icons = parseSprite(
            "<symbol id=\"i-half\" viewBox=\"0 0 16 16\"><path d=\"M2 8a6 6 0 0 1 12 0\"/></symbol>", "sprite.html");
    INFO((icons ? std::string() : icons.error().text()));
    REQUIRE(icons);

    const IconShape& shape = icons->at(0).shapes.at(0);
    CHECK(shape.steps == std::vector{PathStep::Move, PathStep::Cubic, PathStep::Cubic});
    REQUIRE(shape.points.size() == 7);
    CHECK(shape.points[0].x == 2);
    CHECK(shape.points[0].y == 8);
    // The turn is over the top, where the first quarter ends.
    CHECK(shape.points[3].x == Approx(8));
    CHECK(shape.points[3].y == Approx(2));
    CHECK(shape.points[6].x == 14);
    CHECK(shape.points[6].y == 8);
}

TEST_CASE("The header of the build holds the icons of the sprite, by their names") {
    CHECK(kIcons.size() == 28);
    const Icon& close_window = iconOf(IconName::CloseWindow);
    REQUIRE(close_window.paths.size() == 1);
    CHECK(close_window.paths[0].line == 1);
    CHECK(close_window.paths[0].points.size() == 4);
}

}  // namespace
}  // namespace dwso::look
