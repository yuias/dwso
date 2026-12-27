#ifndef DWSO_SHELL_WINDOWS_TITLE_BAR_H_
#define DWSO_SHELL_WINDOWS_TITLE_BAR_H_

#include <windows.h>

#include <optional>

#include "ui/geometry.h"
#include "ui/screen.h"

// A window whose screen draws the title bar. It stays an ordinary window with a caption for Windows, which keeps the
// borders, the shadow, the animations and the snapping: the caption is only taken into the client area, and the hit
// test says which part of the bar is what.

namespace dwso {

// What a point of the client area is to Windows.
enum class TitlePart {
    Client,   // the screen handles the pointer
    TopEdge,  // resizes the window
    Caption,  // moves the window
    Icon,     // opens the system menu
    Minimise,
    Maximise,
    Close
};

// edge is the height of the part at the top that resizes, 0 for a maximised window. With a menu open the whole bar
// belongs to the screen, so that a click beside the menu closes it.
TitlePart hitTest(const TitleZones& zones, Point at, float edge, bool menu_open);

// The edge of a monitor at which a taskbar hides itself.
enum class Edge { Left, Top, Right, Bottom };

// The client area of the window, in pixels. proposed is the window that Windows offers, by_windows the client area that
// Windows would make of it, and border the height of the frame that resizes. The borders at three sides stay, the
// caption goes to the client area.
RECT clientRect(const RECT& proposed, const RECT& by_windows, bool maximised, int border,
                std::optional<Edge> hidden_taskbar);

// The size of the client area to open the window with, in units of 1/96 inch: the saved one, else that of the design,
// at most 90 % of the work area of the monitor and never below the smallest window. work_area is in pixels of a monitor
// with that dpi.
SIZE initialSize(std::optional<SIZE> saved, SIZE work_area, UINT dpi);

// The height of the frame that resizes, in pixels.
int resizeBorder(UINT dpi);
// Where a taskbar hides itself on the monitor of the window.
std::optional<Edge> hiddenTaskbar(HWND window);
// The system menu at a point of the screen. Windows opens it by itself for the icon and for Alt+Space, but not for a
// right click on a title bar that it does not draw.
void openSystemMenu(HWND window, POINT at);

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_TITLE_BAR_H_
