#include "ui/settings/settings_dialog.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "contract/notice_text.h"
#include "settings_fixture.h"
#include "ui/look_icons.h"

namespace dwso {
namespace {

const Refusal kRefusal{.kind = Refusal::Kind::Validation, .detail = "too many"};
constexpr std::string_view kRefused = "Validation failed: too many";

SettingsRefusal refusedAt(AppSettingsField field) { return {.refusal = kRefusal, .target = field}; }

// Whether the error icon is drawn inside the area.
bool marked(const SettingsFixture& f, const Rect& area) {
    return std::ranges::any_of(f.canvas.calls, [&area](const DrawCall& call) {
        return call.type == DrawCall::Type::Icon && call.icon == &iconOf(IconName::Error) &&
               contains(area, {call.rect.x, call.rect.y});
    });
}

TEST_CASE("The settings are asked for, and their answer opens the dialog") {
    WindowFixture f(mockSnapshot());
    f.key(Key::Comma, false, true);
    CHECK(f.host.sent<intent::OpenSettings>().size() == 1);
    CHECK(f.find("tab", "0") == nullptr);
    f.window.onEvent(ui_event::SettingsRead{.config = mockConfig()});
    f.draw();
    CHECK(f.find("tab", "0") != nullptr);
}

TEST_CASE("A configuration that was not asked for opens nothing") {
    SettingsFixture f;
    f.cancel();
    // As the answer to a reload that was asked for before Cancel.
    f.read(f.config);
    CHECK_FALSE(f.open());
}

TEST_CASE("OK without a change closes and sends nothing") {
    SettingsFixture f;
    f.ok();
    CHECK_FALSE(f.open());
    CHECK(f.applied().empty());
}

TEST_CASE("OK sends the original and the draft, and waits for the answer with the panel off") {
    SettingsFixture f;
    f.tab(1);
    f.set("max-concurrent", "5");
    f.key(Key::Enter);

    REQUIRE(f.applied().size() == 1);
    CHECK(f.applied().front().original == f.config);
    CHECK(f.applied().front().draft.download.max_concurrent == 5);
    CHECK_FALSE(f.enabled("button", "2"));
    CHECK_FALSE(f.enabled("setting", "max-concurrent"));
    CHECK(f.window.focusedField() == nullptr);
    CHECK(f.enabled("button", "1"));

    f.answer(f.applied().front().request);
    CHECK_FALSE(f.open());
}

TEST_CASE("A press that enters a number box selects its number") {
    SettingsFixture f;
    f.tab(1);
    f.setting("max-concurrent");
    f.window.focusedField()->insertText("7");
    f.draw();
    CHECK(f.textOf("max-concurrent") == "7");
}

TEST_CASE("Tab into a number box selects its number") {
    SettingsFixture f;
    f.tab(1);
    f.setting("default-directory");
    f.key(Key::Tab);
    f.window.focusedField()->insertText("7");
    f.draw();
    CHECK(f.textOf("max-concurrent") == "7");
}

TEST_CASE("A refusal shows its tab, mark, message and field, until the next edit") {
    SettingsFixture f;
    f.tab(1);
    f.set("max-active-folders", "2");
    f.ok();
    f.tab(0);

    f.answer(f.applied().front().request, refusedAt(AppSettingsField::MaxActiveFolders));

    CHECK(f.find("tab", "1")->selected);
    CHECK(marked(f, f.rectOf("tab", "1")));
    CHECK(f.shows(kRefused));
    CHECK(f.window.focusedField() == f.find("setting", "max-active-folders")->field);
    f.window.focusedField()->insertText("1");
    f.draw();
    CHECK_FALSE(f.shows(kRefused));
    CHECK_FALSE(marked(f, f.rectOf("tab", "1")));
}

TEST_CASE("A refusal that names no field is in the note above the footer") {
    SettingsFixture f;
    f.setting("skip-preview");
    f.ok();
    f.answer(f.applied().front().request, SettingsRefusal{.refusal = kRefusal});
    CHECK(f.shows(kRefused));
    CHECK_FALSE(marked(f, f.rectOf("tab", "0")));
    CHECK(f.enabled("setting", "skip-preview"));
}

TEST_CASE("OK with a box that holds no number shows that box and sends nothing") {
    SettingsFixture f;
    f.tab(1);
    f.set("max-concurrent", "x");
    f.tab(0);
    f.ok();
    CHECK(f.applied().empty());
    CHECK(f.find("tab", "1")->selected);
    CHECK(f.shows("Enter a whole number from 1."));
    CHECK(f.window.focusedField() == f.find("setting", "max-concurrent")->field);
}

TEST_CASE("A graphics card that cannot be used is refused at its row, and nothing is sent") {
    SettingsFixture f;
    f.host.drawing = std::unexpected("no card");
    f.tab(4);
    f.setting("drawing");
    f.click("option", "1");
    f.ok();
    CHECK(f.applied().empty());
    CHECK(f.shows("The graphics card cannot be used: no card"));
    CHECK(marked(f, f.rectOf("tab", "4")));
}

TEST_CASE("Reload config is off while the draft has a change") {
    SettingsFixture f;
    CHECK(f.enabled("button", "0"));
    f.setting("skip-preview");
    CHECK_FALSE(f.enabled("button", "0"));
    CHECK(f.find("button", "0")->tooltip == "Save or cancel the changes first.");
}

TEST_CASE("Reload config is off while a download runs") {
    SettingsFixture f;
    f.data.active = true;
    f.show(f.data);
    CHECK_FALSE(f.enabled("button", "0"));
}

TEST_CASE("A configuration read while a field was typed keeps it and gives the others their new text") {
    SettingsFixture f;
    f.tab(1);
    f.set("user-agent", "typed");
    Config read = f.config;
    read.download.user_agent = "read";
    read.download.default_directory = "elsewhere";

    f.read(read);

    CHECK(f.textOf("user-agent") == "typed");
    CHECK(f.textOf("default-directory") == "elsewhere");
}

TEST_CASE("A notice that comes while the settings are open is shown in them") {
    SettingsFixture f;
    const Rect status{.x = 0, .y = 668, .width = 1120, .height = 32};
    const std::size_t before = f.textsIn(status).size();
    f.window.onEvent(ui_event::Noticed{.notice = notice::ConfigReloaded{}});
    f.draw();
    CHECK(f.shows(noticeText(*f.data.translator, notice::ConfigReloaded{})));
    CHECK(f.textsIn(status).size() == before);
}

TEST_CASE("A refusal for a dialog that was cancelled goes to the status bar") {
    SettingsFixture f;
    f.setting("skip-preview");
    f.ok();
    const uint64_t request = f.applied().front().request;
    f.cancel();
    CHECK_FALSE(f.open());

    f.answer(request, refusedAt(AppSettingsField::SkipDownloadPreview));

    const std::vector<std::string> status = f.textsIn({.x = 0, .y = 668, .width = 1120, .height = 32});
    CHECK(std::ranges::find(status, kRefused) != status.end());
}

TEST_CASE("Left and Right between the tabs keep the ring on the selected one") {
    SettingsFixture f;
    f.key(Key::Tab);
    f.key(Key::Right);
    CHECK(f.find("tab", "1")->selected);
    f.key(Key::Left);
    f.key(Key::Left);
    CHECK(f.find("tab", "4")->selected);
    // The ring is on the tab, so Enter works it and does not press OK.
    f.key(Key::Enter);
    CHECK(f.open());
}

}  // namespace
}  // namespace dwso
