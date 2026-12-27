#ifndef DWSO_UI_MAIN_WINDOW_H_
#define DWSO_UI_MAIN_WINDOW_H_

#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "base/uuid.h"
#include "contract/event.h"
#include "contract/snapshot.h"
#include "front/command.h"
#include "front/program_info.h"
#include "ui/closing.h"
#include "ui/dialog.h"
#include "ui/dialogs/info.h"
#include "ui/frame.h"
#include "ui/layout.h"
#include "ui/look.h"
#include "ui/screen.h"
#include "ui/scroll.h"
#include "ui/settings/settings_dialog.h"
#include "ui/text_cache.h"
#include "ui/text_layout.h"
#include "ui/view/menu.h"
#include "ui/view_state.h"

namespace dwso {

// What the user dragged and closed, which is kept from one run to the next.
struct WindowLayout {
    Panes panes{};
    Columns columns{};

    bool operator==(const WindowLayout&) const = default;
};

// The main window. It holds what the window remembers, the pointer, the focus and the tooltip; the files in view/ draw
// the regions and handle the clicks on them.
class MainWindow final : public Screen {
public:
    // Draws an empty window until the first snapshot.
    MainWindow(WindowHost& host, bool system_dark, ProgramInfo program);

    void onEvent(const UiEvent& event);
    // Of the last frame, from below to above; for tests.
    std::span<const Element> elements() const { return elements_; }
    // Opens a dialog above what is open. Only after the first snapshot, which has the texts.
    void pushDialog(std::unique_ptr<Dialog> dialog);
    void setLayout(const WindowLayout& layout);
    WindowLayout layout() const { return {.panes = state_.panes, .columns = state_.columns}; }

    void draw(Canvas& canvas, Rect window) override;
    void pointerMove(Point at) override;
    void pointerLeave() override;
    void pointerDown(Button button, const PointerEvent& event) override;
    void pointerUp(Button button, Point at) override;
    void captureLost() override;
    void wheel(const WheelEvent& event) override;
    bool keyDown(const KeyEvent& event) override;
    TextField* focusedField() override { return field_; }
    void typed(std::string_view text) override;
    CursorKind cursorAt(Point at) const override;
    void setShellState(const ShellState& state) override;
    void setSystemDark(bool dark) override;
    bool isDark() const override { return look_.dark; }
    void fontsChanged() override;
    void requestClose() override { close(CloseSource::WindowButton); }
    std::optional<std::chrono::milliseconds> untilNextFrame() const override;
    const TitleZones& titleZones() const override { return title_zones_; }
    bool menuOpen() const override { return menu_.has_value(); }
    void menuKey() override;
    bool acceptsDrop() const override;
    void dragOver(Point at) override;
    void dragLeave() override;
    void drop(Point at, DroppedData data) override;
    void trayCommand(TrayCommand command) override;

private:
    // What has the keys, in the order of Tab.
    enum class Pane { Tree, Search, List, Details, Log };

    // A splitter or a thumb that is held, with what its new place is computed from.
    struct Drag {
        ElementId id;
        float grip = 0;   // from the edge that it moves to the pointer; of a column, where the pointer was
        float width = 0;  // of a column, when it was taken
    };

    struct OpenDialog {
        std::unique_ptr<Dialog> dialog;
        DialogFocus focus{};
        size_t default_button = 0;  // of the last frame
    };

    // Where a layer of the last frame begins: the window with the title bar, and above it each dialog, or an open menu.
    struct Layer {
        size_t elements = 0;
        size_t scrolls = 0;
    };

    struct Tooltip {
        ElementId element;
        Point at{};
        std::chrono::steady_clock::time_point since{};
        bool drawn = false;
    };

