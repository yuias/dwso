#include "shell/windows/input_method.h"

#include <imm.h>
#include <wil/resource.h>

#include <algorithm>
#include <cstddef>

#include "base/utf.h"
#include "base/utf16_offsets.h"

namespace dwso {
namespace {

// Calls use with the input context of the window, unless it has none.
template <typename Use>
void withContext(HWND window, Use use) {
    const HIMC context = ::ImmGetContext(window);
    if (context == nullptr) return;
    const auto release = wil::scope_exit([&] { ::ImmReleaseContext(window, context); });
    use(context);
}

// IMM32 counts in bytes and does not terminate its strings.
template <typename Buffer>
Buffer readComposition(HWND window, DWORD index) {
    constexpr size_t kUnit = sizeof(typename Buffer::value_type);
    Buffer data;
    withContext(window, [&](HIMC context) {
        const LONG size = ::ImmGetCompositionStringW(context, index, nullptr, 0);
        if (size <= 0) return;  // negative values are errors
        data.resize(static_cast<size_t>(size) / kUnit);
        const LONG copied =
                ::ImmGetCompositionStringW(context, index, data.data(), static_cast<DWORD>(data.size() * kUnit));
        data.resize(static_cast<size_t>(std::max(copied, LONG{0})) / kUnit);
    });
    return data;
}

RunKind runKind(std::span<const uint8_t> attributes, size_t unit) {
    if (unit >= attributes.size()) return RunKind::Input;
    switch (attributes[unit]) {
        case ATTR_TARGET_CONVERTED: return RunKind::TargetConverted;
        case ATTR_CONVERTED:
        case ATTR_FIXEDCONVERTED: return RunKind::Converted;
        case ATTR_TARGET_NOTCONVERTED: return RunKind::TargetNotConverted;
        case ATTR_INPUT_ERROR: return RunKind::InputError;
        default: return RunKind::Input;  // ATTR_INPUT, and values that are not defined
    }
}

}  // namespace

std::u16string ImmInputContext::result() { return readComposition<std::u16string>(window_, GCS_RESULTSTR); }

std::u16string ImmInputContext::composition() { return readComposition<std::u16string>(window_, GCS_COMPSTR); }

std::vector<uint8_t> ImmInputContext::attributes() {
    return readComposition<std::vector<uint8_t>>(window_, GCS_COMPATTR);
}

std::vector<uint32_t> ImmInputContext::clauses() {
    return readComposition<std::vector<uint32_t>>(window_, GCS_COMPCLAUSE);
}

int ImmInputContext::cursor() {
    int position = 0;
    withContext(window_, [&](HIMC context) {
        const LONG value = ::ImmGetCompositionStringW(context, GCS_CURSORPOS, nullptr, 0);
        // The position is in the low word.
        if (value >= 0) position = LOWORD(value);
    });
    return position;
}

void ImmInputContext::finish(CompositionEnd how) {
    withContext(window_, [&](HIMC context) {
        ::ImmNotifyIME(context, NI_COMPOSITIONSTR, how == CompositionEnd::Complete ? CPS_COMPLETE : CPS_CANCEL, 0);
    });
}

void ImmInputContext::setPosition(RECT area) {
    withContext(window_, [&](HIMC context) {
        // Some input methods place their windows at the composition window, although that one is not shown.
        COMPOSITIONFORM composition{};
        composition.dwStyle = CFS_POINT;
        composition.ptCurrentPos = {.x = area.left, .y = area.top};
        ::ImmSetCompositionWindow(context, &composition);

        CANDIDATEFORM candidate{};
        candidate.dwStyle = CFS_EXCLUDE;
        candidate.ptCurrentPos = {.x = area.left, .y = area.bottom};
        candidate.rcArea = area;
        ::ImmSetCandidateWindow(context, &candidate);
    });
}

void ImmInputContext::setEnabled(bool enabled) {
    // IACE_DEFAULT gives the window the context of its thread back, and no flag with no context takes it away.
    ::ImmAssociateContextEx(window_, nullptr, enabled ? IACE_DEFAULT : 0);
}

Composition toComposition(std::u16string_view text, std::span<const uint8_t> attributes,
                          std::span<const uint32_t> clauses, int cursor) {
    Composition result{.text = toUtf8(text), .runs = {}, .caret = 0};
    // toUtf8 replaces an unpaired surrogate by U+FFFD, which is one unit too, so the offsets stay the same.
    const Utf16Offsets offsets(result.text);
    size_t begin = 0;
    for (size_t end = 1; end <= text.size(); ++end) {
        const RunKind kind = runKind(attributes, begin);
        // A run also ends where the kind changes, so that missing clauses do not hide the target of the conversion.
        if (end < text.size() && !std::ranges::contains(clauses, end) && runKind(attributes, end) == kind) continue;
        result.runs.push_back({.begin = offsets.utf8Offset(begin), .end = offsets.utf8Offset(end), .kind = kind});
        begin = end;
    }
    result.caret = offsets.utf8Offset(static_cast<size_t>(std::max(cursor, 0)));
    return result;
}

}  // namespace dwso
