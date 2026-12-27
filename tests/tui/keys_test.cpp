#include "tui/keys.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dwso {
namespace {

using enum KeyAction;
using enum KeyContext;

struct Documented {
    KeyAction action;
    std::string name;
    std::vector<std::string_view> keys;
    std::vector<KeyContext> contexts;
};

// The table of the keybindings documentation, with reload_config also on the main screen.
const std::vector<Documented>& documented() {
    static const std::vector<Documented> table{
            {MoveUp, "move_up", {"k", "Up"}, {Normal, Settings, Menu, Dialog, Help}},
            {MoveDown, "move_down", {"j", "Down"}, {Normal, Settings, Menu, Dialog, Help}},
            {MoveToTop, "move_to_top", {"g", "Home"}, {Normal, Settings, Dialog, Help}},
            {MoveToBottom, "move_to_bottom", {"G", "End"}, {Normal, Settings, Dialog, Help}},
            {PageUp, "page_up", {"Ctrl+u"}, {Normal, Settings, Dialog, Help}},
            {PageDown, "page_down", {"Ctrl+d"}, {Normal, Settings, Dialog, Help}},
            {FocusNextPane, "focus_next_pane", {"Tab"}, {Normal, Settings}},
            {FocusPrevPane, "focus_prev_pane", {"BackTab"}, {Normal, Settings}},
            {FocusLeft, "focus_left", {"h", "Left"}, {Normal, Settings}},
            {FocusRight, "focus_right", {"l", "Right"}, {Normal, Settings}},
            {SelectItem, "select_item", {"Enter"}, {Normal, Settings, Menu, Dialog}},
            {ToggleSelection, "toggle_selection", {"Space"}, {Normal, Settings}},
            {SelectAll, "select_all", {"V"}, {Normal}},
            {DeselectAll, "deselect_all", {"Escape"}, {Normal}},
            {AddDownload, "add_download", {"a"}, {Normal, Settings}},
            {DeleteDownload, "delete_download", {"d"}, {Normal, Settings, Menu}},
            {ToggleDownload, "toggle_download", {"s"}, {Normal, Menu}},
            {RetryDownload, "retry_download", {"r"}, {Normal, Menu}},
            {ResumeAll, "resume_all", {"S"}, {Normal}},
            {PauseAll, "pause_all", {"P"}, {Normal}},
            {OpenContextMenu, "open_context_menu", {"m"}, {Normal}},
            {EditItem, "edit_item", {"e"}, {Normal, Menu}},
            {ToggleDetails, "toggle_details", {"i"}, {Normal}},
            {CycleDetailsPosition, "cycle_details_position", {"D"}, {Normal}},
            {OpenSearch, "open_search", {"/"}, {Normal}},
            {OpenHelp, "open_help", {"?"}, {Normal, Help}},
            {OpenSettings, "open_settings", {"x"}, {Normal, Settings}},
            {SwitchFolder, "switch_folder", {"F"}, {Normal}},
            {Quit, "quit", {"q", "Ctrl+c"}, {Normal}},
            {Undo, "undo", {"Ctrl+z"}, {Normal}},
            {Back, "back", {"Escape", "q"}, {Settings, Menu, Dialog, Help}},
            {ConfirmYes, "confirm_yes", {"y"}, {Dialog}},
            {ConfirmNo, "confirm_no", {"n"}, {Dialog}},
            {ReloadConfig, "reload_config", {"R"}, {Normal, Settings}},
    };
    return table;
}

KeyPress key(std::string_view text) {
    const std::optional<KeyPress> parsed = parseKey(text);
    REQUIRE(parsed);
    return *parsed;
}

KeyPress character(char32_t c, bool ctrl = false, bool alt = false, bool shift = false) {
    return {.code = KeyCode::Character, .character = c, .ctrl = ctrl, .alt = alt, .shift = shift};
}

KeyPress named(KeyCode code, bool ctrl = false, bool alt = false, bool shift = false) {
    return {.code = code, .ctrl = ctrl, .alt = alt, .shift = shift};
}

TEST_CASE("the default keys have no conflict and no warning") {
    CHECK(KeyBindings::build({}).warnings == std::vector<std::string>{});
}

TEST_CASE("the default keys of an action resolve in its contexts and in no other") {
    const KeyBindings bindings = KeyBindings::build({}).bindings;

    REQUIRE(documented().size() == kKeyActionCount);
    for (const Documented& row : documented()) {
        for (const std::string_view text : row.keys) {
            for (const KeyContext context : {Normal, Settings, Menu, Dialog, Help}) {
                CAPTURE(row.name, text, static_cast<int>(context));
                const std::optional<KeyAction> resolved = bindings.resolve(context, key(text));
                if (std::ranges::contains(row.contexts, context)) {
                    CHECK(resolved == row.action);
                } else {
                    // Escape is `back` where nothing else has it.
                    CHECK((resolved != row.action || (text == "Escape" && context != Normal)));
                }
            }
        }
    }
}

TEST_CASE("each action is configured under its name") {
    for (const Documented& row : documented()) {
        CAPTURE(row.name);
        const KeyBindings::Built built = KeyBindings::build({{row.name, {"F12"}}});

        CHECK(built.warnings.empty());
        CHECK(built.bindings.resolve(row.contexts.front(), named(KeyCode::F12)) == row.action);
    }
}

TEST_CASE("the keys of a configured action replace its default keys, and an empty list unbinds it") {
    const KeyBindings replaced = KeyBindings::build({{"quit", {"Q"}}}).bindings;
    CHECK(replaced.resolve(Normal, key("Q")) == Quit);
    CHECK_FALSE(replaced.resolve(Normal, key("q")));
    CHECK_FALSE(replaced.resolve(Normal, key("Ctrl+c")));
    CHECK(replaced.resolve(Normal, key("j")) == MoveDown);

    const KeyBindings unbound = KeyBindings::build({{"quit", {}}}).bindings;
    CHECK_FALSE(unbound.resolve(Normal, key("q")));
    CHECK(unbound.resolve(Dialog, key("q")) == Back);
    CHECK(unbound.label(Quit).empty());
}

TEST_CASE("an unknown action is ignored with a warning") {
    const KeyBindings::Built built = KeyBindings::build({{"refresh", {"z"}}, {"move_down", {"F12"}}});

    CHECK(built.warnings == std::vector<std::string>{"Ignoring unknown keybinding action 'refresh'"});
    CHECK_FALSE(built.bindings.resolve(Normal, key("z")));
    CHECK(built.bindings.resolve(Normal, key("F12")) == MoveDown);
}

TEST_CASE("a key that cannot be parsed binds nothing and is warned about") {
    const KeyBindings::Built built = KeyBindings::build({{"quit", {"Hyper+q", "Ctrl+c"}}});

    CHECK(built.warnings == std::vector<std::string>{"Ignoring invalid key 'Hyper+q' for keybinding action 'quit'"});
    CHECK(built.bindings.resolve(Normal, key("Ctrl+c")) == Quit);
}

TEST_CASE("a key of two actions goes to the one whose name sorts first, with a warning") {
    const KeyBindings::Built built = KeyBindings::build({{"quit", {"P"}}});

    CHECK(built.warnings ==
          std::vector<std::string>{
                  "Keybinding conflict in Normal context: 'P' is bound to both PauseAll and Quit; keeping PauseAll"});
    CHECK(built.bindings.resolve(Normal, key("P")) == PauseAll);
    CHECK(built.bindings.label(Quit) == "P");
}

TEST_CASE("a key that is listed twice for one action is no conflict") {
    CHECK(KeyBindings::build({{"quit", {"q", "q"}}}).warnings.empty());
}

TEST_CASE("a key that a terminal cannot report is warned about") {
    const KeyBindings::Built built = KeyBindings::build({{"quit", {"Ctrl+i"}}});
    CHECK(built.warnings ==
          std::vector<std::string>{"Key 'Ctrl+i' for keybinding action 'quit' cannot be reported by a terminal"});

    for (const std::string_view text : {"Ctrl+m", "Ctrl+[", "Ctrl+1", "Ctrl+Z", "Ctrl+Shift+x", "Shift+a",
                                        "Shift+Enter", "Ctrl+Backspace", "Alt+Space"}) {
        CAPTURE(text);
        CHECK(KeyBindings::build({{"quit", {std::string(text)}}}).warnings.size() == 1);
    }
    for (const std::string_view text :
         {"Ctrl+Space", "Ctrl+h", "Ctrl+j", "Ctrl+Alt+x", "Alt+A", "Ctrl+Up", "Shift+Tab", "Shift+F5"}) {
        CAPTURE(text);
        CHECK(KeyBindings::build({{"focus_prev_pane", {}}, {"quit", {std::string(text)}}}).warnings.empty());
    }
}

TEST_CASE("Escape that nothing else has is back everywhere but on the main screen") {
    const KeyBindings without_back = KeyBindings::build({{"back", {}}}).bindings;
    for (const KeyContext context : {Settings, Menu, Dialog, Help}) {
        CHECK(without_back.resolve(context, named(KeyCode::Escape)) == Back);
    }
    CHECK(without_back.resolve(Normal, named(KeyCode::Escape)) == DeselectAll);
    CHECK_FALSE(without_back.resolve(Dialog, named(KeyCode::Escape, false, true)));

    CHECK_FALSE(KeyBindings::build({{"deselect_all", {}}}).bindings.resolve(Normal, named(KeyCode::Escape)));
    const KeyBindings taken = KeyBindings::build({{"back", {}}, {"move_up", {"Esc"}}}).bindings;
    CHECK(taken.resolve(Dialog, named(KeyCode::Escape)) == MoveUp);
}

TEST_CASE("reload_config gives way on the main screen to an action that has its key there") {
    const KeyBindings::Built built = KeyBindings::build({{"resume_all", {"R"}}});

    CHECK(built.warnings.empty());
    CHECK(built.bindings.resolve(Normal, key("R")) == ResumeAll);
    CHECK(built.bindings.resolve(Settings, key("R")) == ReloadConfig);
}

TEST_CASE("the spellings of the documentation are read") {
    struct Case {
        std::string_view text;
        std::optional<KeyPress> expected;
    };
    const std::vector<Case> cases{
            {"j", character(U'j')},
            {"G", character(U'G')},
            {"あ", character(U'あ')},
            {"Enter", named(KeyCode::Enter)},
            {"RETURN", named(KeyCode::Enter)},
            {"Space", character(U' ')},
            {"Tab", named(KeyCode::Tab)},
            {"BackTab", named(KeyCode::BackTab)},
            {"Shift+Tab", named(KeyCode::BackTab)},
            {"Shift+BackTab", named(KeyCode::BackTab)},
            {"Ctrl+Shift+Tab", named(KeyCode::BackTab, true)},
            {"Escape", named(KeyCode::Escape)},
            {"esc", named(KeyCode::Escape)},
            {"Backspace", named(KeyCode::Backspace)},
            {"Up", named(KeyCode::Up)},
            {"Down", named(KeyCode::Down)},
            {"Left", named(KeyCode::Left)},
            {"Right", named(KeyCode::Right)},
            {"Home", named(KeyCode::Home)},
            {"End", named(KeyCode::End)},
            {"PageUp", named(KeyCode::PageUp)},
            {"pagedown", named(KeyCode::PageDown)},
            {"Delete", named(KeyCode::Delete)},
            {"DEL", named(KeyCode::Delete)},
            {"Insert", named(KeyCode::Insert)},
            {"ins", named(KeyCode::Insert)},
            {"F1", named(KeyCode::F1)},
            {"f12", named(KeyCode::F12)},
            {"Ctrl+z", character(U'z', true)},
            {" CONTROL+z ", character(U'z', true)},
            {"Ctrl+Alt+Shift+x", character(U'x', true, true, true)},
            {"Shift+A", character(U'A', false, false, true)},
            {"", std::nullopt},
            {"  ", std::nullopt},
            {"+", std::nullopt},
            {"Ctrl+", std::nullopt},
            {"Hyper+x", std::nullopt},
            {"Ctrl+nokey", std::nullopt},
            {"F13", std::nullopt},
            {"ab", std::nullopt},
    };
    for (const Case& c : cases) {
        CAPTURE(c.text);
        CHECK(parseKey(c.text) == c.expected);
    }
}

TEST_CASE("Shift that the key already says does not change what it resolves to") {
    const KeyBindings bindings = KeyBindings::build({}).bindings;

    CHECK(bindings.resolve(Normal, character(U'G', false, false, true)) == MoveToBottom);
    CHECK(bindings.resolve(Normal, named(KeyCode::Tab, false, false, true)) == FocusPrevPane);
    CHECK(bindings.resolve(Normal, named(KeyCode::BackTab, false, false, true)) == FocusPrevPane);
    // A lowercase letter keeps Shift.
    CHECK_FALSE(bindings.resolve(Normal, character(U'g', false, false, true)));
}

TEST_CASE("the shown key of an action is its first that parses, in one spelling") {
    const KeyBindings defaults = KeyBindings::build({}).bindings;
    CHECK(defaults.label(MoveDown) == "j");
    CHECK(defaults.label(Back) == "Esc");
    CHECK(defaults.label(FocusPrevPane) == "Shift+Tab");
    CHECK(defaults.label(ToggleSelection) == "Space");

    CHECK(KeyBindings::build({{"undo", {"nokey", "control+pageup"}}}).bindings.label(Undo) == "Ctrl+PageUp");
}

TEST_CASE("the fixed letters of the menus are free in the default keys") {
    const KeyBindings bindings = KeyBindings::build({}).bindings;

    for (const char32_t letter : {U'f', U'c', U'o', U'p'}) {
        CHECK_FALSE(bindings.resolve(Menu, character(letter)));
    }
}

}  // namespace
}  // namespace dwso
