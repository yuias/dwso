#ifndef DWSO_TUI_LOOP_H_
#define DWSO_TUI_LOOP_H_

#include <chrono>
#include <expected>
#include <ftxui/screen/screen.hpp>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "contract/event.h"
#include "tui/tui_screen.h"

// The loop of the terminal interface: it waits for the core and the console, gives the screen what came, and writes a
// frame when it is another one.

namespace dwso {

// What the loop asks of the outside. The program has the real one, tests give their own.
class TuiPort {
public:
    enum class Woke { Stop, Events, Input, TimeOut };
    virtual ~TuiPort() = default;
    // Returns with the first of these that is ready, in this order; TimeOut when none was within `limit`.
    virtual Woke wait(std::optional<std::chrono::milliseconds> limit) = 0;
    // The events of the core that came since the last call.
    virtual std::vector<UiEvent> takeEvents() = 0;
    // What the console sent, without waiting for more; it can be empty.
    virtual std::expected<std::u16string, Error> read() = 0;
    virtual std::pair<int, int> size() = 0;  // columns, lines
    virtual void write(std::string_view frame) = 0;
    virtual std::chrono::steady_clock::time_point now() = 0;
};

struct LoopOptions {
    std::function<void()> first_frame{};  // called when it has been written
    bool end_after_first_frame = false;
    // Gets the sequences of the console that mean nothing here, for the log.
    std::function<void(std::string_view)> dropped{};
};

// Runs until the screen has ended or the port says Stop. An error when the input cannot be read.
std::expected<void, Error> runLoop(TuiPort& port, TuiScreen& screen, const LoopOptions& options);

// What draws the frame on a terminal, in one write: the cells from the first one on, then the cursor at the caret, or
// hidden without one.
std::string frameText(const ftxui::Screen& screen, std::optional<Caret> caret);

}  // namespace dwso

#endif  // DWSO_TUI_LOOP_H_
