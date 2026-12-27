#include "tui/loop.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "tui/input.h"

namespace dwso {

std::expected<void, Error> runLoop(TuiPort& port, TuiScreen& screen, const LoopOptions& options) {
    InputDecoder decoder;
    // When the console will have been silent for long enough to finish what the decoder holds.
    std::optional<std::chrono::steady_clock::time_point> silent_at;
    std::optional<ftxui::Screen> cells;  // kept while the size stays
    std::string written;
    bool changed = true;  // since the last frame
    bool first = true;
    const auto give = [&screen, &changed](const std::vector<InputEvent>& events) {
        for (const InputEvent& event : events) {
            // What was typed behind the key that quit is not run.
            if (screen.ended()) break;
            screen.onInput(event);
            changed = true;
        }
    };

    while (!screen.ended()) {
        if (screen.ready()) {
            const auto [columns, lines] = port.size();
            const bool resized = !cells || cells->dimx() != columns || cells->dimy() != lines;
            if (columns > 0 && lines > 0 && (changed || resized)) {
                if (resized) cells.emplace(columns, lines);
                screen.draw(*cells);
                std::string frame = frameText(*cells, screen.caret());
                if (frame != written) {
                    port.write(frame);
                    written = std::move(frame);
                }
                changed = false;
                if (std::exchange(first, false)) {
                    if (options.first_frame) options.first_frame();
                    if (options.end_after_first_frame) break;
                }
            }
        }

        std::optional<std::chrono::milliseconds> limit;
        if (silent_at) {
            limit = std::max(std::chrono::milliseconds(0),
                             std::chrono::ceil<std::chrono::milliseconds>(*silent_at - port.now()));
        }
        switch (port.wait(limit)) {
            case TuiPort::Woke::Stop: return {};
            case TuiPort::Woke::Events:
                for (const UiEvent& event : port.takeEvents()) {
                    screen.onEvent(event);
                    changed = true;
                }
                break;
            case TuiPort::Woke::Input: {
                const std::expected<std::u16string, Error> units = port.read();
                if (!units) return std::unexpected(units.error());
                // Without a character, such as for a new size of the window, the silence goes on.
                if (units->empty()) break;
                give(decoder.feed(*units));
                silent_at.reset();
                if (const auto wait = decoder.waitLimit()) silent_at = port.now() + *wait;
                break;
            }
            case TuiPort::Woke::TimeOut:
                give(decoder.finish());
                silent_at.reset();
                break;
        }
        for (const std::string& sequence : decoder.takeDropped()) {
            if (options.dropped) options.dropped(sequence);
        }
    }
    return {};
}

std::string frameText(const ftxui::Screen& screen, std::optional<Caret> caret) {
    // Synchronized output, so that a terminal that knows it shows the frame as a whole. The cursor is hidden while the
    // cells are written.
    std::string text = "\033[?2026h\033[?25l\033[H";
    text += screen.ToString();
    if (caret) text += std::format("\033[{};{}H\033[?25h", caret->y + 1, caret->x + 1);
    text += "\033[?2026l";
    return text;
}

}  // namespace dwso
