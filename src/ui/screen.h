#ifndef DWSO_UI_SCREEN_H_
#define DWSO_UI_SCREEN_H_

#include <array>
#include <chrono>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "contract/intent.h"
#include "model/config.h"
#include "ui/canvas.h"
#include "ui/event.h"
#include "ui/field_host.h"
#include "ui/geometry.h"

// What a window and what it shows say to each other.

namespace dwso {

class TextField;

enum class CaptionButton { Minimise, Maximise, Close };

// Where the parts of the title bar are, so that the shell can tell Windows what a point of it is.
struct TitleZones {
    Rect bar{};
    Rect icon{};
    std::array<Rect, 3> buttons{};  // by CaptionButton
    std::vector<Rect> items{};      // parts of the bar that the screen handles itself

    bool operator==(const TitleZones&) const = default;
};

// What only the shell knows about the window and about the pointer on its caption buttons.
struct ShellState {
    bool active = true;
    bool maximised = false;
    std::optional<CaptionButton> hovered{};
    std::optional<CaptionButton> pressed{};

    bool operator==(const ShellState&) const = default;
};

// The icon of the notification area: its tooltip, the entries of its menu in the order of TrayCommand, and the theme
// that it is drawn for.
struct TrayContent {
    std::string tip{};
    std::array<std::string, 4> labels{};
    bool dark = false;

    bool operator==(const TrayContent&) const = default;
};

// What is asked of the icon. IconGone says that it was lost and could not be added again.
enum class TrayCommand { Open, ResumeAll, PauseAll, Quit, IconGone };

// Why the clipboard gave nothing.
enum class ClipboardError { InUse, TooLarge };

class WindowHost : public FieldHost {
public:
    virtual void send(Intent intent) = 0;
    // What a paste gets.
    virtual std::expected<UrlInput, ClipboardError> readUrls() = 0;
    // Whether the window could be drawn this way; changes nothing.
    virtual std::expected<void, std::string> checkDrawing(Drawing drawing) = 0;
    // Draws this way from now on. What is in use stays when that fails.
    virtual std::expected<void, std::string> setDrawing(Drawing drawing) = 0;
    // After a quit was decided.
    virtual void closeWindow() = 0;
    // Shows the icon of the notification area with this content; nothing: no icon.
    virtual void setTray(std::optional<TrayContent> content) = 0;
    // Asks the notification area whether it has the icon, and adds a lost one again.
    virtual bool trayReady() = 0;
    // Takes the window off the screen.
    virtual void hideWindow() = 0;
    // Brings the window to the front, also a hidden or a minimised one.
    virtual void showWindow() = 0;
};

class Screen {
public:
    virtual ~Screen() = default;
    virtual void draw(Canvas& canvas, Rect window) = 0;
    virtual void pointerMove(Point at) = 0;
    virtual void pointerLeave() = 0;
    virtual void pointerDown(Button button, const PointerEvent& event) = 0;
    virtual void pointerUp(Button button, Point at) = 0;
    virtual void captureLost() = 0;
    virtual void wheel(const WheelEvent& event) = 0;
    // False: the key is left to Windows.
    virtual bool keyDown(const KeyEvent& event) = 0;
    // Gets the characters and the composition; null when no field has the keyboard.
    virtual TextField* focusedField() = 0;
    // Characters that were typed while no field had the keyboard.
    virtual void typed(std::string_view text) = 0;
    virtual CursorKind cursorAt(Point at) const = 0;
    // An inactive window also takes the focus from the field.
    virtual void setShellState(const ShellState& state) = 0;
    virtual void setSystemDark(bool dark) = 0;  // what Windows has
    virtual bool isDark() const = 0;            // what is drawn
    // The message font or the DPI changed: the fonts are set again.
    virtual void fontsChanged() = 0;
    // The close button, or Alt+F4.
    virtual void requestClose() = 0;
    // When the screen has to be drawn again without anything having happened.
    virtual std::optional<std::chrono::milliseconds> untilNextFrame() const = 0;
    // Of the last frame.
    virtual const TitleZones& titleZones() const = 0;
    // While a menu is open the whole title bar belongs to the screen.
    virtual bool menuOpen() const = 0;
    // Alt was tapped.
    virtual void menuKey() = 0;
    // Whether what another program drags can be dropped on the window now.
    virtual bool acceptsDrop() const = 0;
    // Such a drag is over the window, and then is not.
    virtual void dragOver(Point at) = 0;
    virtual void dragLeave() = 0;
    // What was dropped there.
    virtual void drop(Point at, DroppedData data) = 0;
    // The user chose something of the icon, or the icon is gone.
    virtual void trayCommand(TrayCommand command) = 0;
};

}  // namespace dwso

#endif  // DWSO_UI_SCREEN_H_
