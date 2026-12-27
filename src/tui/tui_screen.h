#ifndef DWSO_TUI_TUI_SCREEN_H_
#define DWSO_TUI_TUI_SCREEN_H_

#include <cstddef>
#include <cstdint>
#include <ftxui/screen/screen.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "contract/event.h"
#include "contract/snapshot.h"
#include "front/command.h"
#include "front/program_info.h"
#include "front/queue_view.h"
#include "front/selection.h"
#include "tui/dialogs/dialog.h"
#include "tui/input.h"
#include "tui/keys.h"
#include "tui/line_edit.h"
#include "tui/picker.h"
#include "tui/view/details.h"
#include "tui/view/help.h"
#include "tui/view/menu.h"
#include "tui/view/parts.h"

// The screen of the terminal interface: what is shown and where the keys are, what an event of the core changes, and
// what a key, the mouse or a paste does.

namespace dwso {

class TuiScreen {
public:
    // `warn` gets what the log is to have.
    TuiScreen(CommandHost& host, ProgramInfo program, std::function<void(std::string_view)> warn);

    void onEvent(const UiEvent& event);
    void onInput(const InputEvent& event);
    // The frame for a screen of this size. Nothing is drawn before the first snapshot.
    void draw(ftxui::Screen& screen);
    // Of the frame drawn last; nothing while no text is typed.
    std::optional<Caret> caret() const { return caret_; }
    // A snapshot is there, so that there is something to draw.
    bool ready() const { return snapshot_ != nullptr; }
    // The user quit, or the core asked to.
    bool ended() const { return ended_; }

    // What the frame drawn last had to lay out. Neither grows with the lists.
    size_t rowsLaidOut() const { return rows_laid_out_; }
    size_t logEntriesLaidOut() const { return log_entries_laid_out_; }

private:
    enum class Details { Below, Beside, Hidden };

    // The search field of History, while it has the keys.
    struct Search {
        LineEdit line{};
    };
    // What has the keys in the place of the panes.
    using Layer = std::variant<std::monostate, Search, tui::Menu, tui::Picker, tui::Help, std::unique_ptr<tui::Dialog>>;

    void takeSnapshot(std::shared_ptr<const Snapshot> snapshot);
    // Takes what is shown now into the selection, puts the cursor on a row when there is one, and tells the core when
    // the focus changed.
    void followList();
    void reportFocus();
    // Runs a command on the marked rows when the cursor is on one of them, else on the row under the cursor.
    void command(Command command);
    void command(Command command, const Selection& acting);
    void onKey(const KeyPress& key);
    void act(KeyAction action);
    // Another layer over the panes, or none. What the frame drawn last showed can no longer be clicked.
    void open(Layer layer);
    // The menu of what the pane with the keys has its cursor on, at the pointer or at that cursor.
    void openMenu(std::optional<tui::Anchor> at);
    void openPicker(std::optional<Selection> moved);
    void startSearch();
    void searchKey(const KeyPress& key);
    void menuKey(const KeyPress& key);
    void pickerKey(const KeyPress& key);
    void helpKey(const KeyPress& key);
    void chooseEntry(size_t index);
    // The dialog of a command, which acts on what `acting` has.
    void openDialog(Command command, const Selection& acting);
    // The open dialog, or null.
    tui::Dialog* dialog();
    void dialogKey(const KeyPress& key);
    void pressButton(size_t button);
    void pick(const std::string& folder);
    // The text of the clipboard, or of a paste in its place, at the caret of a field.
    void insertInto(LineEdit& line, CommandHost& from);
    // The same for the field of a dialog that has the keys, if one has them.
    void insertIntoDialog(CommandHost& from);
    // Shows what the search field has now.
    void applySearch();
    void move(Step step);
    // Shows the folder or History at this place of the tree, which has History behind the folders.
    void showNode(size_t node);
    size_t currentNode() const;
    void movePage(int direction);
    void focusPane(int direction);
    void toggleDetails();
    void cycleDetails();
    void paste(const input::Paste& paste);
    void onMouse(const input::Mouse& mouse);
    void drawLayer(ftxui::Screen& screen, const Area& room);
    // Where a menu that no pointer opened goes: under the row that it is of.
    tui::Anchor atCursor(const tui::Menu& menu) const;

    CommandHost& host_;
    ProgramInfo program_;
    std::function<void(std::string_view)> warn_;
    std::shared_ptr<const Snapshot> snapshot_{};
    QueueView view_{};
    KeyBindings::Table table_{};  // from which the bindings were built
    KeyBindings bindings_;
    Pane pane_ = Pane::List;
    Details details_ = Details::Below;
    Details shown_details_ = Details::Below;  // where the details come back to after they were hidden
    Scroll tree_{};
    Scroll list_{};
    DetailsScroll details_scroll_{};
    int details_seen_ = 0;  // the lines of the text in the frame drawn last
    Layer layer_{};
    uint64_t requests_ = 0;         // of the previews, so that an answer to an older one is told apart
    std::optional<Caret> caret_{};  // of the frame drawn last
    std::vector<Hit> hits_{};       // of the frame drawn last, those on top last
    size_t rows_laid_out_ = 0;
    size_t log_entries_laid_out_ = 0;
    bool ended_ = false;
};

}  // namespace dwso

#endif  // DWSO_TUI_TUI_SCREEN_H_
