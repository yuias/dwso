#include "platform/windows/terminal.h"

#include <windows.h>

#include <wil/resource.h>

#include <algorithm>
#include <array>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "platform/windows/console.h"

namespace dwso {
namespace {

// The other screen, no wrapping at the end of a line, reports of the mouse, and marks around a paste.
constexpr std::string_view kEnter = "\033[?1049h\033[?7l\033[?1000h\033[?1006h\033[?2004h";
// Undoes kEnter in reverse order. A frame hides the cursor, so it is shown again.
constexpr std::string_view kLeave = "\033[?2004l\033[?1006l\033[?1000l\033[?7h\033[?25h\033[?1049l";

// Keys that make no character and are held while another one is pressed.
bool isModifier(WORD key) {
    switch (key) {
        case VK_SHIFT:
        case VK_CONTROL:
        case VK_MENU:
        case VK_CAPITAL:
        case VK_NUMLOCK:
        case VK_SCROLL:
        case VK_LWIN:
        case VK_RWIN: return true;
        default: return false;
    }
}

Error lastError(std::string_view what) {
    const std::error_code code(static_cast<int>(GetLastError()), std::system_category());
    return {.message = std::string(what) + ": " + errorText(code)};
}

}  // namespace

DWORD inputMode(DWORD found) {
    constexpr DWORD kSet = ENABLE_VIRTUAL_TERMINAL_INPUT | ENABLE_WINDOW_INPUT | ENABLE_EXTENDED_FLAGS;
    // Without processed input Ctrl+C is a key. Quick edit would keep the mouse for selecting.
    constexpr DWORD kCleared = ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT | ENABLE_QUICK_EDIT_MODE;
    return (found | kSet) & ~kCleared;
}

DWORD outputMode(DWORD found) {
    return found | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN;
}

std::u16string charactersOf(std::span<const INPUT_RECORD> records) {
    std::u16string units;
    for (const INPUT_RECORD& record : records) {
        // A changed size of the window gives nothing: it only wakes the reader, which asks for the size itself.
        if (record.EventType != KEY_EVENT) continue;
        const KEY_EVENT_RECORD& key = record.Event.KeyEvent;
        const auto unit = static_cast<char16_t>(key.uChar.UnicodeChar);
        if (!key.bKeyDown) {
            // A character that was typed by its number comes with the release of Alt.
            if (key.wVirtualKeyCode == VK_MENU && unit != 0) units += unit;
            continue;
        }
        if (unit == 0) {
            // Ctrl+Space is NUL, which the console sends without a key or with Ctrl held. Any other press without a
            // character is of a modifier or of a key that means nothing here.
            const bool ctrl = (key.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
            const bool alt = (key.dwControlKeyState & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED)) != 0;
            if (key.wVirtualKeyCode != 0 && (!ctrl || alt || isModifier(key.wVirtualKeyCode))) continue;
        }
        units.append(key.wRepeatCount, unit);
    }
    return units;
}

struct Terminal::State {
    wil::unique_hfile input{};
    wil::unique_hfile output{};
    DWORD found_input = 0;
    DWORD found_output = 0;
    UINT found_input_page = 0;
    UINT found_output_page = 0;
    bool made_console = false;
    bool output_changed = false;
    bool input_changed = false;  // the last step of opening, so it also means that the other screen is shown

    State() = default;
    State(const State&) = delete;
    State& operator=(const State&) = delete;

    ~State() {
        if (input_changed) {
            writeConsole(output.get(), kLeave);
            // Quick edit is only taken with the extended flags.
            SetConsoleMode(input.get(), found_input | ENABLE_EXTENDED_FLAGS);
            // Creating a screen to draw on switches both code pages to UTF-8.
            SetConsoleCP(found_input_page);
            SetConsoleOutputCP(found_output_page);
        }
        if (output_changed) SetConsoleMode(output.get(), found_output);
        if (made_console) {
            input.reset();
            output.reset();
            detachConsole();
        }
    }
};

std::expected<Terminal, Error> Terminal::open() {
    auto state = std::make_unique<State>();
    // Fails when the process has a console, which is the usual case.
    state->made_console = AllocConsole() != FALSE;
    const auto openConsole = [](const wchar_t* name) {
        return CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    };
    state->input.reset(openConsole(L"CONIN$"));
    if (!state->input) return std::unexpected(lastError("cannot open the console"));
    state->output.reset(openConsole(L"CONOUT$"));
    if (!state->output) return std::unexpected(lastError("cannot open the console"));
    if (!GetConsoleMode(state->input.get(), &state->found_input) ||
        !GetConsoleMode(state->output.get(), &state->found_output)) {
        return std::unexpected(lastError("cannot open the console"));
    }
    state->found_input_page = GetConsoleCP();
    state->found_output_page = GetConsoleOutputCP();

    const Error refused{
            .message =
                    "this console cannot show the terminal interface; use Windows Terminal, or start dwso without "
                    "--tui"};
    if (!SetConsoleMode(state->output.get(), outputMode(state->found_output))) return std::unexpected(refused);
    state->output_changed = true;
    if (!SetConsoleMode(state->input.get(), inputMode(state->found_input))) return std::unexpected(refused);
    state->input_changed = true;

    Terminal terminal(std::move(state));
    terminal.write(kEnter);
    return terminal;
}

Terminal::Terminal(std::unique_ptr<State> state) : state_(std::move(state)) {}

Terminal::~Terminal() = default;

Terminal::Terminal(Terminal&&) noexcept = default;

HANDLE Terminal::input() const { return state_->input.get(); }

std::expected<std::u16string, Error> Terminal::read() {
    std::u16string units;
    std::array<INPUT_RECORD, 256> records{};
    while (true) {
        DWORD waiting = 0;
        if (!GetNumberOfConsoleInputEvents(input(), &waiting)) {
            return std::unexpected(lastError("cannot read the console"));
        }
        // ReadConsoleInputW would wait for a record.
        if (waiting == 0) return units;
        DWORD count = 0;
        if (!ReadConsoleInputW(input(), records.data(), std::min(waiting, static_cast<DWORD>(records.size())),
                               &count)) {
            return std::unexpected(lastError("cannot read the console"));
        }
        units += charactersOf(std::span(records).first(count));
    }
}

void Terminal::write(std::string_view text) { writeConsole(state_->output.get(), text); }

COORD Terminal::size() const {
    CONSOLE_SCREEN_BUFFER_INFO info{};
    if (!GetConsoleScreenBufferInfo(state_->output.get(), &info)) return {};
    return {.X = static_cast<SHORT>(info.srWindow.Right - info.srWindow.Left + 1),
            .Y = static_cast<SHORT>(info.srWindow.Bottom - info.srWindow.Top + 1)};
}

}  // namespace dwso
