#include "ui/dialogs/add.h"

#include <catch2/catch_test_macros.hpp>

#include <expected>
#include <string>
#include <string_view>

#include "contract/event.h"
#include "ui/text_field.h"
#include "window_fixture.h"

namespace dwso {
namespace {

// The Add dialog of the folder `Movies`, opened by its key.
struct AddFixture : WindowFixture {
    Snapshot data = mockSnapshot();

    explicit AddFixture(bool skip_preview = false) {
        data.skip_preview = skip_preview;
        show(data);
        click("folder", "k1");
        key(Key::N, false, true);
    }

    void type(std::string_view text) {
        REQUIRE(window.focusedField() != nullptr);
        window.focusedField()->insertText(text);
        draw();
    }

    void answer(uint64_t request, std::expected<PreviewInfo, std::string> result) {
        window.onEvent(ui_event::Previewed{.request = request, .result = std::move(result)});
        draw();
    }

    bool open() const { return find("button", "0") != nullptr; }
    std::vector<intent::Add> added() const { return host.sent<intent::Add>(); }
    std::vector<intent::Preview> previews() const { return host.sent<intent::Preview>(); }
    // Whether the URL field has the keys.
    bool urlFocused() {
        const Element* const element = find("add-url");
        return element != nullptr && window.focusedField() == element->field;
    }
};

constexpr std::string_view kInvalidUrl = "Enter a valid http, https, ftp or ftps URL";
constexpr std::string_view kUrl = "http://host.test/file.zip";

TEST_CASE("An invalid URL is marked and focused, and nothing is sent") {
    AddFixture f;
    f.type("nothing");
    // The keys are elsewhere before the button is pressed.
    f.click("add-referrer");
    f.click("button", "1");
    CHECK(f.shows(kInvalidUrl));
    CHECK(f.urlFocused());
    CHECK(f.added().empty());
    CHECK(f.previews().empty());
}

TEST_CASE("The mark of an invalid URL goes with the next edit") {
    AddFixture f;
    f.type("nothing");
    f.key(Key::Enter);
    f.type("x");
    CHECK_FALSE(f.shows(kInvalidUrl));
}

TEST_CASE("The URL field has the keys again after the window was inactive") {
    AddFixture f;
    f.window.setShellState({.active = false});
    f.window.setShellState({.active = true});
    f.draw();
    CHECK(f.urlFocused());
}

TEST_CASE("No field has the keys after the Add dialog closed") {
    AddFixture f;
    f.key(Key::Escape);
    CHECK_FALSE(f.open());
    CHECK(f.window.focusedField() == nullptr);
}

TEST_CASE("A range makes Add as range the default and says what it adds") {
    AddFixture f;
    f.type("http://host.test/part[1-10].zip");
    CHECK(f.shows("Add as range adds 10 downloads: part1.zip ... part10.zip"));
    f.key(Key::Enter);
    REQUIRE(f.added().size() == 1);
    CHECK(f.added().front().expand);
    CHECK(f.added().front().url == "http://host.test/part[1-10].zip");
    CHECK(f.previews().empty());
}

TEST_CASE("A range that writes out nothing is marked") {
    AddFixture f;
    f.type("http://host.test/part[10-1].zip");
    f.key(Key::Enter);
    CHECK(f.shows("Invalid URL range pattern"));
    CHECK(f.added().empty());
}

TEST_CASE("Without a preview Add adds the URL and the referrer without the blanks around them") {
    AddFixture f(true);
    f.type(" http://host.test/file.zip ");
    f.click("add-referrer");
    f.type(" http://host.test/page ");
    f.key(Key::Enter);
    REQUIRE(f.added().size() == 1);
    CHECK(f.added().front().url == kUrl);
    CHECK(f.added().front().referrer == "http://host.test/page");
    CHECK(f.added().front().folder == "k1");
    CHECK_FALSE(f.added().front().expand);
    CHECK_FALSE(f.open());
}

TEST_CASE("The add goes to the folder of the dialog, also when that one is gone") {
    AddFixture f(true);
    f.type(kUrl);
    Snapshot without = f.data;
    without.folders.erase(without.folders.begin());
    f.show(without);
    f.key(Key::Enter);
    REQUIRE(f.added().size() == 1);
    CHECK(f.added().front().folder == "k1");
}

TEST_CASE("Add asks for a preview when the setting asks for one, and adds nothing") {
    AddFixture f;
    f.type(kUrl);
    f.key(Key::Enter);
    REQUIRE(f.previews().size() == 1);
    CHECK(f.previews().front().url == kUrl);
    CHECK(f.previews().front().folder == "k1");
    CHECK(f.added().empty());
    CHECK(f.shows("Fetching information..."));
}

TEST_CASE("Add during the loading of a preview adds the URL that was asked for") {
    AddFixture f;
    f.type(kUrl);
    f.key(Key::Enter);
    f.key(Key::Enter);
    REQUIRE(f.added().size() == 1);
    CHECK(f.added().front().url == kUrl);
    CHECK_FALSE(f.open());
}

TEST_CASE("A late answer to the preview of an earlier dialog is ignored") {
    AddFixture f;
    f.type(kUrl);
    f.key(Key::Enter);
    f.key(Key::Escape);
    f.key(Key::N, false, true);
    f.type(kUrl);
    f.key(Key::Enter);
    REQUIRE(f.previews().size() == 2);
    f.answer(f.previews().front().request, PreviewInfo{.status = 200});
    CHECK(f.shows("Fetching information..."));
}

TEST_CASE("A preview shows what the server says") {
    AddFixture f;
    f.type(kUrl);
    f.key(Key::Enter);
    f.answer(f.previews().front().request, PreviewInfo{.status = 200, .size = 2048, .resume_supported = true});
    CHECK(f.shows("file.zip"));  // the name of the URL, as the server gives none
    CHECK(f.shows("2.00 KB"));
    CHECK(f.shows("Yes"));
    CHECK_FALSE(f.shows("ETag"));
}

TEST_CASE("A status from 400 is shown as a note in place of what the server says") {
    AddFixture f;
    f.type(kUrl);
    f.key(Key::Enter);
    f.answer(f.previews().front().request, PreviewInfo{.status = 404});
    CHECK(f.shows("The server answered with HTTP 404. The download can still be added."));
    CHECK_FALSE(f.shows("Resume"));
}

TEST_CASE("A preview that failed is shown as a note") {
    AddFixture f;
    f.type(kUrl);
    f.key(Key::Enter);
    f.answer(f.previews().front().request, std::unexpected("refused"));
    CHECK(f.shows("Could not fetch download information. The download can still be added."));
}

}  // namespace
}  // namespace dwso
