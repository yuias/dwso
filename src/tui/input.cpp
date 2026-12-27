#include "tui/input.h"

#include <charconv>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "base/utf.h"

namespace dwso {
namespace {

constexpr char16_t kEscape = 0x1B;
constexpr std::u16string_view kPasteEnd = u"\033[201~";
// No sequence that means something is nearly as long.
constexpr size_t kMaxParameters = 32;
// The list is for the log, so more of one read says nothing new.
constexpr size_t kMaxDropped = 16;

KeyPress keyOf(char32_t code) {
    if (code == 0) return {.code = KeyCode::Character, .character = U' ', .ctrl = true};
    if (code == U'\t') return {.code = KeyCode::Tab};
    if (code == U'\r') return {.code = KeyCode::Enter};
    if (code == 0x7F) return {.code = KeyCode::Backspace};
    // Ctrl with a letter gives the place of the letter in the alphabet, and Ctrl with one of \ ] ^ _ the values after.
    if (code < 0x20)
        return {.code = KeyCode::Character, .character = code + (code <= 26 ? U'a' - 1 : 0x40), .ctrl = true};
    return {.code = KeyCode::Character, .character = code};
}

// The numbers of a sequence, which `;` separates. Nothing when it has anything else.
std::optional<std::vector<int>> numbersOf(std::string_view parameters) {
    std::vector<int> numbers;
    if (parameters.empty()) return numbers;
    const char* at = parameters.data();
    const char* const end = at + parameters.size();
    while (true) {
        int number = 0;
        const auto [stopped, error] = std::from_chars(at, end, number);
        if (error != std::errc() || number < 0) return std::nullopt;
        numbers.push_back(number);
        if (stopped == end) return numbers;
        if (*stopped != ';') return std::nullopt;
        at = stopped + 1;
    }
}

// The key of `ESC[<number>~`.
std::optional<KeyCode> numberedKey(int number) {
    switch (number) {
        case 1:
        case 7: return KeyCode::Home;
        case 2: return KeyCode::Insert;
        case 3: return KeyCode::Delete;
        case 4:
        case 8: return KeyCode::End;
        case 5: return KeyCode::PageUp;
        case 6: return KeyCode::PageDown;
        case 11: return KeyCode::F1;
        case 12: return KeyCode::F2;
        case 13: return KeyCode::F3;
        case 14: return KeyCode::F4;
        case 15: return KeyCode::F5;
        case 17: return KeyCode::F6;
        case 18: return KeyCode::F7;
        case 19: return KeyCode::F8;
        case 20: return KeyCode::F9;
        case 21: return KeyCode::F10;
        case 23: return KeyCode::F11;
        case 24: return KeyCode::F12;
        default: return std::nullopt;
    }
}

// The key of a sequence that ends with a letter.
std::optional<KeyCode> letterKey(char letter) {
    switch (letter) {
        case 'A': return KeyCode::Up;
        case 'B': return KeyCode::Down;
        case 'C': return KeyCode::Right;
        case 'D': return KeyCode::Left;
        case 'F': return KeyCode::End;
        case 'H': return KeyCode::Home;
        case 'P': return KeyCode::F1;
        case 'Q': return KeyCode::F2;
        case 'R': return KeyCode::F3;
        case 'S': return KeyCode::F4;
        default: return std::nullopt;
    }
}

// The key of `ESC[` or `ESCO`, the parameters and the last character.
std::optional<KeyPress> sequenceKey(bool csi, std::string_view parameters, char last) {
    const std::optional<std::vector<int>> numbers = numbersOf(parameters);
    if (!numbers || numbers->size() > 2) return std::nullopt;
    // 1 plus 1 for Shift, 2 for Alt and 4 for Ctrl.
    const int modifiers = numbers->size() == 2 ? (*numbers)[1] : 1;
    if (modifiers < 1 || modifiers > 8) return std::nullopt;

    std::optional<KeyCode> code;
    if (last == '~') {
        if (csi && !numbers->empty()) code = numberedKey(numbers->front());
    } else if (numbers->empty() || numbers->front() == 1) {
        // Z is Shift+Tab, which is a key of its own.
        code = csi && last == 'Z' ? std::optional(KeyCode::BackTab) : letterKey(last);
    }
    if (!code) return std::nullopt;
    const int bits = modifiers - 1;
    return KeyPress{.code = *code,
                    .ctrl = (bits & 4) != 0,
                    .alt = (bits & 2) != 0,
                    .shift = (bits & 1) != 0 && *code != KeyCode::BackTab};
}

// A report of `ESC[<button;x;y` and M for a press or m for a release. Nothing when it is none.
std::optional<std::vector<int>> mouseNumbers(std::string_view parameters) {
    std::optional<std::vector<int>> numbers = numbersOf(parameters.substr(1));
    if (!numbers || numbers->size() != 3 || (*numbers)[1] < 1 || (*numbers)[2] < 1) return std::nullopt;
    return numbers;
}

std::optional<input::Mouse::Kind> pressedButton(int button) {
    // 4, 8 and 16 are Shift, Alt and Ctrl.
    switch (button & ~(4 | 8 | 16)) {
        case 0: return input::Mouse::Kind::Left;
        case 2: return input::Mouse::Kind::Right;
        case 64: return input::Mouse::Kind::WheelUp;
        case 65: return input::Mouse::Kind::WheelDown;
        default: return std::nullopt;
    }
}

std::string withLineFeeds(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\r') {
            result += text[i];
        } else if (i + 1 == text.size() || text[i + 1] != '\n') {
            result += '\n';
        }
    }
    return result;
}

}  // namespace

