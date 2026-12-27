#include "platform/windows/terminal.h"

#include <windows.h>

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <string>

namespace dwso {
namespace {

// The record of one key, as ReadConsoleInputW gives it. No test reads a console.
INPUT_RECORD keyRecord(bool down, WORD virtual_key, char16_t unit, DWORD control = 0, WORD repeat = 1) {
    INPUT_RECORD record{};
    record.EventType = KEY_EVENT;
    record.Event.KeyEvent.bKeyDown = down ? TRUE : FALSE;
    record.Event.KeyEvent.wRepeatCount = repeat;
    record.Event.KeyEvent.wVirtualKeyCode = virtual_key;
    record.Event.KeyEvent.uChar.UnicodeChar = static_cast<WCHAR>(unit);
    record.Event.KeyEvent.dwControlKeyState = control;
    return record;
}

TEST_CASE("The terminal takes escape sequences and no line, echo, Ctrl+C or quick edit") {
    const DWORD found = ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT | ENABLE_QUICK_EDIT_MODE |
                        ENABLE_INSERT_MODE;
    CHECK(inputMode(found) ==
          (ENABLE_INSERT_MODE | ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS));
    CHECK(outputMode(ENABLE_WRAP_AT_EOL_OUTPUT) == (ENABLE_WRAP_AT_EOL_OUTPUT | ENABLE_PROCESSED_OUTPUT |
                                                    ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN));
}

TEST_CASE("A held key gives its character as often as it repeats") {
    const std::array records{keyRecord(true, 'A', u'a', 0, 3)};
    CHECK(charactersOf(records) == u"aaa");
}

TEST_CASE("A character that was typed by its number comes with the release of Alt") {
    const std::array records{keyRecord(true, VK_MENU, 0, LEFT_ALT_PRESSED), keyRecord(false, VK_MENU, u'é')};
    CHECK(charactersOf(records) == u"é");
}

TEST_CASE("A character of two units stays both") {
    const std::array records{keyRecord(true, 0, 0xD83D), keyRecord(true, 0, 0xDE00)};
    CHECK(charactersOf(records) == u"\U0001F600");
}

TEST_CASE("A released key and a changed size of the window give nothing") {
    INPUT_RECORD resized{};
    resized.EventType = WINDOW_BUFFER_SIZE_EVENT;
    const std::array records{keyRecord(false, 'A', u'a'), resized};
    CHECK(charactersOf(records).empty());
}

TEST_CASE("Ctrl+Space is kept as NUL, with the key of Ctrl+Space or without a key") {
    const std::array records{keyRecord(true, VK_SPACE, 0, LEFT_CTRL_PRESSED), keyRecord(true, 0, 0)};
    CHECK(charactersOf(records) == std::u16string(2, u'\0'));
}

TEST_CASE("A modifier pressed alone or with another gives nothing") {
    const std::array records{keyRecord(true, VK_SHIFT, 0, SHIFT_PRESSED),
                             keyRecord(true, VK_CONTROL, 0, LEFT_CTRL_PRESSED),
                             keyRecord(true, VK_SHIFT, 0, LEFT_CTRL_PRESSED | SHIFT_PRESSED)};
    CHECK(charactersOf(records).empty());
}

}  // namespace
}  // namespace dwso
