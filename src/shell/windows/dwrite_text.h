#ifndef DWSO_SHELL_WINDOWS_DWRITE_TEXT_H_
#define DWSO_SHELL_WINDOWS_DWRITE_TEXT_H_

#include <windows.h>
#include <dwrite_2.h>
#include <icu.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/utf16_offsets.h"
#include "ui/text_layout.h"

namespace dwso {

// The layout of DWriteTextSystem. The canvas needs its DirectWrite object to draw it.
class DWriteTextLayout final : public TextLayout {
public:
    DWriteTextLayout(wil::com_ptr<IDWriteTextLayout> layout, Utf16Offsets offsets, std::vector<size_t> boundaries,
                     std::vector<size_t> word_breaks, size_t strong_prefix);

    IDWriteTextLayout* get() const { return layout_.get(); }
    // In UTF-16 units.
    UINT32 strongPrefix() const { return strong_prefix_; }

    float width() const override { return metrics_.widthIncludingTrailingWhitespace; }
    float height() const override { return metrics_.height; }
    bool elided() const override { return elided_; }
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
    UINT32 strong_prefix_ = 0;
    bool elided_ = false;
};

// DirectWrite, with character and word boundaries from the ICU of Windows. Use it from one thread: the break iterators
// are reused. A character that the chosen font lacks comes from Yu Gothic UI, or MS Gothic for the log, and after those
// from the font that Windows would take. Digits have one width, and a line of the log has them in its middle.
class DWriteTextSystem final : public TextSystem {
public:
    DWriteTextSystem();

    std::unique_ptr<TextLayout> createLayout(std::string_view text, const TextStyle& style,
                                             const TextLimit& limit = {}) override;
    std::vector<std::string> setFonts(const FontChoice& fonts) override;
    std::vector<std::string> families() override;

private:
    using BreakIterator = wil::unique_any<UBreakIterator*, decltype(&::ubrk_close), ::ubrk_close>;

    // What one FontRole is drawn with.
    struct Face {
        std::wstring family;
        wil::com_ptr<IDWriteFontFallback> fallback;
        float digit_height = 0;  // for text of size 1
    };

    bool installed(const std::wstring& family) const;
    Face makeFace(std::wstring family, const wchar_t* japanese) const;

    wil::com_ptr<IDWriteFactory2> factory_;
    wil::com_ptr<IDWriteFontCollection> collection_;
    wil::com_ptr<IDWriteTypography> typography_;
    Face interface_;
    Face log_;
    BreakIterator characters_;
    BreakIterator words_;
};

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_DWRITE_TEXT_H_
