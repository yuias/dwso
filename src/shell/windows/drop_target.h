#ifndef DWSO_SHELL_WINDOWS_DROP_TARGET_H_
#define DWSO_SHELL_WINDOWS_DROP_TARGET_H_

#include <windows.h>

#include <ole2.h>
#include <wil/com.h>

#include <functional>

#include "contract/intent.h"

// The OLE drop target of the window. It takes links from a browser, files from Explorer and text from an editor. It
// reads what the source hands over and no file, so that the source is held up no longer than that takes.

namespace dwso {

// What the target asks of the window and tells it. OLE calls it on the thread of the window.
struct DropHooks {
    std::function<bool()> accepts;  // false while nothing can be dropped, such as with a dialog open
    // A drag that can be dropped is over the window, in the coordinates of the screen, and then is not.
    std::function<void(POINT at)> over;
    std::function<void()> leave;
    std::function<void(POINT at, DroppedData data)> drop;
    // Told of an exception, which must not reach the source.
    std::function<void(const char* why)> failed;
};

// A target that is not registered yet. Its effect is copy, else link, and never move: the source may delete its file
// after a move. `code_page` is that of the narrow formats.
wil::com_ptr<IDropTarget> makeDropTarget(DropHooks hooks, UINT code_page = CP_ACP);

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_DROP_TARGET_H_
