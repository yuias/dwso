#ifndef DWSO_SHELL_WINDOWS_CLIPBOARD_H_
#define DWSO_SHELL_WINDOWS_CLIPBOARD_H_

#include <chrono>
#include <expected>
#include <string_view>

#include "contract/intent.h"
#include "ui/screen.h"

// What a paste of links reads from the clipboard. A text field reads its own paste through its host.

namespace dwso {

// What reading asks of Windows. Tests give their own.
class ClipboardReader {
public:
    virtual ~ClipboardReader() = default;
    // False while another program holds the clipboard.
    virtual bool open() = 0;
    // The text up to its terminator; empty when the clipboard has none. Valid until close().
    virtual std::u16string_view text() = 0;
    virtual void close() = 0;
    virtual std::chrono::steady_clock::time_point now() = 0;
    virtual void wait(std::chrono::milliseconds time) = 0;
};

// The text of the clipboard. A clipboard that another program holds is tried again for 100 ms; a text above 1 MiB is
// not a few links and is refused.
std::expected<UrlInput, ClipboardError> readPaste(ClipboardReader& clipboard);

// From the clipboard of Windows.
std::expected<UrlInput, ClipboardError> readClipboardUrls();

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_CLIPBOARD_H_
