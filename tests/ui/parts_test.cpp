#include "ui/parts.h"

#include <catch2/catch_test_macros.hpp>

#include "frame_fixture.h"

namespace dwso {
namespace {

const ElementId kId{.kind = "part"};

TEST_CASE("A disabled icon button is faint, shows no hover and keeps its name") {
    FrameFixture f;
    f.pointer.hovered = kId;
    parts::iconButton(f.frame, kId, {0, 0, 36, 36}, IconName::Delete, "Delete", false);
    CHECK(f.callsOf(DrawCall::Type::Fill).empty());
    const DrawCall icon = f.callsOf(DrawCall::Type::Icon).at(0);
    CHECK(icon.color == f.look.palette.faint);
    CHECK(icon.rect == Rect{10, 10, 16, 16});
    REQUIRE(f.frame.elements().size() == 1);
    CHECK_FALSE(f.frame.elements()[0].enabled);
    CHECK(f.frame.elements()[0].name == "Delete");
    CHECK(f.frame.elements()[0].tooltip == "Delete");
}

TEST_CASE("The ring of a primary button lies outside it, and of another one inside") {
    FrameFixture f;
    const auto ringOf = [&f](bool primary) {
        f.canvas.calls.clear();
        f.frame.ring = kId;
        parts::textButton(f.frame, kId, {10, 10, 80, 32}, "OK", primary);
        const std::vector<DrawCall> strokes = f.callsOf(DrawCall::Type::Stroke);
        return strokes.back();
    };
    CHECK(ringOf(true).rect == Rect{7, 7, 86, 38});
    CHECK(ringOf(false).rect == Rect{10, 10, 80, 32});
    CHECK(ringOf(false).color == f.look.palette.accent);
}

TEST_CASE("A cut text has its whole as a tooltip, and one that fits has none") {
    FrameFixture f;
    parts::tippedText(f.frame, kId, "name", f.look.body, f.look.palette.text, {10, 20, 100, 30});
    CHECK(f.frame.elements().empty());
    CHECK(f.canvas.calls.at(0).rect == Rect{10, 27, 0, 0});

    parts::tippedText(f.frame, kId, "a long file name", f.look.body, f.look.palette.text, {10, 20, 100, 30},
                      parts::Align::End);
    REQUIRE(f.frame.elements().size() == 1);
    CHECK(f.frame.elements()[0].role == Role::Text);
    CHECK(f.frame.elements()[0].tooltip == "a long file name");
    CHECK(f.frame.elements()[0].rect == Rect{10, 27, 100, 16});
}

TEST_CASE("A selected row has the selected fill and a bar at its start") {
    FrameFixture f;
    f.pointer.hovered = kId;
    parts::rowBackground(f.frame, {0, 30, 200, 30}, kId, true);
    CHECK(f.canvas.calls ==
          std::vector<DrawCall>{
                  {.type = DrawCall::Type::Fill, .rect = {0, 30, 200, 30}, .color = f.look.palette.selected},
                  {.type = DrawCall::Type::Fill, .rect = {0, 30, 3, 30}, .color = f.look.palette.accent}});
}

TEST_CASE("The bar of a download fills the share that is done") {
    FrameFixture f;
    parts::progressBar(f.frame, {0, 0, 80, 10}, 0.25F, false);
    const std::vector<DrawCall> fills = f.callsOf(DrawCall::Type::Fill);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].color == f.look.palette.progress_track);
    CHECK(fills[1].rect == Rect{0, 0, 20, 10});
    CHECK(fills[1].color == f.look.palette.accent);
}

TEST_CASE("A splitter is wider to the pointer than its line and marks it under the pointer") {
    FrameFixture f;
    f.pointer.hovered = kId;
    parts::splitter(f.frame, kId, {216, 88, 1, 500}, "Tree width");
    REQUIRE(f.frame.elements().size() == 1);
    CHECK(f.frame.elements()[0].rect == Rect{214, 88, 5, 500});
    CHECK(f.frame.elements()[0].cursor == CursorKind::ResizeHorizontal);
    CHECK(f.callsOf(DrawCall::Type::Fill).at(0).rect == Rect{215.5F, 88, 2, 500});
}

TEST_CASE("A content that does not fit has a bar that the pointer finds") {
    FrameFixture f;
    ScrollState state;
    const ScrollArea area{.id = {.kind = "tree"},
                          .view = {0, 0, 200, 100},
                          .content_width = 200,
                          .content_height = 400,
                          .state = &state,
                          .row = 30};
    parts::scrollBars(f.frame, area);
    REQUIRE(f.frame.elements().size() == 1);
    CHECK(f.frame.elements()[0].rect == Rect{190, 0, 10, 100});
    CHECK(f.frame.elements()[0].id == scrollBarId(area, ScrollAxis::Y));
    // The thumb is as wide as the bar, with the small radius.
    CHECK(f.callsOf(DrawCall::Type::Fill) == std::vector<DrawCall>{{.type = DrawCall::Type::Fill,
                                                                    .rect = {190, 0, 10, 25},
                                                                    .color = f.look.palette.scrollbar,
                                                                    .radius = 3}});
}

}  // namespace
}  // namespace dwso
