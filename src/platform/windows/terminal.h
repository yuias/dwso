#ifndef DWSO_PLATFORM_WINDOWS_TERMINAL_H_
#define DWSO_PLATFORM_WINDOWS_TERMINAL_H_

#include <windows.h>

#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "base/error.h"

// The console as a terminal: the modes in which it sends and takes escape sequences, what is typed, and what is drawn.

namespace dwso {

// The mode of the input handle while the terminal is open, made from the one it had: keys, the mouse and a paste come
// as escape sequences, and the console neither edits, echoes nor keeps back any of them.
DWORD inputMode(DWORD found);
// The same for the output handle.
DWORD outputMode(DWORD found);

// The characters that records of ReadConsoleInputW stand for.
std::u16string charactersOf(std::span<const INPUT_RECORD> records);

class Terminal {
public:
    // Opens CONIN$ and CONOUT$, after making a console when the process has none, and shows the other screen. An error
    // when the console knows no escape sequences; nothing is changed then.
    static std::expected<Terminal, Error> open();
    // Gives everything back as it was: the modes, both code pages, the screen and the cursor.
    ~Terminal();
    Terminal(Terminal&&) noexcept;
    Terminal& operator=(Terminal&&) = delete;
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    // Signalled while records wait to be read.
    HANDLE input() const;
    // What waits, without waiting for more; it can be empty.
    std::expected<std::u16string, Error> read();
    // A console that is gone is not reported: the stop event is set then.
    void write(std::string_view text);
    // Of the window in columns and lines, not of the buffer. 0 by 0 when the console does not tell it.
    COORD size() const;

private:
    struct State;
    explicit Terminal(std::unique_ptr<State> state);

    std::unique_ptr<State> state_;
};

}  // namespace dwso

#endif  // DWSO_PLATFORM_WINDOWS_TERMINAL_H_
