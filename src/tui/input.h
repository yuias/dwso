#ifndef DWSO_TUI_INPUT_H_
#define DWSO_TUI_INPUT_H_

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "tui/keys.h"

// What a console in escape sequence mode sends, read as keys, pasted text and the mouse.

namespace dwso {
namespace input {

struct Paste {
    std::string text{};  // with "\n" for each line break
    // The paste was longer than InputDecoder::kMaxPasteBytes: nothing of it is here.
    bool too_large = false;

    bool operator==(const Paste&) const = default;
};

// Presses only.
struct Mouse {
    enum class Kind { Left, Right, WheelUp, WheelDown } kind{};
    int x = 0;  // column, from 0
    int y = 0;  // line, from 0

    bool operator==(const Mouse&) const = default;
};

}  // namespace input

using InputEvent = std::variant<KeyPress, input::Paste, input::Mouse>;

class InputDecoder {
public:
    static constexpr size_t kMaxPasteBytes = 1024 * 1024;  // of UTF-8, as the clipboard is read
    // The parts of a sequence arrive together, so that an ESC with nothing behind it for this time is the Escape key.
    static constexpr std::chrono::milliseconds kSequenceWait{20};
    // A paste whose end mark has not come after this time of silence has none. Longer than kSequenceWait, because the
    // rest of a paste would be read as keys if it came after it.
    static constexpr std::chrono::milliseconds kPasteWait{1000};

    // A sequence, a paste or a pair of units may continue in the next call.
    std::vector<InputEvent> feed(std::u16string_view units);
    // How long the console has to be silent before finish() is called; nothing when no sequence or paste is open. The
    // time counts from the last input: something else that happens does not start it again.
    std::optional<std::chrono::milliseconds> waitLimit() const;
    // Nothing more came: a lone ESC is Escape, a sequence or a paste that was cut is dropped.
    std::vector<InputEvent> finish();
    // The sequences that mean nothing here, for the log. They have nothing that was typed or pasted.
    std::vector<std::string> takeDropped();

private:
    enum class State { Ground, Escape, Csi, Ss3, MouseBytes, Paste };

    void take(char16_t unit, std::vector<InputEvent>& events);
    void takeCharacter(char16_t unit, std::vector<InputEvent>& events);
    void takePasted(char16_t unit, std::vector<InputEvent>& events);
    void keepPasted(std::u16string_view units);
    // The sequence that ends with `last` is complete.
    void endSequence(char last, std::vector<InputEvent>& events);
    void drop(std::string sequence);

    State state_ = State::Ground;
    std::string parameters_{};  // of a sequence
    bool overlong_ = false;     // the sequence has more of them than any that means something
    int mouse_bytes_ = 0;       // that are left of a mouse report in the old form
    char16_t high_ = 0;         // the first unit of a pair
    bool alt_ = false;          // an ESC came before the character
    std::u16string paste_{};
    size_t end_matched_ = 0;  // units of the end mark of a paste
    bool too_large_ = false;
    std::vector<std::string> dropped_{};
};

}  // namespace dwso

#endif  // DWSO_TUI_INPUT_H_
