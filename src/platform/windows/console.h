#ifndef DWSO_PLATFORM_WINDOWS_CONSOLE_H_
#define DWSO_PLATFORM_WINDOWS_CONSOLE_H_

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <string_view>

// The output of a console program, where the error that ends its start is told, and the ways in which Windows asks it
// to end.

namespace dwso {

// Writes UTF-8 text: to a console as UTF-16, so that its code page does not matter and is not changed, and to a pipe
// or a file as it is, with one write and no buffer, because readers wait for single lines. True also for a null or
// invalid handle, which is what a process without that stream has. False when the reader has closed. Throws
// std::system_error when the write fails for another reason, such as a full disk.
bool writeText(HANDLE output, std::string_view text);

// To a console, as UTF-16. False when it cannot be written, which means that the console is gone.
bool writeConsole(HANDLE console, std::string_view text);

// To standard output, as writeText.
bool writeOutput(std::string_view text);

// To standard error. It throws nothing, because there is nowhere to report that it cannot be written.
void writeError(std::string_view text) noexcept;

// What a process can see of its console and of standard error.
struct StdioFacts {
    bool stderr_valid = false;       // standard error is there and of a known kind
    bool stderr_is_console = false;  // not a pipe, a file or NUL
    uint32_t console_processes = 0;  // that share the console; 0 without one
    bool console_window = false;     // the console has a window
};

enum class ErrorSink { Stderr, MessageBox };

// A message box waits for a click, so it is taken only when nobody would see standard error: nothing redirects it, and
// the console is one of this process alone with a window, or there is none.
ErrorSink errorSink(const StdioFacts& facts);

// The sink from the moment the process gives up its console: standard error only where it does not lead there.
ErrorSink sinkWithoutConsole(const StdioFacts& facts);

// Of this process.
StdioFacts stdioFacts();

// Frees the console, so that Ctrl+C or closing the terminal does not end the process, and clears the standard handles
// that led to it. Gives the sink from now on.
ErrorSink detachConsole();

// Writes the message as a line to standard error, or shows it in a message box and returns when that is closed.
void showError(ErrorSink sink, std::string_view message) noexcept;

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
    // The event itself, to wait for it together with other things.
    HANDLE handle() const;
};

}  // namespace dwso

#endif  // DWSO_PLATFORM_WINDOWS_CONSOLE_H_
