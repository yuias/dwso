#include "cli/frame_limit.h"

#include <algorithm>
#include <string>

#include "platform/windows/folders.h"

namespace dwso {

std::expected<std::optional<uint32_t>, Error> frameLimit() {
    const std::optional<std::wstring> value = environmentVariable(L"DWSO_GUI_EXIT_AFTER_FRAMES");
    if (!value) return std::optional<uint32_t>();
    uint32_t frames = 0;
    for (const wchar_t digit : *value) {
        if (digit < L'0' || digit > L'9') return std::unexpected(Error{"DWSO_GUI_EXIT_AFTER_FRAMES is not a number"});
        // All that are above one mean the same.
        frames = std::min<uint32_t>(frames * 10 + static_cast<uint32_t>(digit - L'0'), 1000);
    }
    if (value->empty()) return std::unexpected(Error{"DWSO_GUI_EXIT_AFTER_FRAMES is not a number"});
    return frames;
}

}  // namespace dwso
