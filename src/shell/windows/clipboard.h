#ifndef DWSO_SHELL_WINDOWS_CLIPBOARD_H_
#define DWSO_SHELL_WINDOWS_CLIPBOARD_H_

#include <windows.h>

#include <chrono>
#include <expected>
#include <optional>
#include <string_view>

#include "contract/intent.h"
#include "front/command.h"

// What a paste of links reads from the clipboard, and writing a text to it. A text field reads its own paste through
// its host.

namespace dwso {

// What reading asks of Windows. Tests give their own.
class ClipboardReader {
public:
    virtual ~ClipboardReader() = default;
    // False while another program holds the clipboard.
    virtual bool open() = 0;
    // The text up to its terminator; empty when the clipboard has none. Valid until close().
    virtual std::u16string_view text() = 0;
    // What the clipboard holds as `CF_HTML`, with its header; empty when it has none. Valid until close().
    virtual std::string_view html() = 0;
    virtual void close() = 0;
    virtual std::chrono::steady_clock::time_point now() = 0;
    virtual void wait(std::chrono::milliseconds time) = 0;
};

// The fragment that the header of `CF_HTML` data names by the offsets of `StartFragment` and `EndFragment`; nothing
// when the header does not fit the data.
std::optional<std::string_view> htmlFragment(std::string_view data);

// The text of the clipboard and the fragment of its HTML. A clipboard that another program holds is tried again for
// 100 ms; a text above 1 MiB is not a few links and is refused, and HTML above that is left out.
std::expected<UrlInput, ClipboardError> readPaste(ClipboardReader& clipboard);

// From the clipboard of Windows.
std::expected<UrlInput, ClipboardError> readClipboardUrls();

// Puts the text into the clipboard of Windows, which `owner` then owns. What is there stays when this fails.
bool writeClipboardText(HWND owner, std::string_view text);

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_CLIPBOARD_H_
