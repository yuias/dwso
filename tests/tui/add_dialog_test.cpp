#include <catch2/catch_test_macros.hpp>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "contract/event.h"
#include "contract/intent.h"
#include "front/command.h"
#include "support/mock_data.h"
#include "tui/screen_fixture.h"

namespace dwso::tui_test {
namespace {

constexpr std::u32string_view kRange = U"https://example.com/file[1-3].bin";
constexpr std::u32string_view kUrl = U"https://example.com/report.bin";

Snapshot withoutPreview() {
    Snapshot snapshot = mockSnapshot();
    snapshot.skip_preview = true;
    return snapshot;
}

UiEvent answer(uint64_t request, std::string name) {
    return ui_event::Previewed{.request = request, .result = PreviewInfo{.status = 200, .filename = std::move(name)}};
}

TEST_CASE("Enter on a URL with a range adds as range") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'a');
    f.type(kRange);
    f.press(KeyCode::Enter);

    const auto added = f.sent<intent::Add>();
    REQUIRE(added.size() == 1);
    CHECK(added[0].expand);
    CHECK(added[0].url == "https://example.com/file[1-3].bin");
    CHECK(added[0].folder == "k3");
    CHECK(f.sent<intent::Preview>().empty());
}

TEST_CASE("The button Add takes a URL with a range as it is typed") {
    Fixture f;
    f.show(withoutPreview());
    f.press(U'a');
    f.type(kRange);
    // Over the referrer and Cancel.
    f.press(KeyCode::Tab);
    f.press(KeyCode::Tab);
    f.press(KeyCode::Tab);
    f.press(KeyCode::Enter);

    const auto added = f.sent<intent::Add>();
    REQUIRE(added.size() == 1);
    CHECK_FALSE(added[0].expand);
}

TEST_CASE("A URL that is refused stays with its message until it is edited") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'a');
    f.type(U"example.com");
    f.press(KeyCode::Enter);
    f.draw();
    CHECK(f.find("Enter a valid http"));
    CHECK(f.find("example.com"));
    CHECK(f.sent<intent::Add>().empty());
    CHECK(f.sent<intent::Preview>().empty());

    f.press(KeyCode::Backspace);
    f.draw();
    CHECK_FALSE(f.find("Enter a valid http"));
}

TEST_CASE("A preview without an answer can be left, and the answer to an older request is ignored") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'a');
    f.type(U"https://example.com/old");
    f.press(KeyCode::Enter);
    f.press(KeyCode::Escape);
    f.press(U'a');
    f.type(kUrl);
    f.press(KeyCode::Enter);
    const auto asked = f.sent<intent::Preview>();
    REQUIRE(asked.size() == 2);
    CHECK(asked[0].request != asked[1].request);

    f.screen.onEvent(answer(asked[0].request, "of-the-old.bin"));
    f.draw(100, 30);
    CHECK(f.find("Fetching information"));
    CHECK_FALSE(f.find("of-the-old.bin"));

    f.screen.onEvent(answer(asked[1].request, "from-the-server.bin"));
    f.draw(100, 30);
    INFO(f.text());
    CHECK(f.find("from-the-server.bin"));

    f.press(KeyCode::Enter);
    const auto added = f.sent<intent::Add>();
    REQUIRE(added.size() == 1);
    CHECK(added[0].url == "https://example.com/report.bin");
}

TEST_CASE("Ctrl+v puts the text of the clipboard at the caret") {
    Fixture f;
    f.show(withoutPreview());
    f.press(U'a');
    f.type(U"https://example.com/.bin");
    for (int i = 0; i < 4; ++i) f.press(KeyCode::Left);
    f.host.clipboard = PastedData{.text = "report"};
    f.pressCtrl(U'v');
    f.press(KeyCode::Enter);

    CHECK(f.sent<intent::Add>().at(0).url == "https://example.com/report.bin");
}

TEST_CASE("A clipboard in use gives a notice and leaves the field") {
    Fixture f;
    f.show(withoutPreview());
    f.press(U'a');
    f.type(kUrl);
    f.host.clipboard = std::unexpected(ClipboardError::InUse);
    f.pressCtrl(U'v');
    f.draw();
    CHECK(f.line(39).find("The clipboard is in use") != std::string::npos);
    f.press(KeyCode::Enter);

    CHECK(f.sent<intent::Add>().at(0).url == "https://example.com/report.bin");
}

TEST_CASE("A paste goes into the field as one text, without its line breaks") {
    Fixture f;
    f.show(withoutPreview());
    f.press(U'a');
    f.screen.onInput(input::Paste{.text = "https://example.com/a\nb"});
    f.press(KeyCode::Enter);

    CHECK(f.sent<intent::Register>().empty());
    CHECK(f.sent<intent::Add>().at(0).url == "https://example.com/ab");
}

TEST_CASE("The caret stands behind a Japanese text at its column") {
    Fixture f;
    f.show(mockSnapshot());
    f.press(U'a');
    f.type(U"日本語");
    f.draw(100, 30);

    const std::optional<Place> typed = f.find("日本語");
    const std::optional<Caret> caret = f.screen.caret();
    REQUIRE((typed && caret));
    CHECK(caret->y == typed->y);
    // Each of the three has two columns.
    CHECK(caret->x == typed->x + 6);
}

TEST_CASE("A click hits each button and field where it is drawn") {
    Fixture f;
    f.show(withoutPreview());
    const auto click = [&f](std::string_view what) {
        f.draw(100, 30);
        f.mouse(input::Mouse::Kind::Left, f.find(what).value());
    };
    const auto openWithRange = [&f] {
        f.press(U'a');
        f.type(kRange);
    };

    openWithRange();
    click("Referrer");
    f.type(U"https://example.com/");
    click("[ Add as range ]");
    openWithRange();
    click("[ Add ]");
    openWithRange();
    click("[ Cancel ]");
    f.draw(100, 30);
    CHECK_FALSE(f.find("[ Cancel ]"));

    const auto added = f.sent<intent::Add>();
    REQUIRE(added.size() == 2);
    CHECK(added[0].expand);
    CHECK(added[0].referrer == "https://example.com/");
    CHECK_FALSE(added[1].expand);
}

}  // namespace
}  // namespace dwso::tui_test
