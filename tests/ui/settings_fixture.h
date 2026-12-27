#ifndef DWSO_TESTS_UI_SETTINGS_FIXTURE_H_
#define DWSO_TESTS_UI_SETTINGS_FIXTURE_H_

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "contract/event.h"
#include "ui/text_field.h"
#include "window_fixture.h"

namespace dwso {

// The settings of the mock, opened by their key on a window without a running download.
struct SettingsFixture : WindowFixture {
    Snapshot data = mockSnapshot();
    Config config = mockConfig();

    SettingsFixture() {
        data.active = false;
        show(data);
        key(Key::Comma, false, true);
        read(config);
    }

    void read(Config read_config) {
        window.onEvent(ui_event::SettingsRead{.config = std::move(read_config), .script_files = mockScriptFiles()});
        draw();
    }

    bool open() const { return find("tab", "0") != nullptr; }
    void tab(int index) { click("tab", std::to_string(index)); }
    void setting(std::string_view name) { click("setting", name); }

    // Replaces the text of a field by typing.
    void set(std::string_view name, std::string_view text) {
        setting(name);
        TextField* const field = window.focusedField();
        REQUIRE(field != nullptr);
        field->select(0, field->text().size());
        field->insertText(text);
        draw();
    }

    std::string textOf(std::string_view name) const {
        const Element* const element = find("setting", name);
        REQUIRE(element != nullptr);
        REQUIRE(element->field != nullptr);
        return element->field->text();
    }

    bool enabled(std::string_view kind, std::string_view key) const {
        const Element* const element = find(kind, key);
        REQUIRE(element != nullptr);
        return element->enabled;
    }

    void ok() { click("button", "2"); }
    void cancel() { click("button", "1"); }
    std::vector<intent::ApplySettings> applied() const { return host.sent<intent::ApplySettings>(); }

    void answer(uint64_t request, std::optional<SettingsRefusal> refusal = std::nullopt) {
        window.onEvent(ui_event::SettingsApplied{.request = request, .refusal = std::move(refusal)});
        draw();
    }
};

}  // namespace dwso

#endif  // DWSO_TESTS_UI_SETTINGS_FIXTURE_H_
