#include "ui/dialogs/edit.h"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include "ui/text_field.h"
#include "window_fixture.h"

namespace dwso {
namespace {

// The first folder of the mock. Its rows 3 and 4 are pending and never started, 5 is paused and 6 has failed. The
// details of row 6 have a cookie.
struct EditFixture : WindowFixture {
    Snapshot data = mockSnapshot();

    EditFixture() : WindowFixture(mockSnapshot()) { click("folder", "k1"); }

    Uuid id(size_t row) const { return data.folders[0].rows[row].id; }

    void clickRow(size_t row, bool ctrl = false) { click(centreOf(rectOf("row", id(row).text())), false, ctrl); }

    // The snapshot that follows the focus, with the task of this row.
    void describe(size_t row) {
        Snapshot focused = data;
        focused.focused = mockFocus(focused.folders[0].rows[row]);
        show(focused);
    }

    void edit(size_t row) {
        clickRow(row);
        describe(row);
        key(Key::F2);
    }

    // Puts the text in place of what the field has.
    void retype(std::string_view field, std::string_view text) {
        click(field);
        key(Key::A, false, true);
        if (text.empty()) {
            key(Key::Delete);
        } else {
            window.focusedField()->insertText(text);
            draw();
        }
    }

    bool open() const { return find("button", "1") != nullptr; }
    std::vector<intent::EditItems> edited() const { return host.sent<intent::EditItems>(); }
};

TEST_CASE("F2 right after a click opens Edit with the snapshot that has the row") {
    EditFixture f;
    f.clickRow(6);
    f.key(Key::F2);
    REQUIRE_FALSE(f.open());
    f.describe(6);
    CHECK(f.open());
    CHECK(f.shows("Edit item"));
}

TEST_CASE("Edit that waits for its snapshot is given up by another key") {
    EditFixture f;
    f.clickRow(6);
    f.key(Key::F2);
    f.key(Key::Tab);
    f.describe(6);
    CHECK_FALSE(f.open());
}

TEST_CASE("Edit opens with the referrer in focus") {
    EditFixture f;
    f.edit(6);
    REQUIRE(f.find("edit-referrer") != nullptr);
    CHECK(f.window.focusedField() == f.find("edit-referrer")->field);
}

TEST_CASE("An emptied save path is marked and nothing is sent") {
    EditFixture f;
    f.edit(6);
    f.retype("edit-path", "");
    f.key(Key::Enter);
    CHECK(f.shows("Enter a save path"));
    CHECK(f.open());
    CHECK(f.edited().empty());
}

TEST_CASE("A file name that is none is marked and nothing is sent") {
    EditFixture f;
    f.edit(3);
    f.retype("edit-name", "a/b");
    f.key(Key::Enter);
    CHECK(f.shows("Enter a valid file name (no \\ / : * ? \" < > |, no trailing dot or space)"));
    CHECK(f.edited().empty());
}

TEST_CASE("A new name of a download that never started is sent alone, without the blanks around it") {
    EditFixture f;
    f.edit(3);
    f.retype("edit-name", " concert.mp4 ");
    f.key(Key::Enter);
    REQUIRE(f.edited().size() == 1);
    CHECK(f.edited().front().filename == "concert.mp4");
    CHECK_FALSE(f.edited().front().save_path);
    CHECK_FALSE(f.edited().front().referrer);
}

TEST_CASE("Three targets get only the referrer that was changed") {
    EditFixture f;
    f.clickRow(4);
    f.clickRow(5, true);
    f.clickRow(6, true);
    f.describe(6);
    f.key(Key::F2);
    REQUIRE(f.shows("Edit 3 items"));
    CHECK(f.find("edit-name") == nullptr);
    f.retype("edit-referrer", "http://host.test/page");
    f.key(Key::Enter);
    REQUIRE(f.edited().size() == 1);
    CHECK(f.edited().front().targets == std::vector{f.id(4), f.id(5), f.id(6)});
    CHECK(f.edited().front().referrer == "http://host.test/page");
    CHECK_FALSE(f.edited().front().save_path);
    CHECK_FALSE(f.edited().front().filename);
}

TEST_CASE("An emptied referrer is sent as an empty text") {
    EditFixture f;
    f.edit(6);
    f.retype("edit-referrer", "");
    f.key(Key::Enter);
    REQUIRE(f.edited().size() == 1);
    CHECK(f.edited().front().referrer == "");
}

TEST_CASE("Save without a change closes and sends nothing") {
    EditFixture f;
    f.edit(6);
    f.key(Key::Enter);
    CHECK_FALSE(f.open());
    CHECK(f.edited().empty());
}

TEST_CASE("The name of a download that has started is grey and says why in its tooltip") {
    EditFixture f;
    f.edit(6);
    const Element* const name = f.find("edit-name");
    REQUIRE(name != nullptr);
    CHECK_FALSE(name->enabled);
    CHECK(name->tooltip == "Locked after the first start");
}

TEST_CASE("No value of a cookie is in any text or name of the Edit dialog") {
    EditFixture f;
    f.edit(6);
    REQUIRE(f.shows("<redacted>"));
    const std::string_view secret = "7f3a9c0b51d2e8a4";
    for (const DrawCall& call : f.canvas.calls) CHECK(call.text.find(secret) == std::string::npos);
    for (const Element& element : f.window.elements()) {
        CHECK(element.name.find(secret) == std::string::npos);
        CHECK(element.tooltip.find(secret) == std::string::npos);
    }
}

TEST_CASE("Edit closes when all of its downloads are gone") {
    EditFixture f;
    f.edit(6);
    Snapshot without = f.data;
    without.folders[0].rows.pop_back();
    f.show(without);
    CHECK_FALSE(f.open());
}

}  // namespace
}  // namespace dwso
