#include "shell/windows/clipboard.h"

#include <windows.h>
#include <wil/resource.h>

#include <charconv>
#include <cstddef>
#include <cstring>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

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
        const std::string_view bytes = lock(CF_UNICODETEXT);
        // Another program may have left out the terminator, so the size of the memory limits the text.
        const std::u16string_view all(reinterpret_cast<const char16_t*>(bytes.data()), bytes.size() / sizeof(char16_t));
        return all.substr(0, all.find(u'\0'));
    }

    std::string_view html() override {
        static const UINT format = ::RegisterClipboardFormatW(L"HTML Format");
        return format == 0 ? std::string_view() : lock(format);
    }

    void close() override {
        for (const HANDLE data : locked_) ::GlobalUnlock(data);
        locked_.clear();
        ::CloseClipboard();
    }

    std::chrono::steady_clock::time_point now() override { return std::chrono::steady_clock::now(); }
    void wait(std::chrono::milliseconds time) override { std::this_thread::sleep_for(time); }

private:
    // The memory of a format, which stays locked until close(); empty when there is none.
    std::string_view lock(UINT format) {
        const HANDLE data = ::GetClipboardData(format);
        if (data == nullptr) return {};
        const void* const memory = ::GlobalLock(data);
        if (memory == nullptr) return {};
        locked_.push_back(data);
        return {static_cast<const char*>(memory), ::GlobalSize(data)};
    }

    std::vector<HANDLE> locked_;
};

}  // namespace

std::optional<std::string_view> htmlFragment(std::string_view data) {
    constexpr std::string_view kBreaks = "\r\n";
    std::optional<size_t> start;
    std::optional<size_t> end;
    // The header is lines of a keyword, a colon and a value, before the HTML.
    for (size_t at = 0; at < data.size() && data[at] != '<';) {
        const size_t stop = data.find_first_of(kBreaks, at);
        const std::string_view line = data.substr(at, stop == std::string_view::npos ? stop : stop - at);
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos) break;
        const std::string_view key = line.substr(0, colon);
        if (key == "StartFragment" || key == "EndFragment") {
            const std::string_view value = line.substr(colon + 1);
            const char* const last = value.data() + value.size();
            size_t offset = 0;
            const auto [stopped, error] = std::from_chars(value.data(), last, offset);
            if (error != std::errc() || stopped != last) return std::nullopt;
            (key == "StartFragment" ? start : end) = offset;
        }
        at = data.find_first_not_of(kBreaks, stop);
    }
    if (!start || !end || *start > *end || *end > data.size()) return std::nullopt;
    return data.substr(*start, *end - *start);
}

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
    PastedData pasted{.text = std::move(converted)};
    if (const std::optional<std::string_view> fragment = htmlFragment(clipboard.html());
        fragment && fragment->size() <= kMaxBytes) {
        // Through UTF-16, which replaces what is not UTF-8.
        pasted.html = toUtf8(toUtf16(*fragment));
    }
    return UrlInput(std::move(pasted));
}

std::expected<UrlInput, ClipboardError> readClipboardUrls() {
    WindowsClipboard clipboard;
    return readPaste(clipboard);
}

bool writeClipboardText(HWND owner, std::string_view text) {
    // Filled before the clipboard is emptied, so that a failure leaves what is there.
    const std::u16string wide = toUtf16(text);
    const size_t size = (wide.size() + 1) * sizeof(char16_t);
    wil::unique_hglobal memory(::GlobalAlloc(GMEM_MOVEABLE, size));
    if (!memory) return false;
    void* const copy = ::GlobalLock(memory.get());
    if (copy == nullptr) return false;
    std::memcpy(copy, wide.c_str(), size);
    ::GlobalUnlock(memory.get());

    const auto clipboard = wil::open_clipboard(owner);
    if (!clipboard || !::EmptyClipboard()) return false;
    if (::SetClipboardData(CF_UNICODETEXT, memory.get()) == nullptr) return false;
    memory.release();  // the clipboard owns it now
    return true;
}

}  // namespace dwso
