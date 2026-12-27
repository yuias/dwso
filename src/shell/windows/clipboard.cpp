#include "shell/windows/clipboard.h"

#include <windows.h>
#include <wil/resource.h>

#include <cstddef>
#include <string>
#include <thread>
#include <utility>

#include "base/utf.h"

namespace dwso {
namespace {

constexpr std::chrono::milliseconds kBudget{100};
constexpr std::chrono::milliseconds kRetryWait{10};
constexpr size_t kMaxBytes = 1024 * 1024;

class WindowsClipboard final : public ClipboardReader {
public:
    // Reading needs no window that owns the clipboard.
    bool open() override { return ::OpenClipboard(nullptr) != FALSE; }

    std::u16string_view text() override {
        const HANDLE data = ::GetClipboardData(CF_UNICODETEXT);
        if (data == nullptr) return {};
        const void* const memory = ::GlobalLock(data);
        if (memory == nullptr) return {};
        locked_ = data;
        // Another program may have left out the terminator, so the size of the memory limits the text.
        const std::u16string_view all(static_cast<const char16_t*>(memory), ::GlobalSize(data) / sizeof(char16_t));
        return all.substr(0, all.find(u'\0'));
    }

    void close() override {
        if (locked_ != nullptr) ::GlobalUnlock(std::exchange(locked_, nullptr));
        ::CloseClipboard();
    }

    std::chrono::steady_clock::time_point now() override { return std::chrono::steady_clock::now(); }
    void wait(std::chrono::milliseconds time) override { std::this_thread::sleep_for(time); }

private:
    HANDLE locked_ = nullptr;
};

}  // namespace

std::expected<UrlInput, ClipboardError> readPaste(ClipboardReader& clipboard) {
    const auto deadline = clipboard.now() + kBudget;
    while (!clipboard.open()) {
        if (clipboard.now() >= deadline) return std::unexpected(ClipboardError::InUse);
        clipboard.wait(kRetryWait);
    }
    const auto close = wil::scope_exit([&clipboard] { clipboard.close(); });

    const std::u16string_view text = clipboard.text();
    // A unit is a byte of UTF-8 at least, so a text that is far too large is not converted first.
    if (text.size() > kMaxBytes) return std::unexpected(ClipboardError::TooLarge);
    std::string converted = toUtf8(text);
    if (converted.size() > kMaxBytes) return std::unexpected(ClipboardError::TooLarge);
    return UrlInput(PastedData{.text = std::move(converted)});
}

std::expected<UrlInput, ClipboardError> readClipboardUrls() {
    WindowsClipboard clipboard;
    return readPaste(clipboard);
}

}  // namespace dwso
