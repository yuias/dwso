// The Folders tab of the settings, the question before a folder is deleted, and New folder.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "contract/notice_text.h"
#include "settings_fixture.h"
#include "ui/look.h"

namespace dwso {
namespace {

// The settings on the Folders tab, which shows Movies first.
struct Folders : SettingsFixture {
    Folders() { tab(3); }

    void folder(std::string_view id) { click("folder-row", id); }

    std::string textIn(std::string_view kind, std::string_view key) const {
        const Element* const element = find(kind, key);
        REQUIRE(element != nullptr);
        REQUIRE(element->field != nullptr);
        return element->field->text();
    }

    // Replaces the text of a field of a folder by typing.
    void typeIn(std::string_view kind, std::string_view key, std::string_view text) {
        click(kind, key);
        TextField* const field = window.focusedField();
        REQUIRE(field != nullptr);
        field->select(0, field->text().size());
        field->insertText(text);
        draw();
    }

    // A button of the highest dialog; the settings below have the same ids.
    void clickTopButton(std::string_view key) {
        const auto elements = window.elements() | std::views::reverse;
        const ElementId id{.kind = "button", .key = std::string(key)};
        const auto found = std::ranges::find(elements, id, &Element::id);
        REQUIRE(found != elements.end());
        click(centreOf(found->rect));
    }

