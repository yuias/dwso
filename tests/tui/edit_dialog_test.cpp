#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "base/uuid.h"
#include "contract/intent.h"
#include "support/mock_data.h"
#include "tui/screen_fixture.h"

namespace dwso::tui_test {
namespace {

// The default folder of the mock data with the values of its row `row` at hand, as for a focused one.
Snapshot withValuesOf(size_t row) {
    Snapshot snapshot = mockSnapshot();
    snapshot.focused = mockFocus(snapshot.folders[2].rows[row]);
    return snapshot;
}

TEST_CASE("Edit opens when the values are there, and of two rows sends only the field that was changed") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U' ');
    f.press(U'j');
    f.press(U' ');
    f.press(U'e');
    f.draw();
    CHECK_FALSE(f.find("Edit 2 items"));
    f.show(withValuesOf(1));
    f.draw();
    CHECK(f.find("Edit 2 items"));
    f.type(U"https://example.com/");
    f.press(KeyCode::Enter);

    const auto edited = f.sent<intent::EditItems>();
    REQUIRE(edited.size() == 1);
    CHECK(edited[0].targets ==
          std::vector<Uuid>{mockSnapshot().folders[2].rows[0].id, mockSnapshot().folders[2].rows[1].id});
    CHECK(edited[0].referrer == "https://example.com/");
    CHECK_FALSE(edited[0].save_path);
}

TEST_CASE("A key that comes before the values ends the wait for them") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'e');
    f.press(U'S');
    f.show(withValuesOf(0));
    f.draw();

    CHECK_FALSE(f.find("Edit item"));
}

TEST_CASE("A save path that is emptied is refused, and a secret header value is not shown") {
    Fixture f;
    Snapshot snapshot = withValuesOf(0);
    snapshot.focused->task.headers = {{"Cookie", "sid=7f3a9c0b51d2e8a4"}};
    f.show(snapshot);
    f.press(U'e');
    f.draw();
    CHECK(f.find("Cookie"));
    CHECK_FALSE(f.find("7f3a9c0b51d2e8a4"));

    f.press(KeyCode::BackTab);
    f.pressCtrl(U'u');
    f.press(KeyCode::Enter);
    f.draw();
    CHECK(f.find("Enter a save path"));
    CHECK(f.sent<intent::EditItems>().empty());
}

}  // namespace
}  // namespace dwso::tui_test
