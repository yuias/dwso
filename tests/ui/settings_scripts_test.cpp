// The Scripts tab of the settings.

#include <catch2/catch_test_macros.hpp>
#include <variant>
#include <vector>

#include "settings_fixture.h"

namespace dwso {
namespace {

struct Scripts : SettingsFixture {
    Scripts() { tab(2); }
};

TEST_CASE("The script files have the switches of the configuration, and a switch goes into the draft") {
    Scripts f;
    CHECK_FALSE(f.find("script", "rename-by-date.js")->selected);
    CHECK(f.find("script", "add-referer.js")->selected);

    f.click("script", "add-referer.js");
    f.ok();

    REQUIRE(f.applied().size() == 1);
    CHECK_FALSE(f.applied().front().draft.scripts.files.at("add-referer.js"));
}

TEST_CASE("Reload scripts asks for the reload and then for the list of the files") {
    Scripts f;
    f.host.intents.clear();
    f.click("reload-scripts");
    REQUIRE(f.host.intents.size() == 2);
    CHECK(std::holds_alternative<intent::ReloadScripts>(f.host.intents[0]));
    CHECK(std::holds_alternative<intent::OpenSettings>(f.host.intents[1]));

    f.window.onEvent(ui_event::SettingsRead{.config = f.config, .script_files = {"new.js"}});
    f.draw();

    CHECK(f.find("script", "new.js") != nullptr);
    CHECK(f.find("script", "add-referer.js") == nullptr);
}

TEST_CASE("A scripts directory without files says so") {
    Scripts f;
    f.window.onEvent(ui_event::SettingsRead{.config = f.config, .script_files = {}});
    f.draw();
    CHECK(f.shows("No script files found"));
}

}  // namespace
}  // namespace dwso