    // The look for the settings of the last snapshot and the theme of Windows.
    void makeCurrentLook(bool fonts_changed);
    // Raises the heights that hold a line of text to the line of the installed fonts.
    void fitLines();
    void takeSnapshot(std::shared_ptr<const Snapshot> snapshot);
    // Gives the host what the icon is to show, and shows a hidden window that is left without one.
    void syncTray();
    // Does what the setting `on_close` says to a request of this kind.
    void close(CloseSource source);
    // Takes the window off the screen, and brings it back.
    void hide();
    void show();
    // Takes the rows that are no longer shown out of the selection.
    void reconcileSelection();
    // Tells the core which row has the focus, when that changed.
    void reportFocus();
    // A number in the limit box that is left is sent when commits, and else gives way to the limit.
    void focusField(TextField* field, bool commits = true);
    // The focus by a press or Tab. True when that selected all of the field, so that the press must not place the
    // caret.
    bool enterField(TextField* field);
    void moveFocus(bool back);
    // A key that moves in the pane that has the keys. False when it moves nothing there.
    bool moveInPane(const KeyEvent& event);
    // Scrolls the details or the log, when one of them has the keys. False when the key is not one that scrolls.
    bool scrollPane(Key key);
    void runCommand(Command command);
    // The item of the bar whose menu is open.
    std::optional<MenuBarItem> openBarItem() const;
    // What the pointer, the tooltip and the wheel reach: the highest layer.
    std::span<const Element> topElements() const;
    std::span<const ScrollArea> topScrolls() const;
    // Forgets what the frame has drawn of the highest layer, so that nothing uses what is no longer there.
    void clearTopLayer();
    void openMenu(MenuKind kind, Point at, bool keyboard);
    // The menu of the pane that has the keys, at what is chosen there.
    void openPaneMenu();
    void closeMenu();
    // Closes the menu and does what was chosen in it.
    void finishMenu(const MenuChoice& choice);
    bool keyDownInMenu(const KeyEvent& event);
    // The dialog of a command that asks or tells something; `folder` is that of the menu of a folder.
    void openDialog(Command command, std::optional<std::string> folder = {});
    // Closes a dialog and those above it.
    void closeDialogs(size_t from);
    DialogContext dialogContext();
    bool keyDownInDialog(const KeyEvent& event);
    // Tab inside the highest dialog.
    void moveDialogFocus(bool back);
    // Scrolls so that what the highest dialog has in focus is seen.
    void revealDialogFocus();
    void clickDialog(const ElementId& id);
    // The layer of the list of a select comes and goes with the list.
    void followList();
    void closeList();
    // Opens the settings on what the core has read.
    void openSettings(const Config& config, const std::vector<std::string>& script_files);
    // In the note of the settings while they are open, else in the status bar.
    void showNotice(Notice notice);
    // Gives the field that the highest dialog has in focus the keys, as far as the window is in use.
    void focusDialogField();
    // After an action: the keys are not left on something that is gone, and the core knows the focused row.
    void settle();
    void startDrag(const Element& element, Point at);
    void drag(Point at);
    void drawSplitters(Frame& frame) const;
    void drawTooltip(Canvas& canvas, const Rect& window);
    // Starts the wait for a tooltip over, or ends it where there is none.
    void restTooltip(Point at);

    WindowHost& host_;
    bool system_dark_;
    ProgramInfo program_;
    uint64_t requests_ = 0;
    std::shared_ptr<const Snapshot> snapshot_;
    Look look_;
    std::optional<FontChoice> fonts_;  // what the text system was last given
    // The way of drawing that the host was last asked for. It stays after a failure, so that not every snapshot asks
    // again.
    Drawing drawing_ = Drawing::Software;
    TextCache text_;
    ViewState state_;
    ShellState shell_;

    // Of the last frame.
    Regions regions_{};
    TitleZones title_zones_;
    std::vector<Element> elements_;
    std::vector<ScrollArea> scrolls_;
    std::vector<Layer> layers_{Layer{}};
    Rect area_{};  // of the window

    std::vector<OpenDialog> dialogs_;
    SettingsDialog* settings_ = nullptr;  // the one of `dialogs_`, while there is one
    const Dialog* quit_ = nullptr;        // the question before quitting in `dialogs_`, while there is one
    std::optional<TrayContent> tray_;     // what the host was last given
    bool hidden_ = false;
    // The settings were asked for. Their answer also follows a reload, which must not bring back a dialog that was
    // closed.
    bool settings_wanted_ = false;
    // A new folder was asked for by the toolbar or a menu. Its answer opens the settings on it.
    bool folder_wanted_ = false;
    bool list_layer_ = false;  // the highest layer is the list of a select
    std::optional<Menu> menu_;
    // Of a menu that a key opened: the next frame puts it below this element.
    std::optional<ElementId> menu_anchor_;

    Pointer pointer_;
    std::optional<ElementId> right_pressed_;  // what the right button was pressed on
    bool shift_ = false;                      // held when the left button was pressed
    bool ctrl_ = false;
    std::optional<Point> pointer_at_;  // nothing while the pointer is outside the window
    std::optional<Drag> drag_;
    std::optional<Tooltip> tooltip_;
    Pane pane_ = Pane::List;
    bool ring_ = false;  // shown after a key moved the focus, not after a click
    TextField* field_ = nullptr;
};

}  // namespace dwso

#endif  // DWSO_UI_MAIN_WINDOW_H_