std::vector<InputEvent> InputDecoder::feed(std::u16string_view units) {
    std::vector<InputEvent> events;
    for (const char16_t unit : units) take(unit, events);
    return events;
}

std::optional<std::chrono::milliseconds> InputDecoder::waitLimit() const {
    if (state_ == State::Ground) return std::nullopt;
    return state_ == State::Paste ? kPasteWait : kSequenceWait;
}

std::vector<InputEvent> InputDecoder::finish() {
    std::vector<InputEvent> events;
    const State state = std::exchange(state_, State::Ground);
    switch (state) {
        case State::Ground: break;
        case State::Escape: events.emplace_back(KeyPress{.code = KeyCode::Escape}); break;
        case State::Csi:
        case State::Ss3:
            if (parameters_.empty()) {
                // With nothing behind it, this is what Alt with `[` or `O` sends.
                const char32_t character = state == State::Csi ? U'[' : U'O';
                events.emplace_back(KeyPress{.code = KeyCode::Character, .character = character, .alt = true});
            } else {
                drop("a cut sequence");
            }
            break;
        case State::MouseBytes: drop("a cut mouse report"); break;
        case State::Paste:
            drop("a paste without its end mark");
            paste_.clear();
            paste_.shrink_to_fit();
            break;
    }
    return events;
}

std::vector<std::string> InputDecoder::takeDropped() { return std::exchange(dropped_, {}); }

void InputDecoder::take(char16_t unit, std::vector<InputEvent>& events) {
    switch (state_) {
        case State::Ground: break;
        case State::Paste: takePasted(unit, events); return;
        case State::Escape:
            if (unit == u'[' || unit == u'O') {
                state_ = unit == u'[' ? State::Csi : State::Ss3;
                parameters_.clear();
                overlong_ = false;
                return;
            }
            if (unit == kEscape) {
                events.emplace_back(KeyPress{.code = KeyCode::Escape});
                return;
            }
            state_ = State::Ground;
            alt_ = true;
            break;
        case State::Csi:
        case State::Ss3:
            if (unit >= 0x20 && unit <= 0x3F) {
                if (parameters_.size() < kMaxParameters) {
                    parameters_ += static_cast<char>(unit);
                } else {
                    overlong_ = true;
                }
                return;
            }
            if (unit >= 0x40 && unit <= 0x7E) {
                endSequence(static_cast<char>(unit), events);
                return;
            }
            // No sequence has this unit, so it was cut, and the unit is read for itself.
            drop("a cut sequence");
            state_ = State::Ground;
            break;
        case State::MouseBytes:
            if (unit >= 0x20) {
                if (--mouse_bytes_ == 0) {
                    drop("a mouse report in the old form");
                    state_ = State::Ground;
                }
                return;
            }
            drop("a cut mouse report");
            state_ = State::Ground;
            break;
    }
    takeCharacter(unit, events);
}

