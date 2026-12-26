#include "shell/windows/input_method.h"

#include <imm.h>
#include <wil/resource.h>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

namespace dwso {
namespace {

using Runs = std::vector<std::tuple<size_t, size_t, RunKind>>;

Runs runsOf(const Composition& composition) {
    Runs result;
    for (const CompositionRun& run : composition.runs) result.emplace_back(run.begin, run.end, run.kind);
    return result;
}

TEST_CASE("Offsets of characters outside the BMP become byte offsets") {
    // A kanji of two units, a kana, and an emoji of two units, one clause each.
    const std::u16string text = u"\U00020BB7\u3042\U0001F600";
    const std::vector<uint8_t> attributes = {ATTR_CONVERTED, ATTR_CONVERTED, ATTR_TARGET_CONVERTED, ATTR_INPUT,
                                             ATTR_INPUT};
    const std::vector<uint32_t> clauses = {0, 2, 3, 5};
    const Composition result = toComposition(text, attributes, clauses, 3);
    CHECK(result.text == "\U00020BB7\u3042\U0001F600");
    CHECK(runsOf(result) ==
          Runs{{0, 4, RunKind::Converted}, {4, 7, RunKind::TargetConverted}, {7, 11, RunKind::Input}});
    CHECK(result.caret == 7);
}

TEST_CASE("Adjacent clauses of the same kind stay separate runs") {
    const std::vector<uint8_t> attributes(4, ATTR_CONVERTED);
    const std::vector<uint32_t> clauses = {0, 2, 4};
    CHECK(runsOf(toComposition(u"abcd", attributes, clauses, 0)) ==
          Runs{{0, 2, RunKind::Converted}, {2, 4, RunKind::Converted}});
}

TEST_CASE("A cursor at the end of the composition is at the end of its text") {
    const std::u16string text = u"\u306B\U0001F600";
    CHECK(toComposition(text, {}, {}, 3).caret == 7);
    // Values that no input method should give.
    CHECK(toComposition(text, {}, {}, 100).caret == 7);
    CHECK(toComposition(text, {}, {}, -1).caret == 0);
}

TEST_CASE("Characters without an attribute are plain input") {
    const std::vector<uint32_t> clauses = {0, 2, 3};
    CHECK(runsOf(toComposition(u"abc", {}, clauses, 0)) == Runs{{0, 2, RunKind::Input}, {2, 3, RunKind::Input}});
    const std::vector<uint8_t> too_few = {ATTR_CONVERTED};
    CHECK(runsOf(toComposition(u"abc", too_few, {}, 0)) == Runs{{0, 1, RunKind::Converted}, {1, 3, RunKind::Input}});
}

TEST_CASE("Each attribute has its kind, and an unknown value is plain input") {
    const std::vector<uint8_t> attributes = {ATTR_INPUT,
                                             ATTR_TARGET_CONVERTED,
                                             ATTR_CONVERTED,
                                             ATTR_TARGET_NOTCONVERTED,
                                             ATTR_INPUT_ERROR,
                                             ATTR_FIXEDCONVERTED,
                                             200};
    // Without clauses, the attributes alone separate the runs.
    CHECK(runsOf(toComposition(u"abcdefg", attributes, {}, 0)) == Runs{{0, 1, RunKind::Input},
                                                                       {1, 2, RunKind::TargetConverted},
                                                                       {2, 3, RunKind::Converted},
                                                                       {3, 4, RunKind::TargetNotConverted},
                                                                       {4, 5, RunKind::InputError},
                                                                       {5, 6, RunKind::Converted},
                                                                       {6, 7, RunKind::Input}});
}

TEST_CASE("An empty composition has no run") {
    const std::vector<uint32_t> clauses = {0};
    const Composition result = toComposition(u"", {}, clauses, 0);
    CHECK(result.text.empty());
    CHECK(result.runs.empty());
    CHECK(result.caret == 0);
}

TEST_CASE("The context of IMM32 is taken from a window, given back and told the position") {
    // Never shown and never focused, so the input method of the desktop is not touched.
    const wil::unique_hwnd window(
            ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, nullptr, nullptr));
    REQUIRE(window);
    ImmInputContext input(window.get());
    const auto has_context = [&window] {
        const HIMC himc = ::ImmGetContext(window.get());
        if (himc != nullptr) ::ImmReleaseContext(window.get(), himc);
        return himc != nullptr;
    };
    REQUIRE(has_context());
    input.setEnabled(false);
    CHECK_FALSE(has_context());
    // Without a context these do nothing.
    input.finish(CompositionEnd::Complete);
    input.setPosition({.left = 1, .top = 2, .right = 3, .bottom = 4});
    CHECK(input.composition().empty());
    input.setEnabled(true);
    REQUIRE(has_context());

    input.setPosition({.left = 10, .top = 20, .right = 30, .bottom = 40});
    const HIMC himc = ::ImmGetContext(window.get());
    const auto release = wil::scope_exit([&] { ::ImmReleaseContext(window.get(), himc); });
    CANDIDATEFORM candidate{};
    REQUIRE(::ImmGetCandidateWindow(himc, 0, &candidate));
    CHECK(candidate.dwStyle == CFS_EXCLUDE);
    CHECK(candidate.ptCurrentPos.x == 10);
    CHECK(candidate.ptCurrentPos.y == 40);
    CHECK(candidate.rcArea.top == 20);
    CHECK(candidate.rcArea.right == 30);
    COMPOSITIONFORM composition{};
    REQUIRE(::ImmGetCompositionWindow(himc, &composition));
    CHECK(composition.dwStyle == CFS_POINT);
    CHECK(composition.ptCurrentPos.y == 20);
}

}  // namespace
}  // namespace dwso
