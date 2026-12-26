#ifndef DWSO_SHELL_WINDOWS_DWRITE_TEXT_H_
#define DWSO_SHELL_WINDOWS_DWRITE_TEXT_H_

#include <windows.h>
#include <dwrite.h>
#include <icu.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <cstddef>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "base/utf16_offsets.h"
#include "ui/text_layout.h"

namespace dwso {

// The layout of DWriteTextSystem. The canvas needs its DirectWrite object to draw it.
class DWriteTextLayout final : public TextLayout {
public:
    DWriteTextLayout(wil::com_ptr<IDWriteTextLayout> layout, Utf16Offsets offsets, std::vector<size_t> boundaries,
                     std::vector<size_t> word_breaks);

    IDWriteTextLayout* get() const { return layout_.get(); }

    float width() const override { return metrics_.widthIncludingTrailingWhitespace; }
    float height() const override { return metrics_.height; }
    float caretX(size_t offset) const override;
    TextHit hitTest(float x) const override;
    std::vector<TextSpan> spans(size_t begin, size_t end) const override;
    std::span<const size_t> boundaries() const override { return boundaries_; }
    std::span<const size_t> wordBreaks() const override { return word_breaks_; }

private:
    wil::com_ptr<IDWriteTextLayout> layout_;
    DWRITE_TEXT_METRICS metrics_{};
    Utf16Offsets offsets_;
    std::vector<size_t> boundaries_;
    std::vector<size_t> word_breaks_;
};

// Segoe UI and Consolas through DirectWrite, with character and word boundaries from the ICU of Windows. Use it from
// one thread: the break iterators are reused.
class DWriteTextSystem final : public TextSystem {
public:
    DWriteTextSystem();

    std::unique_ptr<TextLayout> createLayout(std::string_view text, const TextStyle& style) override;

private:
    using BreakIterator = wil::unique_any<UBreakIterator*, decltype(&::ubrk_close), ::ubrk_close>;

    wil::com_ptr<IDWriteFactory> factory_;
    BreakIterator characters_;
    BreakIterator words_;
};

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_DWRITE_TEXT_H_
