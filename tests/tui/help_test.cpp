#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <optional>
#include <string>

#include "contract/translator.h"
#include "support/mock_data.h"
#include "tui/keys.h"
#include "tui/screen_fixture.h"
#include "tui/view/help.h"

namespace dwso::tui_test {
namespace {

TEST_CASE("Help lists every action once, except Open settings, with a text in both languages") {
    const Translator en("en", LocaleOverrides{});
    const Translator ja("ja", LocaleOverrides{});
    std::array<int, kKeyActionCount> listed{};
    for (const tui::HelpSection& section : tui::helpSections()) {
        CHECK_FALSE(en.text(section.title_id).starts_with("[missing"));
        for (const tui::HelpLine& line : section.lines) {
            ++listed[static_cast<size_t>(line.action)];
            INFO(line.text_id);
            CHECK_FALSE(en.text(line.text_id).starts_with("[missing"));
            // A message that a language lacks is given in English.
            CHECK(ja.text(line.text_id) != en.text(line.text_id));
        }
    }

    for (size_t i = 0; i < kKeyActionCount; ++i) {
        INFO(i);
        CHECK(listed[i] == (static_cast<KeyAction>(i) == KeyAction::OpenSettings ? 0 : 1));
    }
}

TEST_CASE("Help shows all keys of an action, and at its end the version and the pipe") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'?');
    f.draw(100, 30);
    INFO(f.text());
    const std::optional<Place> first = f.find("Move up");
    REQUIRE(first);
    CHECK(f.line(first->y).find("k, Up") != std::string::npos);
    CHECK_FALSE(f.find("Control pipe"));

    f.press(U'G');
    f.draw(100, 30);
    CHECK(f.find("Control pipe"));
    CHECK(f.find("0.0.0"));
    f.press(U'q');
    f.draw(100, 30);
    CHECK_FALSE(f.find("Control pipe"));
    CHECK_FALSE(f.screen.ended());
}

TEST_CASE("A key that reload_config gave way with is not listed for it") {
    Fixture f;
    Snapshot snapshot = mockSnapshot();
    snapshot.keybindings = {{"resume_all", {"R"}}};
    f.show(snapshot);
    f.press(U'?');
    f.press(U'G');
    f.draw(100, 30);

    const std::optional<Place> reload = f.find("Reload config.toml");
    REQUIRE(reload);
    CHECK(f.line(reload->y).find("-  ") != std::string::npos);
}

}  // namespace
}  // namespace dwso::tui_test
