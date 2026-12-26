#include "shell/windows/dwrite_text.h"

#include <wil/result.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>

#include "base/utf.h"

namespace dwso {
namespace {

constexpr wchar_t kLocale[] = L"ja-jp";
constexpr char kBreakLocale[] = "ja_JP";

void checkIcu(UErrorCode status) {
    if (U_FAILURE(status)) throw std::runtime_error(std::string("ICU: ") + u_errorName(status));
}

std::vector<size_t> breaksOf(UBreakIterator* iterator, UText* text) {
    UErrorCode status = U_ZERO_ERROR;
    ubrk_setUText(iterator, text, &status);
    checkIcu(status);
    std::vector<size_t> result;
    for (int32_t pos = ubrk_first(iterator); pos != UBRK_DONE; pos = ubrk_next(iterator)) {
        result.push_back(static_cast<size_t>(pos));
    }
    return result;
}

}  // namespace

DWriteTextLayout::DWriteTextLayout(wil::com_ptr<IDWriteTextLayout> layout, Utf16Offsets offsets,
                                   std::vector<size_t> boundaries, std::vector<size_t> word_breaks)
    : layout_(std::move(layout)),
      offsets_(std::move(offsets)),
      boundaries_(std::move(boundaries)),
      word_breaks_(std::move(word_breaks)) {
    THROW_IF_FAILED(layout_->GetMetrics(&metrics_));
}

float DWriteTextLayout::caretX(size_t offset) const {
    float x = 0;
    float y = 0;
    DWRITE_HIT_TEST_METRICS hit{};
    THROW_IF_FAILED(
            layout_->HitTestTextPosition(static_cast<UINT32>(offsets_.utf16Offset(offset)), FALSE, &x, &y, &hit));
    return x;
}

TextHit DWriteTextLayout::hitTest(float x) const {
    if (boundaries_.size() == 1) return {.caret = 0, .grapheme = 0};
    BOOL trailing = FALSE;
    BOOL inside = FALSE;
    DWRITE_HIT_TEST_METRICS hit{};
    THROW_IF_FAILED(layout_->HitTestPoint(x, metrics_.height / 2, &trailing, &inside, &hit));
    // DirectWrite reports its clusters, which can be parts of one character: a flag is two of them. So only the
    // cluster is taken from it, and the side of the whole character decides where the caret goes.
    auto after = std::ranges::upper_bound(boundaries_, offsets_.utf8Offset(hit.textPosition));
    // Characters such as U+2028 break the line even without wrapping, and on an empty last line DirectWrite reports
    // the end of the text.
    if (after == boundaries_.end()) --after;
    const size_t begin = *std::prev(after);
    const size_t end = *after;
    const std::vector<TextSpan> parts = spans(begin, end);
    const bool second_half = x >= (parts.front().left + parts.back().right) / 2;
    const bool right_to_left = hit.bidiLevel % 2 != 0;
    return {.caret = second_half != right_to_left ? end : begin, .grapheme = begin};
}

std::vector<TextSpan> DWriteTextLayout::spans(size_t begin, size_t end) const {
    const auto first = static_cast<UINT32>(offsets_.utf16Offset(begin));
    const auto last = static_cast<UINT32>(offsets_.utf16Offset(end));
    if (first >= last) return {};

    UINT32 count = 0;
    const HRESULT sized = layout_->HitTestTextRange(first, last - first, 0, 0, nullptr, 0, &count);
    if (sized != HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) THROW_IF_FAILED(sized);
    std::vector<DWRITE_HIT_TEST_METRICS> ranges(count);
    THROW_IF_FAILED(layout_->HitTestTextRange(first, last - first, 0, 0, ranges.data(), count, &count));

    std::vector<TextSpan> result;
    result.reserve(count);
    for (const DWRITE_HIT_TEST_METRICS& range : std::span(ranges).first(count)) {
        result.push_back({.left = range.left, .right = range.left + range.width});
    }
    return result;
}

DWriteTextSystem::DWriteTextSystem() {
    // __uuidof is a Microsoft extension, which -Wpedantic reports outside system headers.
    THROW_IF_FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __extension__ __uuidof(IDWriteFactory),
                                          factory_.put_unknown()));
    UErrorCode status = U_ZERO_ERROR;
    characters_.reset(::ubrk_open(UBRK_CHARACTER, kBreakLocale, nullptr, 0, &status));
    words_.reset(::ubrk_open(UBRK_WORD, kBreakLocale, nullptr, 0, &status));
    checkIcu(status);
}

std::unique_ptr<TextLayout> DWriteTextSystem::createLayout(std::string_view text, const TextStyle& style) {
    wil::com_ptr<IDWriteTextFormat> format;
    THROW_IF_FAILED(factory_->CreateTextFormat(style.monospace ? L"Consolas" : L"Segoe UI", nullptr,
                                               DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                               DWRITE_FONT_STRETCH_NORMAL, style.size, kLocale, format.put()));
    THROW_IF_FAILED(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));

    // By default the height and the baseline follow the fallback fonts that the text needs, so the text would move
    // up or down while it is typed. An empty line gives the values of the font itself.
    wil::com_ptr<IDWriteTextLayout> empty;
    THROW_IF_FAILED(factory_->CreateTextLayout(L"", 0, format.get(), 0, 0, empty.put()));
    DWRITE_LINE_METRICS line{};
    UINT32 line_count = 0;
    THROW_IF_FAILED(empty->GetLineMetrics(&line, 1, &line_count));
    THROW_IF_FAILED(format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, line.height, line.baseline));

    const std::u16string utf16 = toUtf16(text);
    const std::wstring wide(utf16.begin(), utf16.end());
    wil::com_ptr<IDWriteTextLayout> layout;
    THROW_IF_FAILED(factory_->CreateTextLayout(wide.c_str(), static_cast<UINT32>(wide.size()), format.get(), 0, 0,
                                               layout.put()));

    // Over UTF-8, ICU reports byte offsets.
    UErrorCode status = U_ZERO_ERROR;
    const wil::unique_any<UText*, decltype(&::utext_close), ::utext_close> bytes(
            ::utext_openUTF8(nullptr, text.data(), static_cast<int64_t>(text.size()), &status));
    checkIcu(status);
    const std::vector<size_t> boundaries = breaksOf(characters_.get(), bytes.get());
    const std::vector<size_t> words = breaksOf(words_.get(), bytes.get());
    // ICU can put a word break inside a character, for example between U+0D4E and a space. The caret cannot be there.
    std::vector<size_t> word_breaks;
    std::ranges::set_intersection(words, boundaries, std::back_inserter(word_breaks));

    // U+FE0F asks for the emoji form of the character before it. DirectWrite takes a character from the base font
    // when that has it, so a keycap would be a plain digit in a frame.
    Utf16Offsets offsets(text);
    for (size_t i = 0; i + 1 < boundaries.size(); ++i) {
        const size_t begin = boundaries[i];
        const size_t end = boundaries[i + 1];
        if (!text.substr(begin, end - begin).contains("\uFE0F")) continue;
        const auto first = static_cast<UINT32>(offsets.utf16Offset(begin));
        const auto last = static_cast<UINT32>(offsets.utf16Offset(end));
        THROW_IF_FAILED(layout->SetFontFamilyName(L"Segoe UI Emoji", {first, last - first}));
    }

    return std::make_unique<DWriteTextLayout>(std::move(layout), std::move(offsets), boundaries,
                                              std::move(word_breaks));
}

}  // namespace dwso
