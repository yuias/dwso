#ifndef DWSO_PLATFORM_WINDOWS_CONSOLE_H_
#define DWSO_PLATFORM_WINDOWS_CONSOLE_H_

#include <windows.h>

#include <chrono>
#include <string_view>

// The output of a console program, and the ways in which Windows asks it to end.

namespace dwso {

// Writes UTF-8 text: to a console as UTF-16, so that its code page does not matter and is not changed, and to a pipe
// or a file as it is, with one write and no buffer, because readers wait for single lines. True also for a null or
// invalid handle, which is what a process without that stream has. False when the reader has closed. Throws
// std::system_error when the write fails for another reason, such as a full disk.
bool writeText(HANDLE output, std::string_view text);

// To standard output, as writeText.
bool writeOutput(std::string_view text);

// To standard error. It throws nothing, because there is nowhere to report that it cannot be written.
void writeError(std::string_view text) noexcept;

// Set when the program is asked to end: by Ctrl+C, Ctrl+Break, the closing of the console window, the log-off and the
// shutdown of Windows, and by set(). There is one at a time in a process.
//
// A second Ctrl+C or Ctrl+Break ends the process at once. Windows ends the process when the handler of the other
// events returns, about 5 seconds after them, so that handler never returns: the program has that long to end.
class StopEvent {
public:
    StopEvent();  // throws std::system_error when Windows refuses the handler
    ~StopEvent();
    StopEvent(const StopEvent&) = delete;
    StopEvent& operator=(const StopEvent&) = delete;

    // From any thread.
    void set();
    void wait() const;
    // False when the time ran out first.
    bool waitFor(std::chrono::milliseconds limit) const;
};

}  // namespace dwso

#endif  // DWSO_PLATFORM_WINDOWS_CONSOLE_H_
