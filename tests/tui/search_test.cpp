#include <catch2/catch_test_macros.hpp>

#include "contract/intent.h"
#include "support/mock_data.h"
#include "tui/screen_fixture.h"

namespace dwso::tui_test {
namespace {

void type(Fixture& f, std::u32string_view text) {
    for (const char32_t character : text) f.press(character);
}

TEST_CASE("The search of History filters while typing, Enter keeps it and Escape clears it") {
    Fixture f;
    f.show(mockSnapshot());
    f.showHistory();
    f.press(U'/');
    type(f, U"fire");
    f.draw();
    CHECK(f.find("FirefoxSetup.exe"));
    CHECK_FALSE(f.find("notes.pdf"));

    f.press(KeyCode::Enter);
    f.draw();
    CHECK(f.find("History 1  / fire"));
    CHECK_FALSE(f.screen.caret());

    f.press(U'/');
    f.press(KeyCode::Escape);
    f.draw();
    CHECK(f.find("notes.pdf"));
}

TEST_CASE("A paste while the search is typed goes into it") {
    Fixture f;
    f.show(mockSnapshot());
    f.showHistory();
    f.press(U'/');
    f.screen.onInput(input::Paste{.text = "fox"});
    f.draw();

    CHECK(f.find("History 1  / fox"));
    CHECK(f.sent<intent::Register>().empty());
}

}  // namespace
}  // namespace dwso::tui_test
