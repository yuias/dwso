#include "shell/windows/dwrite_text.h"

#include <wil/result.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "base/utf.h"

namespace dwso {
namespace {

constexpr wchar_t kLocale[] = L"ja-jp";
constexpr char kBreakLocale[] = "ja_JP";
constexpr wchar_t kInterfaceFamily[] = L"Segoe UI";
constexpr wchar_t kLogFamily[] = L"Consolas";
// The Japanese font that comes first after the chosen one.
constexpr wchar_t kInterfaceJapanese[] = L"Yu Gothic UI";
constexpr wchar_t kLogJapanese[] = L"MS Gothic";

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

std::wstring toWide(std::string_view text) {
    const std::u16string utf16 = toUtf16(text);
    return {utf16.begin(), utf16.end()};
}

// The family of the font that Windows uses for messages; empty when Windows does not tell.
std::wstring messageFont() {
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    // The name of the family is the same at every scaling.
    if (!::SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, USER_DEFAULT_SCREEN_DPI)) {
        return {};
    }
    return metrics.lfMessageFont.lfFaceName;
}

// The name of a family in the given language, else in English, else the first one.
std::string familyName(IDWriteLocalizedStrings* names, const wchar_t* locale) {
    UINT32 index = 0;
    BOOL found = FALSE;
    THROW_IF_FAILED(names->FindLocaleName(locale, &index, &found));
    if (!found) THROW_IF_FAILED(names->FindLocaleName(L"en-us", &index, &found));
    if (!found) index = 0;
    UINT32 length = 0;
    THROW_IF_FAILED(names->GetStringLength(index, &length));
    std::wstring name(size_t{length} + 1, L'\0');
    THROW_IF_FAILED(names->GetString(index, name.data(), length + 1));
    name.resize(length);
    return toUtf8(std::u16string(name.begin(), name.end()));
}

}  // namespace

DWriteTextLayout::DWriteTextLayout(wil::com_ptr<IDWriteTextLayout> layout, Utf16Offsets offsets,
                                   std::vector<size_t> boundaries, std::vector<size_t> word_breaks,
                                   size_t strong_prefix)
    : layout_(std::move(layout)),
      offsets_(std::move(offsets)),
      boundaries_(std::move(boundaries)),
      word_breaks_(std::move(word_breaks)),
      strong_prefix_(static_cast<UINT32>(offsets_.utf16Offset(strong_prefix))) {
    THROW_IF_FAILED(layout_->GetMetrics(&metrics_));
    std::vector<DWRITE_LINE_METRICS> lines(metrics_.lineCount);
    UINT32 count = 0;
    THROW_IF_FAILED(layout_->GetLineMetrics(lines.data(), metrics_.lineCount, &count));
    elided_ = std::ranges::any_of(lines, [](const DWRITE_LINE_METRICS& line) { return line.isTrimmed != FALSE; });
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
    THROW_IF_FAILED(::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __extension__ __uuidof(IDWriteFactory2),
                                          factory_.put_unknown()));
    THROW_IF_FAILED(factory_->GetSystemFontCollection(collection_.put()));
    THROW_IF_FAILED(factory_->CreateTypography(typography_.put()));
    THROW_IF_FAILED(typography_->AddFontFeature({DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1}));
    // A typography takes the place of the default features of a layout, so kerning has to be asked for.
    THROW_IF_FAILED(typography_->AddFontFeature({DWRITE_FONT_FEATURE_TAG_KERNING, 1}));
    interface_ = makeFace(kInterfaceFamily, kInterfaceJapanese);
    log_ = makeFace(kLogFamily, kLogJapanese);
    UErrorCode status = U_ZERO_ERROR;
    characters_.reset(::ubrk_open(UBRK_CHARACTER, kBreakLocale, nullptr, 0, &status));
    words_.reset(::ubrk_open(UBRK_WORD, kBreakLocale, nullptr, 0, &status));
    checkIcu(status);
}

std::vector<std::string> DWriteTextSystem::setFonts(const FontChoice& fonts) {
    std::vector<std::string> missing;
    const auto choose = [&](const std::string& name, const std::wstring& otherwise) {
        if (name.empty()) return otherwise;
        std::wstring wide = toWide(name);
        if (installed(wide)) return wide;
        missing.push_back(name);
        return otherwise;
    };
    std::wstring windows_font = messageFont();
    if (!installed(windows_font)) windows_font = kInterfaceFamily;
    interface_ = makeFace(choose(fonts.interface_family, windows_font), kInterfaceJapanese);
    log_ = makeFace(choose(fonts.log_family, kLogFamily), kLogJapanese);
    return missing;
}

std::vector<std::string> DWriteTextSystem::families() {
    wchar_t locale[LOCALE_NAME_MAX_LENGTH] = {};
    THROW_LAST_ERROR_IF(::GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH) == 0);

    std::vector<std::pair<std::wstring, std::string>> names;
    for (UINT32 i = 0; i < collection_->GetFontFamilyCount(); ++i) {
        wil::com_ptr<IDWriteFontFamily> family;
        THROW_IF_FAILED(collection_->GetFontFamily(i, family.put()));
        wil::com_ptr<IDWriteLocalizedStrings> strings;
        THROW_IF_FAILED(family->GetFamilyNames(strings.put()));
        std::string name = familyName(strings.get(), locale);
        names.emplace_back(toWide(name), std::move(name));
    }
    std::ranges::sort(names, [](const auto& left, const auto& right) {
        return ::CompareStringOrdinal(left.first.c_str(), -1, right.first.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });

    std::vector<std::string> result;
    result.reserve(names.size());
    for (auto& [wide, name] : names) result.push_back(std::move(name));
    return result;
}

