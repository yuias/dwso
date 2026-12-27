#ifndef DWSO_TESTS_TUI_SCREEN_FIXTURE_H_
#define DWSO_TESTS_TUI_SCREEN_FIXTURE_H_

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/uuid.h"
#include "contract/event.h"
#include "contract/intent.h"
#include "contract/snapshot.h"
#include "front/command.h"
#include "support/mock_data.h"
#include "tui/tui_screen.h"

// The main screen of the terminal interface drawn into cells of a fixed size. Nothing is written to a console.

namespace dwso::tui_test {

// Creating a Screen or a colour of FTXUI switches the console to UTF-8 and turns on escape sequences, and FTXUI leaves
// it like that. The console belongs to whoever runs the tests.
class ConsoleRestorer {
public:
    ConsoleRestorer() : has_mode_(GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode_) != 0) {}
    ~ConsoleRestorer() {
        SetConsoleOutputCP(output_code_page_);
        SetConsoleCP(input_code_page_);
        if (has_mode_) SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), mode_);
    }
    ConsoleRestorer(const ConsoleRestorer&) = delete;
    ConsoleRestorer& operator=(const ConsoleRestorer&) = delete;

private:
    UINT output_code_page_ = GetConsoleOutputCP();
    UINT input_code_page_ = GetConsoleCP();
    DWORD mode_ = 0;
    bool has_mode_;
};

class RecordingHost : public CommandHost {
public:
    void send(Intent intent) override { sent.push_back(std::move(intent)); }
    std::expected<UrlInput, ClipboardError> readUrls() override { return clipboard; }
    bool writeClipboard(std::string_view text) override {
        written = text;
        return true;
    }

    std::vector<Intent> sent{};
    std::string written{};  // to the clipboard
    std::expected<UrlInput, ClipboardError> clipboard = PastedData{};
};

// A place of the frame, in cells.
struct Place {
    int x = 0;
    int y = 0;
};

// A row of a list that a test makes itself.
inline Row makeRow(int number, std::string name) {
    Row row;
    row.id.bytes[13] = static_cast<uint8_t>(number >> 8);
    row.id.bytes[14] = static_cast<uint8_t>(number);
    row.id.bytes[15] = 1;
    row.url = "https://example.com/" + name;
    row.name = std::move(name);
    return row;
}

// The mock data with `count` downloads in the default folder, named `file-0000.bin` and so on.
inline Snapshot longSnapshot(int count) {
    Snapshot snapshot = mockSnapshot();
    std::vector<Row>& rows = snapshot.folders[2].rows;
    rows.clear();
    for (int i = 0; i < count; ++i) {
        const std::string number = std::to_string(i);
        rows.push_back(makeRow(i, "file-" + std::string(4 - number.size(), '0') + number + ".bin"));
    }
    return snapshot;
}

class Fixture {
public:
    void show(const Snapshot& snapshot) {
        screen.onEvent(ui_event::SnapshotChanged{.snapshot = std::make_shared<const Snapshot>(snapshot)});
    }

    void press(char32_t character) { screen.onInput(KeyPress{.code = KeyCode::Character, .character = character}); }
    void press(KeyCode code) { screen.onInput(KeyPress{.code = code}); }
    void pressCtrl(char32_t character) {
        screen.onInput(KeyPress{.code = KeyCode::Character, .character = character, .ctrl = true});
    }

    // Shows the first folder of the mock data, which has the Japanese name, with the cursor in the list.
    void showMovies() {
        press(U'h');
        press(U'g');
        press(U'l');
    }

    // Shows History, with the cursor in the list.
    void showHistory() {
        press(U'h');
        press(U'G');
        press(U'l');
    }

    void type(std::u32string_view text) {
        for (const char32_t character : text) press(character);
    }

    void draw(int width = 120, int height = 40) {
        frame = ftxui::Screen(width, height);
        screen.draw(frame);
    }

    // What the line of the frame shows, and the column of each of its bytes.
    std::pair<std::string, std::vector<int>> lineAt(int y) const {
        std::string text;
        std::vector<int> columns;
        for (int x = 0; x < frame.dimx(); ++x) {
            const std::string& character = frame.CellAt(x, y).character;
            const std::string shown = character.empty() ? " " : character;
            text += shown;
            columns.insert(columns.end(), shown.size(), x);
            // The second cell of a character of two columns.
            if (ftxui::string_width(shown) == 2) ++x;
        }
        return {text, columns};
    }
    std::string line(int y) const { return lineAt(y).first; }
    std::string text() const {
        std::string all;
        for (int y = 0; y < frame.dimy(); ++y) all += line(y) + '\n';
        return all;
    }

    // The first place from the top where the text is shown.
    std::optional<Place> find(std::string_view text) const {
        for (int y = 0; y < frame.dimy(); ++y) {
            const auto [shown, columns] = lineAt(y);
            const size_t at = shown.find(text);
            if (at != std::string::npos) return Place{.x = columns[at], .y = y};
        }
        return std::nullopt;
    }

    void mouse(input::Mouse::Kind kind, Place place) {
        screen.onInput(input::Mouse{.kind = kind, .x = place.x, .y = place.y});
    }

    template <class T>
    std::vector<T> sent() const {
        std::vector<T> found;
        for (const Intent& intent : host.sent) {
            if (const T* const of_kind = std::get_if<T>(&intent)) found.push_back(*of_kind);
        }
        return found;
    }

    // Constructed first and destroyed last.
    ConsoleRestorer restore_console{};
    RecordingHost host{};
    std::vector<std::string> warnings{};
    TuiScreen screen{host, {.version = "0.0.0", .pipe = "pipe"}, [this](std::string_view warning) {
                         warnings.emplace_back(warning);
                     }};
    ftxui::Screen frame{1, 1};
};

}  // namespace dwso::tui_test

#endif  // DWSO_TESTS_TUI_SCREEN_FIXTURE_H_