    void created(const std::string& id) {
        Config made = config;
        made.folders[id] = {.name = "folder_1", .save_path = "elsewhere"};
        window.onEvent(ui_event::FolderCreated{.id = id, .config = made, .script_files = mockScriptFiles()});
        draw();
    }
};

TEST_CASE("A limit of the application is shown as such, an own one after typing, and Inherit goes back") {
    Folders f;
    CHECK(f.textIn("folder-limit", "k1") == "3");
    CHECK(f.find("folder-limit-inherit", "k1") == nullptr);

    f.typeIn("folder-limit", "k1", "2");
    CHECK(f.textIn("folder-limit", "k1") == "2");
    f.click("folder-limit-inherit", "k1");

    CHECK(f.textIn("folder-limit", "k1") == "3");
    CHECK(f.find("folder-limit-inherit", "k1") == nullptr);
    f.ok();
    CHECK(f.applied().empty());
}

TEST_CASE("A folder keeps a switch of a script only while it differs from the application") {
    Folders f;
    f.click("folder-scripts", "k1");
    f.click("option", "1");
    f.click("folder-script", "k1/add-referer.js");
    f.click("folder-script", "k1/notify-done.js");
    f.click("folder-script", "k1/notify-done.js");
    f.ok();
    REQUIRE(f.applied().size() == 1);
    CHECK(f.applied().front().draft.folders.at("k1").script_files ==
          std::map<std::string, bool>{{"add-referer.js", false}});
}

TEST_CASE("Inherited scripts drop the switches of the folder and hide its files") {
    Folders f;
    f.folder("k3");
    f.click("folder-scripts", "k3");
    f.click("option", "0");
    CHECK(f.find("folder-script", "k3/add-referer.js") == nullptr);
    f.ok();
    REQUIRE(f.applied().size() == 1);
    CHECK_FALSE(f.applied().front().draft.folders.at("k3").scripts_enabled);
    CHECK_FALSE(f.applied().front().draft.folders.at("k3").script_files);
}

TEST_CASE("Delete is off for the folder default") {
    Folders f;
    CHECK(f.enabled("folder-delete", ""));
    f.folder("k3");
    CHECK_FALSE(f.enabled("folder-delete", ""));
    CHECK_FALSE(f.enabled("folder-name", "k3"));
}

TEST_CASE("Delete asks over the settings, and Enter cancels") {
    Folders f;
    f.folder("k2");
    f.click("folder-delete");
    REQUIRE(f.shows("Delete folder 'Music'?"));

    f.key(Key::Enter);

    CHECK(f.host.sent<intent::DeleteFolder>().empty());
    CHECK_FALSE(f.shows("Delete folder 'Music'?"));
    CHECK(f.open());
}

TEST_CASE("The question of a delete sends it for the folder that was shown") {
    Folders f;
    f.folder("k2");
    f.click("folder-delete");
    f.clickTopButton("1");
    REQUIRE(f.host.sent<intent::DeleteFolder>().size() == 1);
    CHECK(f.host.sent<intent::DeleteFolder>().front().folder == "k2");
}

TEST_CASE("A folder that is deleted while its name has the keys takes no other folder with it") {
    Folders f;
    f.folder("k2");
    f.click("folder-name", "k2");
    REQUIRE(f.window.focusedField() != nullptr);

    f.window.onEvent(ui_event::FolderDeleted{.id = "k2"});
    f.draw();

    CHECK(f.window.focusedField() == nullptr);
    CHECK(f.find("folder-row", "k2") == nullptr);
    f.ok();
    CHECK(f.applied().empty());
}

TEST_CASE("A new folder is shown with its name selected, and what was typed stays") {
    Folders f;
    f.typeIn("folder-name", "k1", "Films");
    f.click("folder-new");
    CHECK(f.host.sent<intent::CreateFolder>().size() == 1);

    f.created("new");

    TextField* const name = f.window.focusedField();
    REQUIRE(name != nullptr);
    CHECK(name == f.find("folder-name", "new")->field);
    CHECK(name->anchor() == 0);
    CHECK(name->caret() == name->text().size());
    f.folder("k1");
    CHECK(f.textIn("folder-name", "k1") == "Films");
}

TEST_CASE("New folder of the toolbar opens the settings on the new folder") {
    WindowFixture f(mockSnapshot());
    f.click("tool", "gui-cmd-new-folder");
    REQUIRE(f.host.sent<intent::CreateFolder>().size() == 1);
    Config config = mockConfig();
    config.folders["new"] = {.name = "folder_1", .save_path = "elsewhere"};

    f.window.onEvent(ui_event::FolderCreated{.id = "new", .config = config, .script_files = {}});
    f.draw();

    REQUIRE(f.find("tab", "3") != nullptr);
    CHECK(f.find("tab", "3")->selected);
    TextField* const name = f.window.focusedField();
    REQUIRE(name != nullptr);
    CHECK(name->text() == "folder_1");
    CHECK(name->anchor() == 0);
    CHECK(name->caret() == 8);
}

TEST_CASE("The answer to New folder leaves another dialog that was opened") {
    WindowFixture f(mockSnapshot());
    f.click("tool", "gui-cmd-new-folder");
    f.key(Key::N, false, true);

    f.window.onEvent(ui_event::FolderCreated{.id = "new", .config = mockConfig(), .script_files = {}});
    f.draw();

    CHECK(f.find("tab", "0") == nullptr);
}

TEST_CASE("The value of a cookie is in no text and no name") {
    Folders f;
    f.folder("k3");
    CHECK(f.shows("<redacted>"));
    const auto secret = [](std::string_view text) { return text.find("7f3a9c") != std::string_view::npos; };
    CHECK(std::ranges::none_of(f.window.elements(), [&](const Element& element) {
        return secret(element.name) || secret(element.tooltip);
    }));
    CHECK(std::ranges::none_of(f.canvas.calls, [&](const DrawCall& call) { return secret(call.text); }));
}

TEST_CASE("Up and Down move in the folder list") {
    Folders f;
    f.folder("k1");
    f.key(Key::Down);
    f.key(Key::Down);
    CHECK(f.find("folder-row", "k3")->selected);
    f.key(Key::Up);
    CHECK(f.find("folder-row", "k2")->selected);
}

TEST_CASE("A refused field of a folder shows that folder, with the message and the focus") {
    Folders f;
    f.folder("k2");
    f.typeIn("folder-path", "k2", "taken");
    f.folder("k1");
    f.tab(0);
    f.ok();
    const Refusal refusal{.kind = Refusal::Kind::EmptyFolderSavePath};

    f.answer(f.applied().front().request,
             SettingsRefusal{.refusal = refusal,
                             .target = FolderSettingsTarget{.folder = "k2", .field = FolderSettingsField::SavePath}});

    CHECK(f.find("tab", "3")->selected);
    CHECK(f.find("folder-row", "k2")->selected);
    CHECK(f.shows(noticeText(*f.data.translator, notice::Failed{.refusal = refusal})));
    CHECK(f.window.focusedField() == f.find("folder-path", "k2")->field);
}

TEST_CASE("OK with a limit of a folder that is 0 shows that box and sends nothing") {
    Folders f;
    f.folder("k2");
    f.typeIn("folder-limit", "k2", "0");
    f.folder("k1");
    f.ok();
    CHECK(f.applied().empty());
    CHECK(f.shows("Enter a whole number from 1, or leave empty."));
    CHECK(f.window.focusedField() == f.find("folder-limit", "k2")->field);
}

TEST_CASE("Tab to a script file below the view of the editor scrolls the editor too") {
    Folders f;
    f.area = {0, 0, 720, 420};
    f.folder("k3");
    f.click("folder-path", "k3");
    // The three switches, the Scripts select, and the first file.
    for (int i = 0; i < 5; ++i) f.key(Key::Tab);
    const float control_height = makeLook(f.data.gui, true).sizes.control_height;
    CHECK(f.rectOf("folder-script", "k3/add-referer.js").height == control_height);
}

}  // namespace
}  // namespace dwso
