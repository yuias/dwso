#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "window_fixture.h"

namespace dwso {
namespace {

TEST_CASE("The tree lists the folders and History with their counts") {
    const WindowFixture f(mockSnapshot());
    CHECK(f.textsIn({0, 88, 216, 580}) ==
          std::vector<std::string>{"Folders", "7", "Movies", "2", "Music", "3", "default", "5", "History"});
    for (const char* folder : {"k1", "k2", "k3"}) REQUIRE(f.find("folder", folder) != nullptr);
    CHECK(f.find("folder", "k1")->rect == Rect{0, 120, 216, 30});
    CHECK(f.find("folder", "k1")->tooltip == R"(\\example-nas\media\Movies)");
    CHECK(f.find("history")->rect == Rect{0, 210, 216, 30});
}

TEST_CASE("The first snapshot selects the default folder") {
    const WindowFixture f(mockSnapshot());
    REQUIRE(f.host.sent<intent::SelectFolder>().size() == 1);
    CHECK(f.host.sent<intent::SelectFolder>()[0].folder == "k3");
    CHECK(f.find("folder", "k3")->selected);
}

TEST_CASE("A click on a folder sends SelectFolder once") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    f.click("folder", "k2");
    f.click("folder", "k2");
    REQUIRE(f.host.intents.size() == 1);
    CHECK(f.host.sent<intent::SelectFolder>().at(0).folder == "k2");
    CHECK(f.find("folder", "k2")->selected);
}

TEST_CASE("A click on a folder that the newest snapshot no longer has does nothing") {
    WindowFixture f(mockSnapshot());
    f.host.intents.clear();
    const Point at = WindowFixture::centreOf(f.rectOf("folder", "k2"));
    f.window.pointerDown(Button::Left, {.position = at, .shift = false, .click_count = 1});

    Snapshot without = mockSnapshot();
    without.folders.erase(without.folders.begin() + 1);
    f.window.onEvent(ui_event::SnapshotChanged{.snapshot = std::make_shared<const Snapshot>(without)});
    f.window.pointerUp(Button::Left, at);
    CHECK(f.host.intents.empty());
}

}  // namespace
}  // namespace dwso
