#include "shell/windows/dwrite_text.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dwso {
namespace {

using Offsets = std::vector<size_t>;

Offsets toVector(std::span<const size_t> values) { return {values.begin(), values.end()}; }

// The boundaries of a text that consists of the given parts.
Offsets boundariesOf(std::initializer_list<std::string_view> parts) {
    Offsets result{0};
    for (const std::string_view part : parts) result.push_back(result.back() + part.size());
    return result;
}

std::string join(std::initializer_list<std::string_view> parts) {
    std::string result;
    for (const std::string_view part : parts) result += part;
    return result;
}

// Characters that have to be one grapheme cluster each.
constexpr std::string_view kAccented = "e\u0301";
constexpr std::string_view kKanaWithMark = "\u304B\u3099";
constexpr std::string_view kKanjiVariant = "\u845B\U000E0100";
constexpr std::string_view kFamily = "\U0001F468\u200D\U0001F469\u200D\U0001F467\u200D\U0001F466";
constexpr std::string_view kSkinTone = "\U0001F44D\U0001F3FD";
constexpr std::string_view kHeart = "\u2764\uFE0F";
constexpr std::string_view kKeycap = "1\uFE0F\u20E3";
constexpr std::string_view kFlag = "\U0001F1EF\U0001F1F5";
constexpr std::string_view kHangul = "\u1100\u1161\u11A8";

TEST_CASE("The strings that must be one character have one grapheme cluster") {
    DWriteTextSystem system;
    for (const std::string_view text :
         {kAccented, kKanaWithMark, kKanjiVariant, kFamily, kSkinTone, kHeart, kKeycap, kFlag, kHangul}) {
        CAPTURE(text);
        const std::unique_ptr<TextLayout> layout = system.createLayout(text, TextStyle{});
        CHECK(toVector(layout->boundaries()) == Offsets{0, text.size()});
    }
}

TEST_CASE("Strings of several characters have one boundary after each") {
    DWriteTextSystem system;
    for (const auto& parts : std::initializer_list<std::initializer_list<std::string_view>>{
                 {kFlag, "\U0001F1FA\U0001F1F8"}, {"\U0001F600", "\U0001F601"}, {"f", "f", "i"}}) {
        const std::string text = join(parts);
        CAPTURE(text);
        const std::unique_ptr<TextLayout> layout = system.createLayout(text, TextStyle{});
        CHECK(toVector(layout->boundaries()) == boundariesOf(parts));
    }
}

TEST_CASE("The quarters of a character give its start and its end") {
    DWriteTextSystem system;
    const std::initializer_list<std::string_view> parts = {
            "a",       kAccented, "日",    kKanaWithMark, kKanjiVariant,          kFamily,
            kSkinTone, kHeart,    kKeycap, kFlag,         "\U0001F1FA\U0001F1F8", kHangul,
            "f",       "f",       "i",     " ",           "\U00020BB7",           " "};
    const std::string text = join(parts);
    const Offsets boundaries = boundariesOf(parts);
    for (const FontRole font : {FontRole::Interface, FontRole::Log}) {
        CAPTURE(font);
        const std::unique_ptr<TextLayout> layout = system.createLayout(text, {.font = font});
        REQUIRE(toVector(layout->boundaries()) == boundaries);
        for (size_t i = 0; i + 1 < boundaries.size(); ++i) {
            const size_t begin = boundaries[i];
            const size_t end = boundaries[i + 1];
            CAPTURE(begin, end);
            const float left = layout->caretX(begin);
            const float width = layout->caretX(end) - left;
            REQUIRE(width > 0);
            const TextHit first = layout->hitTest(left + width / 4);
            CHECK(first.caret == begin);
            CHECK(first.grapheme == begin);
            const TextHit second = layout->hitTest(left + width * 3 / 4);
            CHECK(second.caret == end);
            CHECK(second.grapheme == begin);
        }
        const TextHit before = layout->hitTest(-100);
        CHECK(before.caret == 0);
        CHECK(before.grapheme == 0);
        const TextHit after = layout->hitTest(layout->width() + 100);
        CHECK(after.caret == text.size());
        CHECK(after.grapheme == boundaries[boundaries.size() - 2]);
    }
}

TEST_CASE("The sides of right-to-left characters are mirrored") {
    DWriteTextSystem system;
    const std::unique_ptr<TextLayout> layout = system.createLayout("\u05D0\u05D1", TextStyle{});
    // The first letter is at the right, and its start is its right side.
    const float width = layout->width();
    const TextHit right = layout->hitTest(width - 1);
    CHECK(right.caret == 0);
    CHECK(right.grapheme == 0);
    const TextHit left = layout->hitTest(1);
    CHECK(left.caret == 4);
    CHECK(left.grapheme == 2);
}

TEST_CASE("The caret position rises over mixed Japanese and Latin text") {
    DWriteTextSystem system;
    const std::unique_ptr<TextLayout> layout = system.createLayout("dwso の設定 file 名。ABC", TextStyle{});
    const Offsets boundaries = toVector(layout->boundaries());
    CHECK(layout->caretX(0) == 0);
    for (size_t i = 0; i + 1 < boundaries.size(); ++i) {
        CAPTURE(i);
        CHECK(layout->caretX(boundaries[i]) < layout->caretX(boundaries[i + 1]));
    }
    CHECK(layout->caretX(boundaries.back()) == Catch::Approx(layout->width()));
}

TEST_CASE("The span of the whole text covers its width, with trailing spaces") {
    DWriteTextSystem system;
    const std::string_view text = "abc 日本語  ";
    const std::unique_ptr<TextLayout> layout = system.createLayout(text, TextStyle{});
    const std::vector<TextSpan> spans = layout->spans(0, text.size());
    REQUIRE(spans.size() == 1);
    CHECK(spans.front().left == Catch::Approx(0));
    CHECK(spans.front().right == Catch::Approx(layout->width()));
    CHECK(layout->caretX(text.size()) == Catch::Approx(layout->width()));
    CHECK(layout->width() > system.createLayout("abc 日本語", TextStyle{})->width());
}

TEST_CASE("Mixed directions give several spans, which together cover the width") {
    DWriteTextSystem system;
    const std::string_view text = "abc \u05D0\u05D1\u05D2 def";
    const std::unique_ptr<TextLayout> layout = system.createLayout(text, TextStyle{});
    const std::vector<TextSpan> spans = layout->spans(0, text.size());
    CHECK(spans.size() > 1);
    float covered = 0;
    float right = 0;
    for (const TextSpan& span : spans) {
        covered += span.right - span.left;
        right = std::max(right, span.right);
    }
    CHECK(covered == Catch::Approx(layout->width()));
    CHECK(right == Catch::Approx(layout->width()));
}

TEST_CASE("An empty range has no span") {
    DWriteTextSystem system;
    const std::unique_ptr<TextLayout> layout = system.createLayout("日本", TextStyle{});
    CHECK(layout->spans(3, 3).empty());
    // Both offsets are inside the first character.
    CHECK(layout->spans(1, 2).empty());
}

TEST_CASE("An empty text has a line height and no width") {
    DWriteTextSystem system;
    const std::unique_ptr<TextLayout> layout = system.createLayout("", TextStyle{});
    CHECK(layout->width() == 0);
    CHECK(layout->height() > 0);
    CHECK(layout->caretX(0) == 0);
    CHECK(layout->hitTest(10).caret == 0);
    CHECK(layout->hitTest(10).grapheme == 0);
    CHECK(layout->spans(0, 0).empty());
    CHECK(toVector(layout->boundaries()) == Offsets{0});
    CHECK(toVector(layout->wordBreaks()) == Offsets{0});
}

TEST_CASE("A point on a text that ends with a line separator gives offsets inside the text") {
    DWriteTextSystem system;
    // Pasted text can contain these, and DirectWrite then makes a second line that is empty.
    for (const std::string_view text : {"a\u2028", "a\u2029", "a\u0085", "\u2028"}) {
        CAPTURE(text);
        const std::unique_ptr<TextLayout> layout = system.createLayout(text, TextStyle{});
        const TextHit hit = layout->hitTest(100);
        CHECK(hit.caret <= text.size());
        CHECK(hit.grapheme < text.size());
    }
}

TEST_CASE("The height of a line does not depend on its characters") {
    DWriteTextSystem system;
    for (const FontRole font : {FontRole::Interface, FontRole::Log}) {
        CAPTURE(font);
        const TextStyle style{.font = font};
        const float height = system.createLayout("", style)->height();
        for (const std::string_view text : {"abc", "日本語", "\U0001F600", "\u1780", "\u0F40"}) {
            CAPTURE(text);
            CHECK(system.createLayout(text, style)->height() == Catch::Approx(height));
        }
    }
}

TEST_CASE("The style selects the font and the size") {
    DWriteTextSystem system;
    const std::unique_ptr<TextLayout> narrow = system.createLayout("iiii", {.font = FontRole::Interface});
    const std::unique_ptr<TextLayout> fixed = system.createLayout("iiii", {.font = FontRole::Log});
    CHECK(fixed->width() == Catch::Approx(system.createLayout("WWWW", {.font = FontRole::Log})->width()));
    CHECK(narrow->width() < fixed->width());
    CHECK(system.createLayout("iiii", {.size = 24})->width() == Catch::Approx(2 * narrow->width()));
}

TEST_CASE("Words are separated, names with dots stay whole") {
    DWriteTextSystem system;
    const std::unique_ptr<TextLayout> japanese = system.createLayout("日本語のファイル名", TextStyle{});
    CHECK(toVector(japanese->wordBreaks()) == boundariesOf({"日本語", "の", "ファイル", "名"}));
    const std::unique_ptr<TextLayout> latin = system.createLayout("bar_baz.tar.gz example.com", TextStyle{});
    CHECK(toVector(latin->wordBreaks()) == boundariesOf({"bar_baz.tar.gz", " ", "example.com"}));
}

TEST_CASE("A word break is never inside a character") {
    DWriteTextSystem system;
    // ICU joins U+0D4E and the space into one character and puts a word break between them.
    const std::unique_ptr<TextLayout> layout = system.createLayout("\u0D4E a", TextStyle{});
    CHECK(toVector(layout->boundaries()) == Offsets{0, 4, 5});
    CHECK(toVector(layout->wordBreaks()) == Offsets{0, 4, 5});
}

constexpr std::string_view kFileName = "a-rather-long-file-name-of-a-download.tar.zst";

TextLimit ellipsisAt(float width) { return {.kind = TextLimit::Kind::Ellipsis, .width = width}; }

TEST_CASE("A text that is wider than its limit is cut with an ellipsis") {
    DWriteTextSystem system;
    const std::unique_ptr<TextLayout> cut = system.createLayout(kFileName, {}, ellipsisAt(100));
    CHECK(cut->elided());
    CHECK(cut->width() <= 100);
    CHECK(cut->height() == Catch::Approx(system.createLayout(kFileName, {})->height()));
}

TEST_CASE("A text that fits its limit is not cut") {
    DWriteTextSystem system;
    const std::unique_ptr<TextLayout> whole = system.createLayout(kFileName, {}, ellipsisAt(400));
    CHECK_FALSE(whole->elided());
    CHECK(whole->width() == Catch::Approx(system.createLayout(kFileName, {})->width()));
}

TEST_CASE("A wrapped text takes another line at its limit") {
    DWriteTextSystem system;
    const std::string_view text = "The server does not have the file";
    const std::unique_ptr<TextLayout> one = system.createLayout(text, {});
    const std::unique_ptr<TextLayout> two =
            system.createLayout(text, {}, {.kind = TextLimit::Kind::Wrap, .width = one->width() * 2 / 3});
    CHECK(two->height() == Catch::Approx(2 * one->height()));
    CHECK(two->width() <= one->width() * 2 / 3);
    CHECK_FALSE(two->elided());
}

TEST_CASE("Strong text is wider than normal text") {
    DWriteTextSystem system;
    CHECK(system.createLayout("Downloads", {.strong = true})->width() > system.createLayout("Downloads", {})->width());
}

TEST_CASE("A strong prefix has the weight of strong text and the rest does not") {
    DWriteTextSystem system;
    // The prefix is "日WW": 5 bytes and 3 UTF-16 units.
    const std::string_view text = "日WWMMMM";
    constexpr size_t kPrefix = 5;
    const std::unique_ptr<TextLayout> normal = system.createLayout(text, {});
    const std::unique_ptr<TextLayout> strong = system.createLayout(text, {.strong = true});
    const std::unique_ptr<TextLayout> mixed = system.createLayout(text, {.strong_prefix = kPrefix});
    CHECK(mixed->caretX(kPrefix) == Catch::Approx(strong->caretX(kPrefix)));
    CHECK(mixed->width() - mixed->caretX(kPrefix) == Catch::Approx(normal->width() - normal->caretX(kPrefix)));
    CHECK(mixed->width() != Catch::Approx(normal->width()));
}

TEST_CASE("A family that is not installed is named and replaced") {
    DWriteTextSystem system;
    CHECK(system.setFonts({.interface_family = "Consolas", .log_family = "dwso no such font"}) ==
          std::vector<std::string>{"dwso no such font"});
    // The log is in Consolas again, the interface in the named family.
    CHECK(system.createLayout("iiii", {.font = FontRole::Log})->width() ==
          Catch::Approx(system.createLayout("iiii", {})->width()));
}

TEST_CASE("Japanese that the chosen font lacks comes from the font of its role") {
    DWriteTextSystem system;
    // MS Gothic gives kana a whole em, Yu Gothic UI less.
    const std::string_view kana = "\u3057\u3057\u3057";
    CHECK(system.createLayout(kana, {.font = FontRole::Log, .size = 20})->width() == Catch::Approx(60));
    CHECK(system.createLayout(kana, {.size = 20})->width() < 55);
}

TEST_CASE("Digits have one width, also in a font whose own digits differ") {
    DWriteTextSystem system;
    REQUIRE(system.setFonts({.interface_family = "Corbel"}).empty());
    CHECK(system.createLayout("1111", {})->width() == Catch::Approx(system.createLayout("0000", {})->width()));
}

TEST_CASE("A pair of letters that the font kerns is closer than the two letters by themselves") {
    DWriteTextSystem system;
    const auto width = [&system](std::string_view text) { return system.createLayout(text, {})->width(); };
    // Segoe UI draws the "o" under the bar of the "T".
    CHECK(width("To") < width("T") + width("o") - 0.5F);
}

TEST_CASE("The installed families are listed by name, without regard to case") {
    DWriteTextSystem system;
    const std::vector<std::string> families = system.families();
    CHECK(std::ranges::find(families, "Consolas") != families.end());
    CHECK(std::ranges::find(families, "Segoe UI") != families.end());
    CHECK(std::ranges::is_sorted(families, [](const std::string& left, const std::string& right) {
        return std::ranges::lexicographical_compare(left, right, {}, ::tolower, ::tolower);
    }));
}

}  // namespace
}  // namespace dwso
