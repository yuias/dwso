// The select of the settings and its list.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <format>
#include <optional>
#include <string>

#include "settings_fixture.h"
#include "ui/dialog.h"
#include "ui/look.h"

namespace dwso {
namespace {

struct Listed : SettingsFixture {
    size_t lines() const { return linesOf("option").size(); }

    // The characters of one key, as Windows gives them.
    void type(std::string_view characters) {
        window.typed(characters);
        draw();
    }

    // The line that the list would choose, which is the one with the fill of the pointer.
    bool highlighted(std::string_view index) const {
        return fills(rectOf("option", index), makeLook(data.gui, true).palette.hover);
    }

    // With two hundred fonts.
    void openFonts() {
        cancel();
        for (int i = 0; i < 200; ++i) host.text_system.installed.push_back(std::format("Font {:03}", i));
        key(Key::Comma, false, true);
        read(config);
        tab(4);
        setting("font");
    }
};

TEST_CASE("A select is opened, moved by a letter and chosen with the keyboard") {
    Listed f;
    f.key(Key::Tab);  // the tabs
    f.key(Key::Tab);  // the language
    f.key(Key::Down);
    REQUIRE(f.lines() == 2);
    f.type("日");
    f.key(Key::Enter);
    CHECK(f.lines() == 0);
    f.ok();
    REQUIRE(f.applied().size() == 1);
    CHECK(f.applied().front().draft.general.language == "ja");
}

TEST_CASE("A letter after a pause of more than a second starts a new word") {
    Listed f;
    f.openFonts();
    f.type("f");
    f.host.time += std::chrono::milliseconds(1001);
    // "w" alone is found at the default; no entry begins with "fw".
    f.type("w");
    CHECK(f.highlighted("0"));
}

TEST_CASE("Letters within a second make one word") {
    Listed f;
    f.openFonts();
    for (const std::string_view letter : {"f", "o", "n", "t", " ", "1"}) f.type(letter);
    CHECK(f.highlighted("101"));  // "Font 100", after the default
}

TEST_CASE("A page key moves by ten lines") {
    Listed f;
    f.openFonts();
    f.key(Key::PageDown);
    CHECK(f.highlighted("10"));
}

TEST_CASE("A list of two hundred fonts lays out only the lines that are seen") {
    Listed f;
    const int before = f.host.text_system.layouts;
    f.openFonts();
    // Ten lines, and a part of one above and below them.
    CHECK(f.lines() <= 12);
    CHECK(f.host.text_system.layouts - before < 100);
    CHECK_FALSE(f.shows("Font 150"));
}

TEST_CASE("A click on the scroll bar of a list leaves it open") {
    Listed f;
    f.openFonts();
    // The last one is that of the list, which lies above everything.
    std::optional<Rect> bar;
    for (const Element& element : f.window.elements()) {
        if (element.role == Role::ScrollBar) bar = element.rect;
    }
    REQUIRE(bar);
    f.click(WindowFixture::centreOf(*bar));
    CHECK(f.lines() > 0);
}

TEST_CASE("Escape closes the list and not the dialog") {
    Listed f;
    f.setting("language");
    f.key(Key::Escape);
    CHECK(f.lines() == 0);
    CHECK(f.open());
}

TEST_CASE("A click beside the list closes it, and reaches nothing below") {
    Listed f;
    f.setting("language");
    f.click("button", "1");  // Cancel, which lies under the layer of the list
    CHECK(f.lines() == 0);
    CHECK(f.open());
}

TEST_CASE("A list without room below its select lies above it") {
    FakeCanvas canvas;
    FakeTextSystem text;
    TextCache cache(text);
    const Look look = makeLook(Gui{}, true);
    const Snapshot snapshot;
    const Pointer pointer;
    Frame frame(canvas, cache, look, snapshot, pointer);
    Panel panel;
    for (int i = 0; i < 4; ++i) panel.lines.push_back({.label = std::to_string(i)});
    const Rect anchor{.x = 100, .y = 500, .width = 200, .height = 28};

    drawSelectList(frame, {.x = 0, .y = 40, .width = 800, .height = 500}, anchor, panel);

    const Element* const last = findElement(frame.elements(), {.kind = "option", .key = "3"});
    REQUIRE(last != nullptr);
    CHECK(last->rect.y + last->rect.height <= anchor.y);
}

}  // namespace
}  // namespace dwso
