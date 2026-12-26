#ifndef DWSO_TESTS_UI_FAKES_H_
#define DWSO_TESTS_UI_FAKES_H_

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/field_host.h"
#include "ui/text_layout.h"

namespace dwso {

inline constexpr float kFakeAdvance = 10;
inline constexpr float kFakeHeight = 16;

// Every grapheme cluster has the same advance.
class FakeLayout : public TextLayout {
public:
    FakeLayout(std::vector<size_t> boundaries, std::vector<size_t> word_breaks)
        : boundaries_(std::move(boundaries)), word_breaks_(std::move(word_breaks)) {}

    float width() const override { return kFakeAdvance * static_cast<float>(boundaries_.size() - 1); }
    float height() const override { return kFakeHeight; }

    float caretX(size_t offset) const override {
        const auto it = std::ranges::lower_bound(boundaries_, offset);
        return kFakeAdvance * static_cast<float>(it - boundaries_.begin());
    }

    TextHit hitTest(float x) const override {
        const size_t count = boundaries_.size() - 1;
        if (count == 0) return {.caret = 0, .grapheme = 0};
        const auto index = [x](float shift, size_t last) {
            const float cell = std::floor(x / kFakeAdvance + shift);
            return static_cast<size_t>(std::clamp(cell, 0.0F, static_cast<float>(last)));
        };
        return {.caret = boundaries_[index(0.5F, count)], .grapheme = boundaries_[index(0.0F, count - 1)]};
    }

    std::vector<TextSpan> spans(size_t begin, size_t end) const override {
        return {{.left = caretX(begin), .right = caretX(end)}};
    }

    std::span<const size_t> boundaries() const override { return boundaries_; }
    std::span<const size_t> wordBreaks() const override { return word_breaks_; }

private:
    std::vector<size_t> boundaries_;
    std::vector<size_t> word_breaks_;
};

class FakeTextSystem : public TextSystem {
public:
    // Boundaries for a whole string. A string that is not listed has one for each code point.
    std::map<std::string, std::vector<size_t>, std::less<>> graphemes;
    // A string that is not listed has the same word breaks as grapheme boundaries.
    std::map<std::string, std::vector<size_t>, std::less<>> words;

    std::unique_ptr<TextLayout> createLayout(std::string_view text, const TextStyle& /*style*/) override {
        std::vector<size_t> boundaries;
        if (const auto it = graphemes.find(text); it != graphemes.end()) {
            boundaries = it->second;
        } else {
            for (size_t i = 0; i < text.size(); ++i) {
                if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) boundaries.push_back(i);
            }
            boundaries.push_back(text.size());
        }
        const auto word = words.find(text);
        std::vector<size_t> word_breaks = word != words.end() ? word->second : boundaries;
        return std::make_unique<FakeLayout>(std::move(boundaries), std::move(word_breaks));
    }
};

class FakeHost : public FieldHost {
public:
    FakeTextSystem text_system;
    std::chrono::steady_clock::time_point time;
    std::optional<std::chrono::milliseconds> blink_interval = std::chrono::milliseconds(500);
    std::optional<std::string> clipboard;
    bool clipboard_fails = false;
    int redraws = 0;

    TextSystem& textSystem() override { return text_system; }
    std::chrono::steady_clock::time_point now() override { return time; }
    std::optional<std::chrono::milliseconds> caretBlinkInterval() override { return blink_interval; }

    std::optional<std::string> readClipboard() override {
        if (clipboard_fails) return std::nullopt;
        return clipboard;
    }

    bool writeClipboard(std::string_view text) override {
        if (clipboard_fails) return false;
        clipboard = std::string(text);
        return true;
    }

    void requestRedraw() override { ++redraws; }
    void finishComposition(CompositionEnd /*how*/) override {}
};

}  // namespace dwso

#endif  // DWSO_TESTS_UI_FAKES_H_