void InputDecoder::takeCharacter(char16_t unit, std::vector<InputEvent>& events) {
    char32_t code = unit;
    const bool low = unit >= 0xDC00 && unit <= 0xDFFF;
    if (const char16_t high = std::exchange(high_, u'\0'); high != 0) {
        if (low) {
            code = 0x10000 + ((char32_t{high} - 0xD800) << 10) + (char32_t{unit} - 0xDC00);
        } else {
            alt_ = false;  // it belonged to the half pair, which is dropped
        }
    }
    if (code >= 0xD800 && code <= 0xDBFF) {
        high_ = unit;
        return;
    }
    if (code == kEscape) {
        state_ = State::Escape;
        alt_ = false;
        return;
    }
    const bool alt = std::exchange(alt_, false);
    // Half a pair and the C1 controls are no characters.
    if ((code >= 0xDC00 && code <= 0xDFFF) || (code >= 0x80 && code <= 0x9F)) return;
    KeyPress key = keyOf(code);
    key.alt = alt;
    events.emplace_back(key);
}

void InputDecoder::endSequence(char last, std::vector<InputEvent>& events) {
    const bool csi = state_ == State::Csi;
    state_ = State::Ground;
    if (overlong_) {
        drop("an overlong sequence");
        return;
    }
    const std::string sequence = (csi ? "ESC[" : "ESCO") + parameters_ + last;
    if (csi && last == 'M' && parameters_.empty()) {
        // A console that does not know the form that was asked for sends three characters after this.
        state_ = State::MouseBytes;
        mouse_bytes_ = 3;
    } else if (csi && (last == 'M' || last == 'm') && parameters_.starts_with('<')) {
        const std::optional<std::vector<int>> numbers = mouseNumbers(parameters_);
        if (!numbers) {
            drop(sequence);
        } else if (const auto kind = pressedButton(numbers->front()); kind && last == 'M') {
            events.emplace_back(input::Mouse{.kind = *kind, .x = (*numbers)[1] - 1, .y = (*numbers)[2] - 1});
        }
    } else if (csi && last == '~' && parameters_ == "200") {
        state_ = State::Paste;
        paste_.clear();
        end_matched_ = 0;
        too_large_ = false;
    } else if (const std::optional<KeyPress> key = sequenceKey(csi, parameters_, last)) {
        events.emplace_back(*key);
    } else {
        drop(sequence);
    }
}

void InputDecoder::takePasted(char16_t unit, std::vector<InputEvent>& events) {
    if (unit != kPasteEnd[end_matched_]) {
        // What looked like the start of the end mark is text. Only its first unit is an ESC, so a new match can only
        // start at this unit.
        keepPasted(kPasteEnd.substr(0, end_matched_));
        end_matched_ = 0;
        if (unit != kPasteEnd.front()) {
            keepPasted({&unit, 1});
            return;
        }
    }
    if (++end_matched_ < kPasteEnd.size()) return;

    state_ = State::Ground;
    input::Paste paste{.too_large = too_large_};
    if (!paste.too_large) {
        const std::string text = toUtf8(paste_);
        paste.too_large = text.size() > kMaxPasteBytes;
        if (!paste.too_large) paste.text = withLineFeeds(text);
    }
    paste_.clear();
    paste_.shrink_to_fit();
    events.emplace_back(std::move(paste));
}

void InputDecoder::keepPasted(std::u16string_view units) {
    if (too_large_) return;
    paste_ += units;
    // A unit is a byte of UTF-8 at least. The rest is read to its end without being kept.
    if (paste_.size() > kMaxPasteBytes) {
        too_large_ = true;
        paste_.clear();
        paste_.shrink_to_fit();
    }
}

void InputDecoder::drop(std::string sequence) {
    if (dropped_.size() < kMaxDropped) dropped_.push_back(std::move(sequence));
}

}  // namespace dwso