bool DWriteTextSystem::installed(const std::wstring& family) const {
    UINT32 index = 0;
    BOOL found = FALSE;
    THROW_IF_FAILED(collection_->FindFamilyName(family.c_str(), &index, &found));
    return found != FALSE;
}

DWriteTextSystem::Face DWriteTextSystem::makeFace(std::wstring family, const wchar_t* japanese) const {
    wil::com_ptr<IDWriteFontFallbackBuilder> builder;
    THROW_IF_FAILED(factory_->CreateFontFallbackBuilder(builder.put()));
    const DWRITE_UNICODE_RANGE all{.first = 0, .last = 0x10FFFF};
    THROW_IF_FAILED(builder->AddMapping(&all, 1, &japanese, 1));
    wil::com_ptr<IDWriteFontFallback> system;
    THROW_IF_FAILED(factory_->GetSystemFontFallback(system.put()));
    THROW_IF_FAILED(builder->AddMappings(system.get()));
    Face face{.family = std::move(family), .fallback = nullptr};
    THROW_IF_FAILED(builder->CreateFontFallback(face.fallback.put()));

    UINT32 index = 0;
    BOOL found = FALSE;
    THROW_IF_FAILED(collection_->FindFamilyName(face.family.c_str(), &index, &found));
    wil::com_ptr<IDWriteFontFamily> fonts;
    THROW_IF_FAILED(collection_->GetFontFamily(index, fonts.put()));
    wil::com_ptr<IDWriteFont> font;
    THROW_IF_FAILED(fonts->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                DWRITE_FONT_STYLE_NORMAL, font.put()));
    DWRITE_FONT_METRICS metrics{};
    font->GetMetrics(&metrics);
    // Lining digits are about as high as capital letters.
    face.digit_height = static_cast<float>(metrics.capHeight) / static_cast<float>(metrics.designUnitsPerEm);
    return face;
}

std::unique_ptr<TextLayout> DWriteTextSystem::createLayout(std::string_view text, const TextStyle& style,
                                                           const TextLimit& limit) {
    const Face& face = style.font == FontRole::Log ? log_ : interface_;
    wil::com_ptr<IDWriteTextFormat> format;
    THROW_IF_FAILED(factory_->CreateTextFormat(
            face.family.c_str(), nullptr, style.strong ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, style.size, kLocale, format.put()));
    THROW_IF_FAILED(format.query<IDWriteTextFormat1>()->SetFontFallback(face.fallback.get()));
    const bool wraps = limit.kind == TextLimit::Kind::Wrap;
    THROW_IF_FAILED(format->SetWordWrapping(wraps ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP));

    // By default the height and the baseline follow the fallback fonts that the text needs, so the text would move
    // up or down while it is typed. An empty line gives the values of the font itself.
    wil::com_ptr<IDWriteTextLayout> empty;
    THROW_IF_FAILED(factory_->CreateTextLayout(L"", 0, format.get(), 0, 0, empty.put()));
    DWRITE_LINE_METRICS line{};
    UINT32 line_count = 0;
    THROW_IF_FAILED(empty->GetLineMetrics(&line, 1, &line_count));
    // A font with a line gap, as Consolas has one, has its glyphs in the upper part of its line. The log has digits at
    // the start of every line, so they are put in the middle of it.
    const float baseline =
            style.font == FontRole::Log ? (line.height + face.digit_height * style.size) / 2 : line.baseline;
    THROW_IF_FAILED(format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, line.height, baseline));

    const std::wstring wide = toWide(text);
    const auto length = static_cast<UINT32>(wide.size());
    const float width = limit.kind == TextLimit::Kind::None ? 0 : std::max(0.0F, limit.width);
    wil::com_ptr<IDWriteTextLayout> layout;
    THROW_IF_FAILED(factory_->CreateTextLayout(wide.c_str(), length, format.get(), width, 0, layout.put()));
    THROW_IF_FAILED(layout->SetTypography(typography_.get(), {0, length}));
    if (limit.kind == TextLimit::Kind::Ellipsis) {
        wil::com_ptr<IDWriteInlineObject> sign;
        THROW_IF_FAILED(factory_->CreateEllipsisTrimmingSign(format.get(), sign.put()));
        const DWRITE_TRIMMING trimming{
                .granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER, .delimiter = 0, .delimiterCount = 0};
        THROW_IF_FAILED(layout->SetTrimming(&trimming, sign.get()));
    }
    const size_t strong_prefix = std::min(style.strong_prefix, text.size());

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

    const auto prefix_length = static_cast<UINT32>(offsets.utf16Offset(strong_prefix));
    if (prefix_length > 0) {
        THROW_IF_FAILED(layout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, {0, prefix_length}));
    }

    return std::make_unique<DWriteTextLayout>(std::move(layout), std::move(offsets), boundaries, std::move(word_breaks),
                                              strong_prefix);
}

}  // namespace dwso
