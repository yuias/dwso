#ifndef DWSO_UI_CLOSING_H_
#define DWSO_UI_CLOSING_H_

#include <cstddef>
#include <optional>

#include "contract/snapshot.h"
#include "model/config.h"
#include "ui/screen.h"

// What a request to close the window does, and what the icon of the notification area shows. The shell only carries it
// out.

namespace dwso {

// Quit of the icon and of the control pipe are none of these: they always quit, because nobody may be there to answer.
enum class CloseSource {
    WindowButton,  // the close button, Alt+F4 and Close of the taskbar
    QuitCommand,   // Quit of the menu and Ctrl+Q
};

enum class CloseAction { Quit, Ask, Hide };

// How many downloads have a run, which is what a quit stops.
size_t inFlight(const Snapshot& snapshot);

CloseAction closeAction(OnClose on_close, size_t in_flight, CloseSource source, bool tray_ready);

// Nothing where there is to be no icon.
std::optional<TrayContent> trayWanted(const Snapshot& snapshot, bool dark);

}  // namespace dwso

#endif  // DWSO_UI_CLOSING_H_
